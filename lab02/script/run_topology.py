#!/usr/bin/env python3
"""Run the Lab02 CV queue topology matrix on the Arch Linux i9-14900HX host."""

import argparse
import csv
from collections import Counter
from datetime import datetime, timezone
import io
import math
import os
from pathlib import Path
import shlex
from statistics import mean, median, stdev
import subprocess
import sys
import tempfile


LAYOUTS = {
    "single_cpu": "2",
    "smt": "2,3",
    "2_pcores": "2,4",
    "2_ecores": "16,17",
    "4_pcores": "2,4,6,8",
    "8_pcores": "0,2,4,6,8,10,12,14",
}
TOTAL = 400_000
REPEATS = 5
TIMEOUT = "60s"
CONFIG_COLUMNS = ("implementation", "layout", "cpus", "producers", "consumers",
                  "capacity", "total_items")
BENCH_METRICS = ("wall_time_ms", "cpu_time_ms", "throughput_items_per_sec", "average_cpu_cores")
METRICS = (*BENCH_METRICS, "cpu_ns_per_item")
BENCH_COLUMNS = (CONFIG_COLUMNS[0], *CONFIG_COLUMNS[3:], *BENCH_METRICS)
RAW_COLUMNS = (*CONFIG_COLUMNS, "repeat", *METRICS, "status", "exit_code")
SUMMARY_COLUMNS = (
    *CONFIG_COLUMNS, "successful_runs", "failed_runs",
    "min_throughput_items_per_sec", "median_throughput_items_per_sec",
    "max_throughput_items_per_sec", "mean_throughput_items_per_sec",
    "stdev_throughput_items_per_sec", "throughput_cv_percent",
    "median_wall_time_ms", "median_cpu_time_ms", "median_average_cpu_cores",
    "median_cpu_ns_per_item",
)


def command_output(*args):
    return subprocess.check_output(args, text=True).strip()


def cpu_set(cpu_list):
    ids = set()
    for span in cpu_list.split(","):
        first, _, last = span.partition("-")
        ids.update(range(int(first), int(last or first) + 1))
    return ids


def topology_environment(layouts=LAYOUTS):
    os_release = Path("/etc/os-release").read_text()
    cpu_info = command_output("lscpu")
    if "ID=arch" not in os_release.splitlines() or "i9-14900HX" not in cpu_info:
        raise ValueError("this matrix requires the Arch Linux i9-14900HX host")

    lscpu_cores = {}
    for line in command_output("lscpu", "-b", "-p=CPU,CORE,SOCKET").splitlines():
        if not line.startswith("#"):
            cpu, core, socket = line.split(",")
            lscpu_cores[int(cpu)] = (socket, core)

    pmu = Path("/sys/bus/event_source/devices")
    p_list = (pmu / "cpu_core/cpus").read_text().strip()
    e_list = (pmu / "cpu_atom/cpus").read_text().strip()
    p_cpus, e_cpus = cpu_set(p_list), cpu_set(e_list)
    allowed = os.sched_getaffinity(0)
    sysfs_cores, siblings, governors = {}, {}, {}
    for cpu in sorted(lscpu_cores):
        directory = Path(f"/sys/devices/system/cpu/cpu{cpu}")
        topology = directory / "topology"
        sysfs_cores[cpu] = tuple((topology / entry).read_text().strip()
                                 for entry in ("physical_package_id", "core_id"))
        siblings[cpu] = (topology / "thread_siblings_list").read_text().strip()
        try:
            governors[cpu] = (directory / "cpufreq/scaling_governor").read_text().strip()
        except OSError:
            governors[cpu] = "unavailable"

    masks = []
    for layout, cpus in layouts.items():
        selected = cpu_set(cpus)
        unavailable = selected - (allowed & lscpu_cores.keys())
        if unavailable:
            raise ValueError(f"{layout}: CPUs {sorted(unavailable)} are offline or outside affinity")
        expected_type = e_cpus if layout == "2_ecores" else p_cpus
        wrong_type = selected - expected_type
        if wrong_type:
            raise ValueError(f"{layout}: CPUs {sorted(wrong_type)} have the wrong core type")
        cores = 1 if layout == "smt" else len(selected)
        if any(len({mapping[cpu] for cpu in selected}) != cores
               for mapping in (lscpu_cores, sysfs_cores)):
            raise ValueError(f"{layout}: expected {cores} distinct physical cores for CPUs {cpus}")
        if layout == "smt" and any(cpu_set(siblings[cpu]) != selected for cpu in selected):
            raise ValueError(f"{layout}: CPUs {cpus} are not the expected SMT sibling pair")
        actual = cpu_set(command_output(
            "taskset", "-c", cpus, sys.executable, "-c",
            "import os; print(','.join(map(str, sorted(os.sched_getaffinity(0)))))",
        ))
        if actual != selected:
            raise ValueError(f"{layout}: taskset requested CPUs {cpus}, got {sorted(actual)}")
        masks.append(f"{layout}: cpus={cpus} mask=0x{sum(1 << cpu for cpu in actual):x}")

    sysfs_table = ["CPU PACKAGE CORE SMT_SIBLINGS GOVERNOR"]
    sysfs_table.extend(f"{cpu} {' '.join(sysfs_cores[cpu])} {siblings[cpu]} {governors[cpu]}"
                       for cpu in sysfs_cores)
    return "\n\n".join((
        command_output("uname", "-srm"), os_release.strip(), cpu_info,
        command_output("lscpu", "-e=CPU,CORE,SOCKET,NODE,ONLINE"),
        "\n".join(sysfs_table), f"P-Core CPUs={p_list}\nE-Core CPUs={e_list}",
        command_output("taskset", "-pc", str(os.getpid())),
        command_output("taskset", "-p", str(os.getpid())),
        "\n".join(masks),
    ))


