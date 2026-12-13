#!/usr/bin/env python3
"""Profile the Lab02 CV queue using separate perf stat and strace runs."""

import argparse
from collections import Counter
import csv
from datetime import datetime, timezone
import io
import math
import os
from pathlib import Path
import shlex
from statistics import median
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from futex_trace import COUNTS, count_futex
from run_topology import BENCH_COLUMNS, LAYOUTS, command_output, topology_environment, validate_metrics


CONFIGS = (
    ("A1", "single_cpu", 1, 1, 1),
    ("A2", "2_pcores", 1, 1, 1),
    ("B1", "single_cpu", 1, 1, 256),
    ("B2", "smt", 1, 1, 256),
    ("B3", "2_pcores", 1, 1, 256),
    ("C1", "2_pcores", 4, 4, 256),
    ("C2", "4_pcores", 4, 4, 256),
    ("C3", "8_pcores", 4, 4, 256),
)
TIMEOUT = "60s"
PERF_TOTAL = 400_000
FUTEX_TOTAL = 40_000
NA = "NA"
KEYS = ("config_id", "implementation", "layout", "cpus", "producers", "consumers", "capacity", "total_items")
EVENTS = {
    "task_clock_ms": "task-clock:u",
    "context_switches_user_scope": "context-switches:u",
    "cpu_migrations_user_scope": "cpu-migrations:u",
    "cycles": "cpu_core/cycles/u",
    "instructions": "cpu_core/instructions/u",
    "cache_references": "cpu_core/cache-references/u",
    "cache_misses": "cpu_core/cache-misses/u",
}
SCHEDULER_TOTALS = ("context_switches", "cpu_migrations")
BENCH_FIELDS = ("benchmark_wall_time_ms", "benchmark_cpu_time_ms",
                "throughput_items_per_sec", "average_cpu_cores")
DERIVED = {
    "cycles_per_item": ("cycles", "total_items", 1),
    "instructions_per_item": ("instructions", "total_items", 1),
    "ipc": ("instructions", "cycles", 1),
    "context_switches_per_1k_items": ("context_switches", "total_items", 1000),
    "cpu_migrations_per_1k_items": ("cpu_migrations", "total_items", 1000),
    "cache_misses_per_item": ("cache_misses", "total_items", 1),
    "cache_miss_percent": ("cache_misses", "cache_references", 100),
}
PERF_METRICS = (*BENCH_FIELDS, *EVENTS, *SCHEDULER_TOTALS, *DERIVED)
RUN_FIELDS = tuple(f"{event}_{field}" for event in EVENTS for field in ("runtime_ns", "running_percent"))
FUTEX_NORMALIZED = {f"{name.removesuffix('_calls') if name != 'futex_calls' else name}_per_1k_items": name
                    for name in COUNTS}
FUTEX_METRICS = (*COUNTS, *FUTEX_NORMALIZED)
PERF_COLUMNS = (*KEYS, "repeat", *PERF_METRICS, *RUN_FIELDS, "counter_notes", "status", "exit_code")
FUTEX_COLUMNS = (*KEYS, "repeat", *FUTEX_METRICS, "status", "exit_code")
SCOPE_NOTE = "Kernel-inclusive context-switch and migration totals unavailable; recorded :u values are separate."


def trial_key(config, total):
    config_id, layout, producers, consumers, capacity = config
    return (config_id, "cv_queue", layout, LAYOUTS[layout], str(producers), str(consumers),
            str(capacity), str(total))


def plan(total, repeats):
    return [(trial_key(config, total), repeat) for repeat in range(1, repeats + 1)
            for config in (CONFIGS if repeat % 2 else reversed(CONFIGS))]


def row_key(row):
    return tuple(row[name] for name in KEYS)


def invoke(stem, args):
    stem.with_suffix(".command").write_text(shlex.join(args) + "\n")
    result = subprocess.run(args, capture_output=True, text=True, errors="replace")
    stem.with_suffix(".stdout").write_text(result.stdout)
    stem.with_suffix(".stderr").write_text(result.stderr)
    return result


def perf_command(cpus, output, events, workload, options=()):
    return ["timeout", TIMEOUT, "taskset", "-c", cpus, "perf", "stat", "-x", ";",
            "--no-big-num", "-o", str(output), *options, "-e", events, "--", *workload]


