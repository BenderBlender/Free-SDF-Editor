"""Построить график замеров из журнала стенда скорости S1."""

import argparse
from pathlib import Path
import re
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    log = args.log.read_text(encoding="utf-8-sig")
    sample_count = re.search(r"S1 primitive speed: (\d+) evaluations per repeat", log)
    adapter = re.search(r"^GPU: (.+)$", log, re.MULTILINE)
    repeats = re.findall(r"repeat \d+: CPU ([\d.]+) ms, GPU Dispatch ([\d.]+) ms", log)
    limits = re.search(r"medians: CPU [\d.]+ ms \(< ([\d.]+) ms\), "
                       r"GPU Dispatch [\d.]+ ms \(< ([\d.]+) ms\)", log)
    if not (sample_count and adapter and len(repeats) == 3 and limits):
        parser.error("В журнале ожидается один замер S1 с тремя повторами и порогами.")
    rows = zip(("CPU · цикл вычислений", "GPU · только Dispatch"),
               zip(*(map(float, repeat) for repeat in repeats)),
               map(float, limits.groups()), ("#006e80", "#5654a1"))

    fig, ax = plt.subplots(figsize=(11, 4.1), dpi=100, facecolor="white")
    fig.subplots_adjust(left=0.24, right=0.93, bottom=0.22, top=0.69)
    fig.text(0.055, 0.89, "S1 · Время вычисления SDF примитивов",
             fontsize=22, weight="bold", color="#142c48")
    fig.text(0.056, 0.82, f"{sample_count[1]} вычислений за повтор · {adapter[1]}",
             fontsize=11, color="#44546a")
    fig.text(0.056, 0.035, "Три точки — повторы со смещением по вертикали · подпись — медиана",
             fontsize=10, color="#44546a")

    ax.set(xscale="log", ylim=(-0.55, 1.55), xlabel="Время, мс (логарифмическая шкала)")
    ax.set_xticks([0.01, 0.02, 0.05, 0.1, 0.2, 0.5, 1, 2, 5, 10],
                  ["0,01", "0,02", "0,05", "0,1", "0,2", "0,5", "1", "2", "5", "10"])
    ax.set_xlim(0.008, 15)
    ax.tick_params(axis="both", which="both", length=0, pad=8, labelcolor="#44546a")
    ax.grid(axis="x", color="#dde5ed", linewidth=0.75)
    ax.set_axisbelow(True)
    for spine in ax.spines.values():
        spine.set_visible(False)

    labels = []
    for level, (label, values, limit, color) in zip((1, 0), rows):
        labels.append(label)
        ax.axhspan(level - 0.37, level + 0.37, color="#f3f6fa", zorder=0)
        ax.scatter(values, [level - 0.16, level, level + 0.16], s=47, color=color, zorder=3)
        ax.annotate(f"{median(values):.6f} мс".replace(".", ","), (max(values), level),
                    xytext=(13, 0), textcoords="offset points", va="center", color=color, weight="bold")
        ax.vlines(limit, level - 0.31, level + 0.31, colors="#a24b23", linestyles="--", linewidth=1.5)
        ax.annotate(f"Порог {limit:g} мс".replace(".", ","), (limit, level),
                    xytext=(-8, 0), textcoords="offset points", va="center", ha="right", color="#85401e")
    ax.set_yticks([1, 0], labels)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(args.output)
    plt.close(fig)


if __name__ == "__main__":
    main()