def config(layout, producers, consumers, capacity, implementation="cv_queue"):
    return (implementation, layout, LAYOUTS[layout], str(producers), str(consumers),
            str(capacity), str(TOTAL))


def validate_metrics(fields, total):
    wall, cpu, rate, cores, cpu_ns = map(float, fields)
    if not all(math.isfinite(value) for value in (wall, cpu, rate, cores, cpu_ns)) or wall <= 0 or cpu < 0:
        raise ValueError("invalid timing values")
    if not math.isclose(rate, total * 1000 / wall, rel_tol=1e-6):
        raise ValueError("throughput does not match total_items / wall time")
    if not math.isclose(cores, cpu / wall, rel_tol=0, abs_tol=1e-6):
        raise ValueError("average_cpu_cores does not match CPU time / wall time")
    if not math.isclose(cpu_ns, cpu * 1_000_000 / total, rel_tol=0, abs_tol=1e-6):
        raise ValueError("cpu_ns_per_item does not match CPU time / total_items")


def run_sample(directory, bench, phase, key, repeat):
    implementation, layout, cpus, *args = key
    cmd = ["timeout", TIMEOUT, "taskset", "-c", cpus, str(bench), *args]
    if implementation != "cv_queue":
        cmd.append(implementation)
    result = subprocess.run(cmd, capture_output=True, text=True, errors="replace")
    code = result.returncode
    status = "timeout" if code == 124 else "failed"
    fields = [""] * len(METRICS)
    reason = ""
    if code == 0:
        try:
            if result.stderr.strip():
                raise ValueError("benchmark wrote to stderr")
            header, data = csv.reader(io.StringIO(result.stdout), strict=True)
            if tuple(header) != BENCH_COLUMNS or data[:5] != [implementation, *args]:
                raise ValueError("unexpected benchmark CSV header or configuration")
            metrics = data[5:]
            total = int(args[-1])
            candidate = [*metrics, f"{float(metrics[1]) * 1_000_000 / total:.6f}"]
            validate_metrics(candidate, total)
            fields, status = candidate, "ok"
        except (csv.Error, ValueError, IndexError) as error:
            status, reason = "invalid_output", str(error)
    if status != "ok":
        message = f"{phase} repeat={repeat} {layout} {status} exit={code} {shlex.join(cmd)}"
        print(message, file=sys.stderr)
        with (directory / "errors.log").open("a") as log:
            log.write(f"{message}\n{reason}\nstdout:\n{result.stdout}\nstderr:\n{result.stderr}\n")
    return dict(zip(RAW_COLUMNS, (*key, str(repeat), *fields, status, str(code))))


def run_phase(directory, bench, phase, plan, path):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, RAW_COLUMNS, lineterminator="\n")
        writer.writeheader()
        previous = None
        for key, repeat in plan:
            if repeat != previous:
                print(f"{phase} round {repeat}", flush=True)
            writer.writerow(run_sample(directory, bench, phase, key, repeat))
            stream.flush()
            previous = repeat


def read_csv(path, columns):
    with path.open(newline="") as stream:
        reader = csv.DictReader(stream, strict=True)
        if tuple(reader.fieldnames or ()) != columns:
            raise ValueError(f"{path}: unexpected CSV header")
        rows = list(reader)
    if any(None in row or None in row.values() for row in rows):
        raise ValueError(f"{path}: malformed CSV row")
    return rows


def row_key(row):
    return tuple(row[column] for column in CONFIG_COLUMNS)


def audit_samples(path, plan):
    rows = read_csv(path, RAW_COLUMNS)
    if [(row_key(row), int(row["repeat"])) for row in rows] != plan:
        raise ValueError(f"{path}: missing, duplicate, or out-of-order samples")
    statuses = Counter()
    for row in rows:
        status, code = row["status"], int(row["exit_code"])
        fields = [row[column] for column in METRICS]
        expected_status = "timeout" if code == 124 else "failed" if code else "invalid_output"
        if status == "ok" and code == 0:
            validate_metrics(fields, int(row["total_items"]))
        elif status != expected_status or any(fields):
            raise ValueError(f"{path}: inconsistent status, exit code, or metrics for {row}")
        statuses[status] += 1
    return rows, statuses