def read_counters(path):
    """Read stat -x fields: count, unit, event, runtime (ns), percent running."""
    counters = {}
    event_names = {event: name for name, event in EVENTS.items()}
    with path.open(newline="") as stream:
        for fields in csv.reader(stream, delimiter=";"):
            if len(fields) < 5 or fields[2] not in event_names:
                continue
            value, unit, event, runtime, percent = (field.strip() for field in fields[:5])
            name = event_names[event]
            if name in counters:
                raise ValueError(f"duplicate perf stat event {event}")
            if name == "task_clock_ms" and unit not in ("msec", "ms") and not value.startswith("<"):
                raise ValueError(f"unexpected task-clock unit {unit!r}")
            try:
                valid = math.isfinite(float(value)) and float(value) >= 0
            except ValueError:
                valid = False
            counters[name] = (value if valid else NA, runtime or NA, percent or NA,
                              "" if valid else value or "empty count")
    return counters


def probe_events(directory, bench):
    workload = [str(bench), "1", "1", "1", "4000"]
    active, notes = {}, []
    for name, event in EVENTS.items():
        stem = directory / name
        stats = stem.with_suffix(".stat")
        stats.touch()
        result = invoke(stem, perf_command("2,4", stats, event, workload))
        value, _, running, missing = read_counters(stats).get(name, (NA, NA, NA, "no output"))
        if result.returncode == 0 and value != NA:
            active[name] = event
        notes.append(f"{event}: exit={result.returncode} value={value} running_percent={running} {missing}")

    if not active:
        notes.append("No requested counters passed the probe; formal attempts will still be logged.")
    events = []
    for group in (tuple(EVENTS)[:3], ("cycles", "instructions"), ("cache_references", "cache_misses")):
        members = [active[name] for name in group if name in active]
        if members:
            events.append("{" + ",".join(members) + "}" if len(members) > 1 and len(group) == 2 else ",".join(members))
    kernel = directory / "kernel-scope"
    kernel_result = invoke(kernel, perf_command("2", kernel.with_suffix(".stat"),
                           "context-switches,cpu-migrations,cpu_core/cycles/",
                           workload, ("--all-kernel", "-vv")))
    notes.append(f"Kernel-scope probe exit={kernel_result.returncode}; see probes/kernel-scope.stderr")
    return ",".join(events) or "task-clock:u,context-switches:u,cpu-migrations:u", "\n".join(notes)


def benchmark_metrics(stdout, key):
    header, data = csv.reader(io.StringIO(stdout), strict=True)
    if tuple(header) != BENCH_COLUMNS or data[:5] != [key[1], *key[4:]]:
        raise ValueError("unexpected benchmark CSV header or configuration")
    values = data[5:]
    total = int(key[-1])
    cpu_ns = float(values[1]) * 1_000_000 / total
    validate_metrics([*values, cpu_ns], total)
    return dict(zip(BENCH_FIELDS, values))


def ratio(numerator, denominator, scale):
    if numerator == NA or denominator == NA or float(denominator) == 0:
        return NA
    return f"{float(numerator) * scale / float(denominator):.9f}"


def derived_metrics(row):
    return {name: ratio(row[num], row[den], scale) for name, (num, den, scale) in DERIVED.items()}


def futex_metrics(path, total):
    with path.open() as stream:
        counts = count_futex(stream)
    if counts["futex_calls"] != sum(counts[name] for name in
                                    ("futex_wait_calls", "futex_wake_calls", "futex_other_calls")):
        raise ValueError("futex classes do not sum to syscall entries")
    if (counts["wait_eagain"] > counts["futex_wait_calls"]
            or counts["wake_zero"] + counts["wake_positive"] > counts["futex_wake_calls"]
            or counts["wake_return_sum"] < counts["wake_positive"]):
        raise ValueError("inconsistent futex return counts")
    return {**counts, **{name: ratio(counts[count], total, 1000)
                        for name, count in FUTEX_NORMALIZED.items()}}


