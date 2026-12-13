#!/usr/bin/env python3
"""Recreate the Lab02 SVG figures from the archived formal measurements."""

import csv
from io import StringIO
from pathlib import Path
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter


LAB = Path(__file__).resolve().parents[1]
DATA, FIGURES = LAB / "data", LAB / "figures"
CV, SEMAPHORE = "#245991", "#b65329"
SERIES = {"cv_queue": ("CV", CV, "o"), "semaphore_queue": ("Semaphore", SEMAPHORE, "s")}
MODELS = ((1, 1), (2, 2), (4, 4), (4, 1), (1, 4))
CAPACITIES = (1, 16, 256, 4096)
LAYOUT_LABELS = {
    "single_cpu": "Single CPU",
    "smt": "SMT",
    "2_pcores": "2 P-cores",
    "2_ecores": "2 E-cores",
    "4_pcores": "4 P-cores",
    "8_pcores": "8 P-cores",
}


def read_formal(phase, name="raw.csv"):
    with (DATA / phase / name).open(newline="", encoding="utf-8") as source:
        return [row for row in csv.DictReader(source) if row["status"] == "ok"]


def subset(rows, **fields):
    selected = [row for row in rows if all(row[key] == str(value) for key, value in fields.items())]
    if not selected:
        raise ValueError(f"No formal measurements for {fields}")
    return selected


def throughput(row):
    return float(row["throughput_items_per_sec"]) / 1_000_000


def cpu_cost(row):
    return float(row["cpu_time_ms"]) * 1_000_000 / int(row["total_items"])


def save(figure, stem):
    buffer = StringIO()
    figure.savefig(buffer, format="svg", metadata={"Date": None})
    lines = (line.rstrip(" \t") for line in buffer.getvalue().splitlines())
    (FIGURES / f"{stem}.svg").write_text("\n".join(lines) + "\n", encoding="utf-8")
    plt.close(figure)


def log_axis(axis, dimension="y"):
    getattr(axis, "set_" + dimension + "scale")("log")
    ticks = getattr(axis, dimension + "axis")
    ticks.set_major_locator(LogLocator(base=10, subs=(1, 2, 5)))
    ticks.set_major_formatter(FuncFormatter(lambda value, _: f"{value:g}"))
    ticks.set_minor_locator(LogLocator(base=10, subs=(3, 4, 6, 7, 8, 9)))
    ticks.set_minor_formatter(NullFormatter())


def plot_capacity(rows):
    fig, axes = plt.subplots(1, 2, figsize=(11, 4.1), layout="constrained")
    fig.suptitle("CV queue · Capacity and thread count", fontweight="bold")
    positions = list(range(len(CAPACITIES)))
    for axis, measure, ylabel in zip(axes, (throughput, cpu_cost),
                                     ("Throughput (M items/s, log)", "CPU ns/item (log)")):
        for (p, c), marker, dash in zip(MODELS, ("o", "s", "^", "D", "v"),
                                       ("-", "--", "-.", ":", (0, (6, 2, 1, 2)))):
            values = [median(map(measure, subset(rows, producers=p, consumers=c, capacity=cap)))
                      for cap in CAPACITIES]
            axis.plot(positions, values, color=CV, marker=marker, linestyle=dash, label=f"{p}P{c}C")
        log_axis(axis)
        axis.set(xticks=positions, xticklabels=CAPACITIES, xlabel="Queue capacity", ylabel=ylabel)
    fig.legend(*axes[0].get_legend_handles_labels(), loc="outside lower center", ncols=5)
    save(fig, "capacity_throughput")


def plot_topology(rows):
    fig, axes = plt.subplots(1, 3, figsize=(12.2, 4.1), layout="constrained")
    fig.suptitle("CV queue · CPU topology", fontweight="bold")
    spsc = ("single_cpu", "smt", "2_pcores", "2_ecores")
    mpmc = ("2_pcores", "4_pcores", "8_pcores")
    panels = ((1, spsc, throughput, "1P1C", "Throughput (M items/s, log)"),
              (4, mpmc, throughput, "4P4C", "Throughput (M items/s, log)"),
              (4, mpmc, cpu_cost, "4P4C", "CPU ns/item (log)"))
    for axis, (workers, layouts, measure, title, ylabel) in zip(axes, panels):
        positions = list(range(len(layouts)))
        for capacity, marker, dash in ((1, "s", "--"), (256, "o", "-")):
            values = [median(map(measure, subset(rows, layout=layout, capacity=capacity,
                                                producers=workers, consumers=workers)))
                      for layout in layouts]
            axis.plot(positions, values, color=CV, marker=marker, linestyle=dash, label=f"Capacity {capacity}")
        log_axis(axis)
        axis.set(title=title, ylabel=ylabel, xticks=positions,
                 xticklabels=[LAYOUT_LABELS[key] for key in layouts])
    fig.legend(*axes[0].get_legend_handles_labels(), loc="outside lower center", ncols=2)
    save(fig, "cpu_topology")