def summarize(rows, configs):
    for key in configs:
        trials = [row for row in rows if row_key(row) == key]
        successful = [row for row in trials if row["status"] == "ok"]
        metrics = [""] * 10
        if successful:
            rates = [float(row["throughput_items_per_sec"]) for row in successful]
            average = mean(rates)
            deviation = stdev(rates) if len(rates) > 1 else None
            medians = [median(float(row[column]) for row in successful)
                       for column in ("wall_time_ms", "cpu_time_ms", "average_cpu_cores", "cpu_ns_per_item")]
            values = [min(rates), median(rates), max(rates), average, deviation,
                      deviation / average * 100 if deviation is not None else None, *medians]
            metrics = ["" if value is None else f"{value:.6f}" for value in values]
        yield dict(zip(SUMMARY_COLUMNS, (*key, str(len(successful)),
                                        str(len(trials) - len(successful)), *metrics)))


def main():
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_root", nargs="?", type=Path, default=repo / "build/lab02-benchmark/topology")
    args = parser.parse_args()
    os.environ["LC_ALL"] = "C"

    host = topology_environment()
    configs = [config(layout, 1, 1, capacity)
               for layout in ("single_cpu", "smt", "2_pcores", "2_ecores") for capacity in (1, 256)]
    configs += [config(layout, 4, 4, capacity)
                for layout in ("2_pcores", "4_pcores", "8_pcores") for capacity in (1, 256)]
    configs += [config("4_pcores", 2, 2, 256), config("4_pcores", 2, 2, 4096),
                config("8_pcores", 4, 4, 4096)]
    if len(configs) != 17 or len(set(configs)) != 17:
        raise ValueError("expected 17 distinct configurations")
    warmup_plan = [(key, 1) for key in configs]
    measured_plan = [(key, repeat) for repeat in range(1, REPEATS + 1)
                     for key in (configs if repeat % 2 else reversed(configs))]

    root = args.output_root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="run.", dir=root))
    print(f"Results directory: {directory}", flush=True)
    bench = directory / "bench"
    build = ("g++", "-std=c++20", "-O3", "-DNDEBUG", "-Wall", "-Wextra", "-Wpedantic",
             "-pthread", str(repo / "lab02/benchmark.cpp"), "-o", str(bench))
    order = "\n".join(f"{index:2} {key[1]} cpus={key[2]} {key[3]}P{key[4]}C capacity={key[5]}"
                      for index, key in enumerate(configs, 1))
    (directory / "environment.txt").write_text(
        f"started_utc={datetime.now(timezone.utc).isoformat()}\nbuild_command={shlex.join(build)}\n"
        f"{command_output('g++', '--version')}\n\n{host}\n\n"
        "wall_clock=std::chrono::steady_clock\ncpu_clock=CLOCK_PROCESS_CPUTIME_ID\n"
        f"payload=std::uint64_t\ntotal_items={TOTAL}\nwarmups=1\nrepeats={REPEATS}\ntimeout={TIMEOUT}\n"
        f"run_command=timeout {TIMEOUT} taskset -c <cpus> {shlex.quote(str(bench))} "
        "<producers> <consumers> <capacity> <total_items>\n"
        "All warmups run first in forward order. Odd rounds run forward, even rounds backward.\n"
        f"Forward configuration order\n{order}\n"
    )
    subprocess.run(build, check=True)

    for key in (configs[0], configs[3], configs[-1]):
        smoke = run_sample(directory, bench, "smoke", (*key[:-1], "4000"), 1)
        if smoke["status"] != "ok":
            raise ValueError("affinity smoke test failed")
        print(f"Smoke PASS: {key[1]} {key[3]}P{key[4]}C capacity={key[5]}", flush=True)

    raw = directory / "raw.csv"
    warmups = directory / "warmups.csv"
    summary = directory / "summary.csv"
    run_phase(directory, bench, "warmup", warmup_plan, warmups)
    run_phase(directory, bench, "measured", measured_plan, raw)
    _, warm_status = audit_samples(warmups, warmup_plan)
    rows, measured_status = audit_samples(raw, measured_plan)
    with summary.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, SUMMARY_COLUMNS, lineterminator="\n")
        writer.writeheader()
        writer.writerows(summarize(rows, configs))
    if read_csv(summary, SUMMARY_COLUMNS) != list(summarize(read_csv(raw, RAW_COLUMNS), configs)):
        raise ValueError("summary.csv differs from raw.csv")

    print(f"CSV audit PASS: {len(configs)} configurations, {len(rows)} measured, {len(warmup_plan)} warmups")
    for phase, statuses in (("Warmup", warm_status), ("Measured", measured_status)):
        print(f"{phase}: {statuses['ok']} ok, {statuses['timeout']} timeouts, "
              f"{statuses['failed']} failed, {statuses['invalid_output']} invalid output")
    return int(warm_status["ok"] != len(warmup_plan) or measured_status["ok"] != len(measured_plan))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError) as error:
        sys.exit(str(error))