def run_trial(directory, bench, key, repeat, phase, events):
    is_perf = phase != "futex"
    stem = directory / ("perf" if is_perf else "futex") / f"{phase}-{key[0]}-{repeat}"
    output = stem.with_suffix(".stat" if is_perf else ".strace")
    output.touch()
    workload = [str(bench), *key[4:]]
    if is_perf:
        args = perf_command(key[3], output, events, workload)
    else:
        args = ["timeout", TIMEOUT, "strace", "-f", "-e", "trace=futex", "-o", str(output),
                "taskset", "-c", key[3], *workload]

    result = invoke(stem, args)
    row = dict(zip(KEYS, key))
    row["repeat"], row["exit_code"] = str(repeat), str(result.returncode)
    row.update(dict.fromkeys((*PERF_METRICS, *RUN_FIELDS, "counter_notes") if is_perf else FUTEX_METRICS, NA))
    status = "timeout" if result.returncode == 124 else "failed"
    issue = result.stderr.strip()
    if result.returncode == 0:
        try:
            bench_row = benchmark_metrics(result.stdout, key)
            if is_perf:
                row.update(bench_row)
                counters = read_counters(output)
                notes = [SCOPE_NOTE]
                for name, event in EVENTS.items():
                    value, runtime, percent, missing = counters.get(name, (NA, NA, NA, "event absent"))
                    row[name] = value
                    row[f"{name}_runtime_ns"] = runtime
                    row[f"{name}_running_percent"] = percent
                    if missing:
                        notes.append(f"{event}: {missing}")
                        issue += f"\n{event}: {missing}"
                    elif percent != NA and float(percent) < 90:
                        notes.append(f"{event}: running {percent}%")
                        issue += f"\n{event}: running {percent}%"
                row["counter_notes"] = " | ".join(notes)
                row.update(derived_metrics(row))
                if not any(row[name] != NA for name in EVENTS):
                    raise ValueError("no perf counters available")
            else:
                if output.stat().st_size == 0:
                    raise ValueError("strace emitted no trace")
                row.update(futex_metrics(output, int(key[-1])))
                if row["incomplete_calls"] or row["unmatched_resumes"]:
                    raise ValueError("trace contains incomplete or unmatched futex records")
            status = "ok"
        except (ValueError, IndexError, csv.Error) as error:
            status = "invalid_output"
            issue += f"\n{error}"
    if status != "ok" or issue:
        message = f"{phase} {key[0]} repeat={repeat} status={status} exit={result.returncode}"
        with (directory / "errors.log").open("a") as log:
            log.write(f"{message}\n{issue.strip()}\nSee {stem.name}.stdout/.stderr and raw capture.\n")
        if status != "ok":
            print(message, file=sys.stderr, flush=True)
    row["status"] = status
    return row


def run_phase(directory, bench, phase, schedule, events=None):
    path = directory / {"warmup": "perf_warmups.csv", "perf": "perf_raw.csv", "futex": "futex_raw.csv"}[phase]
    columns = FUTEX_COLUMNS if phase == "futex" else PERF_COLUMNS
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, columns, lineterminator="\n")
        writer.writeheader()
        previous = None
        for key, repeat in schedule:
            if repeat != previous:
                print(f"{phase} round {repeat}", flush=True)
            writer.writerow(run_trial(directory, bench, key, repeat, phase, events))
            stream.flush()
            previous = repeat
    with path.open(newline="") as stream:
        rows = list(csv.DictReader(stream, strict=True))
    if ([(row_key(row), int(row["repeat"])) for row in rows] != schedule
            or any(None in row or None in row.values() for row in rows)):
        raise ValueError(f"{path}: missing, duplicate, malformed, or out-of-order entries")
    for row in rows:
        code, status = int(row["exit_code"]), row["status"]
        expected = ("ok", "invalid_output") if code == 0 else ("timeout",) if code == 124 else ("failed",)
        if status not in expected:
            raise ValueError(f"{path}: status and exit code disagree")
        if status == "ok":
            if phase == "futex":
                derived = {name: ratio(row[count], row["total_items"], 1000)
                           for name, count in FUTEX_NORMALIZED.items()}
            else:
                derived = derived_metrics(row)
            if any(row[name] != value for name, value in derived.items()):
                raise ValueError(f"{path}: normalized metric mismatch")
    return rows


def summarize(path, rows, metrics):
    columns = [*KEYS, "successful_runs", "failed_runs"]
    columns.extend(f"{stat}_{metric}" for metric in metrics for stat in ("min", "median", "max", "available"))
    summary = []
    for key in dict.fromkeys(map(row_key, rows)):
        trials = [row for row in rows if row_key(row) == key]
        valid = [row for row in trials if row["status"] == "ok"]
        fields = [*key, str(len(valid)), str(len(trials) - len(valid))]
        for metric in metrics:
            values = [float(row[metric]) for row in valid if row[metric] != NA]
            fields.extend([f"{stat:.9f}" for stat in (min(values), median(values), max(values))]
                          if values else [NA] * 3)
            fields.append(str(len(values)))
        summary.append(fields)
    with path.open("w", newline="") as stream:
        writer = csv.writer(stream, lineterminator="\n")
        writer.writerow(columns)
        writer.writerows(summary)
    with path.open(newline="") as stream:
        if list(csv.reader(stream)) != [columns, *summary]:
            raise ValueError(f"{path}: summary CSV did not round-trip")