def plot_perf(rows):
    cases = ("B1", "B2", "B3", "C2", "C3")
    labels = ("1P1C\nSingle", "1P1C\nSMT", "1P1C\n2 P-cores", "4P4C\n4 P-cores", "4P4C\n8 P-cores")
    fig, axes = plt.subplots(1, 3, figsize=(12.5, 3.9), layout="constrained")
    fig.suptitle("CV queue · User-space PMU counters · Capacity 256", fontweight="bold")
    positions = list(range(len(cases)))
    metrics = (("cycles_per_item", "Cycles/item"), ("instructions_per_item", "Instructions/item"), ("ipc", "IPC"))
    for axis, (field, title) in zip(axes, metrics):
        values = [median(float(row[field]) for row in subset(rows, config_id=case)) for case in cases]
        bars = axis.bar(positions, values, width=0.62, color=CV)
        axis.bar_label(bars, fmt="%.3f" if field == "ipc" else "%.0f", padding=4, fontsize=9)
        axis.set(title=title, xticks=positions, xticklabels=labels, ylim=(0, max(values) * 1.16))
    save(fig, "perf_metrics")


def plot_comparison(rows):
    cases = list(dict.fromkeys(tuple(row[field] for field in ("producers", "consumers", "capacity", "layout"))
                               for row in rows))
    labels = [f"{p}P{c}C · {cap} · {LAYOUT_LABELS[layout]}" for p, c, cap, layout in cases]
    fig, axes = plt.subplots(1, 2, figsize=(11.5, 5.25), sharey=True, layout="constrained")
    fig.suptitle("CV vs. Semaphore · Median and observed min–max", fontweight="bold")
    for axis, measure, title in zip(axes, (throughput, cpu_cost),
                                    ("Throughput (M items/s, log)", "CPU ns/item (log)")):
        for offset, (implementation, (label, color, marker)) in zip((-0.15, 0.15), SERIES.items()):
            samples = [list(map(measure, subset(rows, implementation=implementation, producers=p,
                                                consumers=c, capacity=cap, layout=layout)))
                       for p, c, cap, layout in cases]
            medians = [median(values) for values in samples]
            extent = [[value - min(group) for value, group in zip(medians, samples)],
                      [max(group) - value for value, group in zip(medians, samples)]]
            axis.errorbar(medians, [i + offset for i in range(len(cases))], xerr=extent,
                          fmt=marker, color=color, capsize=3, elinewidth=1.4, label=label)
        log_axis(axis, "x")
        axis.set(xlabel=title, yticks=range(len(cases)), yticklabels=labels)
        axis.grid(axis="y", visible=False)
        axis.grid(axis="x", visible=True)
    axes[0].invert_yaxis()
    fig.legend(*axes[0].get_legend_handles_labels(), loc="outside lower center", ncols=2)
    save(fig, "cv_vs_semaphore")


def plot_variability(rows):
    fig, axes = plt.subplots(1, 2, figsize=(10.8, 4.1), sharex=True, layout="constrained")
    fig.suptitle("1P1C on two P-cores · All formal samples", fontweight="bold")
    for axis, capacity in zip(axes, (1, 256)):
        for implementation, (label, color, marker) in SERIES.items():
            samples = subset(rows, producers=1, consumers=1, layout="2_pcores", capacity=capacity,
                             implementation=implementation)
            cores = [float(row["average_cpu_cores"]) for row in samples]
            rates = list(map(throughput, samples))
            axis.scatter(cores, rates, color=color, marker=marker, s=55, alpha=0.85, label=label, zorder=3)
            if implementation == "semaphore_queue":
                label_offsets = {"1": (8, 0, "left"), "2": (0, 8, "center"), "3": (-8, 0, "right")}
                for row, x, y in zip(samples, cores, rates):
                    dx, dy, align = label_offsets.get(row["repeat"], (0, 8, "center"))
                    axis.annotate(f"R{row['repeat']}", (x, y), xytext=(dx, dy),
                                  textcoords="offset points", ha=align, va="center", fontsize=9, color=color)
        axis.set(title=f"Capacity {capacity}", xlabel="Average CPU cores", ylabel="Throughput (M items/s)")
        axis.set_ylim(bottom=0)
        axis.margins(x=0.15)
    fig.legend(*axes[0].get_legend_handles_labels(), loc="outside lower center", ncols=2)
    save(fig, "semaphore_variability")


def main():
    plt.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10, "axes.titleweight": "bold",
        "axes.spines.top": False, "axes.spines.right": False, "axes.edgecolor": "#98a4b0",
        "axes.grid": True, "axes.axisbelow": True, "axes.grid.axis": "y",
        "grid.color": "#dce3eb", "grid.linewidth": 0.7, "legend.frameon": False,
        "lines.linewidth": 1.8, "svg.fonttype": "none", "svg.hashsalt": "lab02",
    })
    FIGURES.mkdir(exist_ok=True)
    comparison = read_formal("comparison")
    plot_capacity(read_formal("baseline"))
    plot_topology(read_formal("topology"))
    plot_perf(read_formal("perf_futex", "perf_raw.csv"))
    plot_comparison(comparison)
    plot_variability(comparison)
    print(f"Wrote five SVG figures to {FIGURES}")


if __name__ == "__main__":
    main()
