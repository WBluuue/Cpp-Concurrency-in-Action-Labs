#!/usr/bin/env bash
set -euo pipefail

if (($# > 1)); then
    printf 'Usage: %s [output-root]\n' "$0" >&2
    exit 1
fi

repo_root=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/../.." && pwd)
output_root=${1:-"$repo_root/build/lab02-benchmark"}
mkdir -p -- "$output_root"
result_dir=$(mktemp -d "$(cd -- "$output_root" && pwd)/run.XXXXXX")
printf 'Results directory: %s\n' "$result_dir"

bench=$result_dir/bench
build=(g++ -std=c++20 -O3 -DNDEBUG -Wall -Wextra -Wpedantic -pthread
       "$repo_root/lab02/benchmark.cpp" -o "$bench")
total=400000
timeout_seconds=30
warmups=1
repeats=5

export LC_ALL=C
{
    printf 'started_utc=%s\n' "$(date -u +%FT%TZ)"
    printf 'wall_clock=std::chrono::steady_clock\ncpu_clock=CLOCK_PROCESS_CPUTIME_ID\n'
    printf 'total_items=%s\nwarmups=%s\nrepeats=%s\ntimeout_seconds=%s\n' \
        "$total" "$warmups" "$repeats" "$timeout_seconds"
    printf 'build_command='
    printf ' %q' "${build[@]}"
    printf '\n'
    g++ --version
    uname -srm
    cat /etc/os-release
    lscpu
    lscpu -e=CPU,CORE,SOCKET,NODE,ONLINE
    taskset -pc "$$"
    taskset -p "$$"
} > "$result_dir/environment.txt"
"${build[@]}"

header=implementation,producers,consumers,capacity,total_items,wall_time_ms,cpu_time_ms,throughput_items_per_sec,average_cpu_cores
raw=$result_dir/raw.csv
warmup_csv=$result_dir/warmups.csv
failure_log=$result_dir/failures.log
printf '%s,repeat,status,exit_code\n' "$header" > "$raw"
printf '%s,repeat,status,exit_code\n' "$header" > "$warmup_csv"
: > "$failure_log"
failures=0

run_sample() {
    local file=$1 phase=$2 repeat=$3 producers=$4 consumers=$5 capacity=$6
    local prefix="cv_queue,$producers,$consumers,$capacity,$total"
    local output row status code=0
    local metrics_pattern='^[0-9]+\.[0-9]+(,[0-9]+\.[0-9]+){3}$'

    output=$(timeout "${timeout_seconds}s" "$bench" "$producers" "$consumers" "$capacity" "$total" 2>&1) || code=$?
    row=${output#*$'\n'}
    if ((code == 0)) && [[ ${output%%$'\n'*} == "$header" && $row == "$prefix,"* &&
                           ${row#"$prefix,"} =~ $metrics_pattern ]]; then
        printf '%s,%s,ok,0\n' "$row" "$repeat" >> "$file"
        return
    fi

    case $code in
        0) status=invalid_output ;;
        124) status=timeout ;;
        *) status=failed ;;
    esac
    printf '%s,,,,,%s,%s,%s\n' "$prefix" "$repeat" "$status" "$code" >> "$file"
    printf '%s repeat=%s %s status=%s exit=%s\n%s\n' \
        "$phase" "$repeat" "$prefix" "$status" "$code" "$output" >> "$failure_log"
    printf '%s %s repeat=%s %s (exit %s)\n' "$phase" "$prefix" "$repeat" "$status" "$code" >&2
    ((failures+=1))
}

for counts in 1:1 2:2 4:4 4:1 1:4; do
    producers=${counts%:*}
    consumers=${counts#*:}
    for capacity in 1 16 256 4096; do
        printf '%sP%sC capacity=%s\n' "$producers" "$consumers" "$capacity"
        for ((repeat=1; repeat<=warmups; ++repeat)); do
            run_sample "$warmup_csv" warmup "$repeat" "$producers" "$consumers" "$capacity"
        done
        for ((repeat=1; repeat<=repeats; ++repeat)); do
            run_sample "$raw" measured "$repeat" "$producers" "$consumers" "$capacity"
        done
    done
done

python3 - "$raw" > "$result_dir/summary.csv" <<'PY'
import csv
import sys
from collections import defaultdict
from statistics import median

config_columns = ("implementation", "producers", "consumers", "capacity", "total_items")
groups = defaultdict(list)
with open(sys.argv[1], newline="") as source:
    for row in csv.DictReader(source):
        groups[tuple(row[column] for column in config_columns)].append(row)

writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow((*config_columns, "samples_ok", "samples_failed", "throughput_min_items_per_sec",
                 "throughput_median_items_per_sec", "throughput_max_items_per_sec",
                 "wall_time_median_ms", "cpu_time_median_ms"))
for config, rows in groups.items():
    valid = [row for row in rows if row["status"] == "ok"]
    metrics = [""] * 5
    if valid:
        rates = [float(row["throughput_items_per_sec"]) for row in valid]
        wall = [float(row["wall_time_ms"]) for row in valid]
        cpu = [float(row["cpu_time_ms"]) for row in valid]
        metrics = [f"{value:.6f}" for value in (min(rates), median(rates), max(rates), median(wall), median(cpu))]
    writer.writerow((*config, len(valid), len(rows) - len(valid), *metrics))
PY

printf 'Measurement summary: %s/summary.csv\n' "$result_dir"
((failures == 0))