def main():
    repo = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_root", nargs="?", type=Path, default=repo / "build/lab02-benchmark/perf_futex")
    args = parser.parse_args()
    os.environ["LC_ALL"] = "C"
    host = topology_environment({layout: LAYOUTS[layout] for _, layout, *_ in CONFIGS})
    root = args.output_root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="run.", dir=root))
    print(f"Results directory: {directory}", flush=True)
    for name in ("perf", "futex", "probes"):
        (directory / name).mkdir()
    bench = directory / "bench"
    build = ("g++", "-std=c++20", "-O3", "-DNDEBUG", "-Wall", "-Wextra", "-Wpedantic",
             "-pthread", str(repo / "lab02/benchmark.cpp"), "-o", str(bench))
    env = directory / "environment.txt"
    env.write_text(
        f"started_utc={datetime.now(timezone.utc).isoformat()}\nbuild_command={shlex.join(build)}\n"
        f"{command_output('g++', '--version')}\n{command_output('ldd', '--version')}\n"
        f"{command_output('perf', '--version')}\n{command_output('strace', '--version')}\n"
        f"perf_event_paranoid={Path('/proc/sys/kernel/perf_event_paranoid').read_text().strip()}\n\n{host}\n\n"
        "The perf stat interval covers the whole benchmark process and its workers. "
        "Benchmark times cover the internal latch interval.\n"
        "P-Core PMU events are user scope. Cycles/instructions and legacy cache reference/miss counters "
        "are collected in pairs. The cache percentage uses that legacy event pair.\n"
        f"{SCOPE_NOTE}\n"
        "Futex syscall entries include all traced benchmark threads and setup/teardown. "
        "Trace timings are excluded from performance summaries.\n"
        f"perf_total_items={PERF_TOTAL}\nperf_warmups=1\nfutex_total_items={FUTEX_TOTAL}\n"
        f"repeats=3\ntimeout={TIMEOUT}\nOdd rounds forward, even rounds reverse.\n"
        + "\n".join(f"{key[0]} {key[2]} cpus={key[3]} {key[4]}P{key[5]}C capacity={key[6]}"
                    for key, _ in plan(PERF_TOTAL, 1)) + "\n"
    )
    subprocess.run(build, check=True)
    (directory / "perf_list.txt").write_text(command_output("perf", "list", "--details", "hw", "sw") + "\n")
    probes = directory / "probes"
    events, notes = probe_events(probes, bench)
    with env.open("a") as stream:
        stream.write(f"\nPerf probes\n{notes}\nSelected event groups: {events}\n"
                     "Exact invocation for each sample is saved in its .command file.\n")

    warmups = run_phase(directory, bench, "warmup", plan(PERF_TOTAL, 1), events)
    perf_rows = run_phase(directory, bench, "perf", plan(PERF_TOTAL, 3), events)
    tracepoint = probes / "futex-tracepoint"
    tracepoint_result = invoke(tracepoint, perf_command(
        "2", tracepoint.with_suffix(".stat"), "syscalls:sys_enter_futex", [str(bench), "1", "1", "1", "4000"]))
    with env.open("a") as stream:
        stream.write(f"Futex tracepoint capability probe exit={tracepoint_result.returncode}; "
                     "see probes/futex-tracepoint.stderr\n")
    futex_rows = run_phase(directory, bench, "futex", plan(FUTEX_TOTAL, 3))
    summarize(directory / "perf_summary.csv", perf_rows, PERF_METRICS)
    summarize(directory / "futex_summary.csv", futex_rows, FUTEX_METRICS)
    for label, rows in (("Warmup", warmups), ("Perf", perf_rows), ("Futex", futex_rows)):
        print(f"{label}: {len(rows)} records, {dict(Counter(row['status'] for row in rows))}", flush=True)
    return int(any(row["status"] != "ok" for row in (*warmups, *perf_rows, *futex_rows)))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError, csv.Error) as error:
        sys.exit(str(error))
