#!/usr/bin/env python3
"""Measure CV and Semaphore queues in adjacent, order-alternated pairs."""

import argparse
import csv
from datetime import datetime, timezone
import os
from pathlib import Path
import shlex
import subprocess
import sys
import tempfile

sys.dont_write_bytecode = True
from run_topology import (
    LAYOUTS, SUMMARY_COLUMNS, TIMEOUT, TOTAL, audit_samples, command_output, config,
    read_csv, row_key, run_phase, summarize, topology_environment,
)


MATRIX = (
    ("single_cpu", 1, 1, 1),
    ("2_pcores", 1, 1, 1),
    ("single_cpu", 1, 1, 256),
    ("smt", 1, 1, 256),
    ("2_pcores", 1, 1, 256),
    ("4_pcores", 4, 4, 256),
    ("8_pcores", 4, 4, 256),
)
IMPLEMENTATIONS = ("cv_queue", "semaphore_queue")
REPEATS = 3
MEDIANS = ("median_throughput_items_per_sec", "median_cpu_time_ms", "median_cpu_ns_per_item")
COMPARISON_COLUMNS = (
    "thread_model", "producers", "consumers", "capacity", "layout", "cpus", "total_items",
    *(f"{prefix}_{metric}" for prefix in ("cv", "semaphore") for metric in MEDIANS),
    "semaphore_over_cv_throughput", "semaphore_over_cv_cpu_cost",
)


def paired_plan(pairs, rounds):
    return [(key, repeat) for repeat in range(1, rounds + 1)
            for pair in (pairs if repeat % 2 else reversed(pairs))
            for key in (pair if repeat % 2 else reversed(pair))]


def ratio(semaphore, cv):
    return f"{float(semaphore) / float(cv):.9f}" if semaphore and cv and float(cv) > 0 else ""


def compare(summary, pairs):
    by_key = {row_key(row): row for row in summary}
    for cv_key, semaphore_key in pairs:
        cv, semaphore = by_key[cv_key], by_key[semaphore_key]
        producers, consumers = cv["producers"], cv["consumers"]
        values = (f"{producers}P{consumers}C", producers, consumers, cv["capacity"],
                  cv["layout"], cv["cpus"], cv["total_items"],
                  *(row[metric] for row in (cv, semaphore) for metric in MEDIANS),
                  ratio(semaphore[MEDIANS[0]], cv[MEDIANS[0]]),
                  ratio(semaphore[MEDIANS[2]], cv[MEDIANS[2]]))
        yield dict(zip(COMPARISON_COLUMNS, values))


def write_csv(path, columns, rows):
    with path.open("w", newline="") as stream:
        writer = csv.DictWriter(stream, columns, lineterminator="\n")
        writer.writeheader()
        writer.writerows(rows)


def main():
    repo = Path(__file__).resolve().parents[2]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_root", nargs="?", type=Path, default=repo / "build/lab02-benchmark/comparison")
    args = parser.parse_args()
    os.environ["LC_ALL"] = "C"

    host = topology_environment({layout: LAYOUTS[layout] for layout, *_ in MATRIX})
    pairs = [tuple(config(*case, implementation=implementation) for implementation in IMPLEMENTATIONS)
             for case in MATRIX]
    configs = [key for pair in pairs for key in pair]
    if len(configs) != 14 or len(set(configs)) != 14:
        raise ValueError("expected seven distinct configuration pairs")
    warmup_plan = paired_plan(pairs, 1)
    measured_plan = paired_plan(pairs, REPEATS)

    root = args.output_root.resolve()
    root.mkdir(parents=True, exist_ok=True)
    directory = Path(tempfile.mkdtemp(prefix="run.", dir=root))
    print(f"Results directory: {directory}", flush=True)
    bench = directory / "bench"
    build = ("g++", "-std=c++20", "-O3", "-DNDEBUG", "-Wall", "-Wextra", "-Wpedantic",
             "-pthread", str(repo / "lab02/benchmark.cpp"), "-o", str(bench))
    order = "\n".join(f"{layout} cpus={LAYOUTS[layout]} {p}P{c}C capacity={capacity}"
                      for layout, p, c, capacity in MATRIX)
    (directory / "environment.txt").write_text(
        f"started_utc={datetime.now(timezone.utc).isoformat()}\nbuild_command={shlex.join(build)}\n"
        f"{command_output('g++', '--version')}\n{command_output('ldd', '--version')}\n\n{host}\n\n"
        "wall_clock=std::chrono::steady_clock\ncpu_clock=CLOCK_PROCESS_CPUTIME_ID\n"
        f"payload=std::uint64_t\ncontainer=std::queue\ntotal_items={TOTAL}\nwarmups=1\nrepeats={REPEATS}\n"
        f"run_command=timeout {TIMEOUT} taskset -c <cpus> {shlex.quote(str(bench))} "
        "<producers> <consumers> <capacity> <total_items> [semaphore_queue]\n"
        "Warmups and odd rounds run forward with CV first in every pair. "
        "Even rounds run backward with Semaphore first. Each sample launches a fresh queue. "
        "CV notifies while holding the mutex. Semaphore releases the permit after unlocking.\n"
        f"Forward configuration order\n{order}\n"
    )
    subprocess.run(build, check=True)

    warmups = directory / "warmups.csv"
    raw = directory / "raw.csv"
    summary = directory / "summary.csv"
    comparison = directory / "comparison.csv"
    run_phase(directory, bench, "warmup", warmup_plan, warmups)
    run_phase(directory, bench, "measured", measured_plan, raw)
    _, warm_status = audit_samples(warmups, warmup_plan)
    rows, measured_status = audit_samples(raw, measured_plan)
    measurements = list(summarize(rows, configs))
    write_csv(summary, SUMMARY_COLUMNS, measurements)
    write_csv(comparison, COMPARISON_COLUMNS, compare(measurements, pairs))

    saved_summary = read_csv(summary, SUMMARY_COLUMNS)
    if saved_summary != list(summarize(rows, configs)):
        raise ValueError("summary.csv differs from raw.csv")
    if read_csv(comparison, COMPARISON_COLUMNS) != list(compare(saved_summary, pairs)):
        raise ValueError("comparison.csv differs from summary.csv")

    print(f"CSV audit PASS: {len(pairs)} pairs, {len(rows)} measured, {len(warmup_plan)} warmups")
    for phase, statuses in (("Warmup", warm_status), ("Measured", measured_status)):
        print(f"{phase}: {statuses['ok']} ok, {statuses['timeout']} timeouts, "
              f"{statuses['failed']} failed, {statuses['invalid_output']} invalid output")
    return int(warm_status["ok"] != len(warmup_plan) or measured_status["ok"] != len(measured_plan))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError, subprocess.CalledProcessError, csv.Error) as error:
        sys.exit(str(error))
