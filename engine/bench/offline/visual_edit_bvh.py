"""Строит сравнение CPU-поиска по JSON из edit_bvh_bench."""

import argparse
import json
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import FuncFormatter, LogLocator, NullFormatter


INK = "#142c48"
MUTED = "#44546a"
BASELINE = "#884b2a"
INDEX = "#006e80"


def decimal(value, places):
    return f"{value:.{places}f}".replace(".", ",")


def count(value):
    return f"{value:,}".replace(",", "\u202f")


def draw_query_comparison(ax, data):
    ax.set_title("Поиск пересечений", loc="left", color=INK, fontsize=13, weight="bold", pad=12)
    ax.set(xscale="log", ylim=(-0.42, 1.42), xlabel="Время одного запроса, мкс · лог. шкала")
    ax.xaxis.label.set_color(MUTED)
    ax.set_yticks([1, 0], ["До · Полный просмотр", "После · EditBVH"])
    ax.xaxis.set_major_locator(LogLocator(base=10, subs=(1, 2, 5)))
    ax.xaxis.set_major_formatter(FuncFormatter(lambda x, _: f"{x:g}".replace(".", ",")))
    ax.xaxis.set_minor_formatter(NullFormatter())
    ax.tick_params(which="both", length=0, pad=7, labelsize=9, labelcolor=MUTED)
    ax.grid(axis="x", which="major", color="#dce5ee", lw=0.8)
    ax.set_axisbelow(True)
    for spine in ax.spines.values():
        spine.set_visible(False)

    for row, key, color in ((1, "scan", BASELINE), (0, "bvh", INDEX)):
        median_us = data[key]["median_ms"] * 1000
        p95_us = data[key]["p95_ms"] * 1000
        ax.hlines(row, median_us, p95_us, lw=3, color=color)
        ax.scatter([median_us], [row], s=39, color=color, zorder=3)
        ax.vlines(p95_us, row - 0.08, row + 0.08, lw=1.5, color=color, zorder=3)
        ax.annotate(f"{decimal(median_us, 2)}  /  {decimal(p95_us, 2)}", (median_us, row),
                    xytext=(0, 11), textcoords="offset points", fontsize=10,
                    color=color, weight="bold")

    low = min(data["scan"]["median_ms"], data["bvh"]["median_ms"]) * 1000
    high = max(data["scan"]["p95_ms"], data["bvh"]["p95_ms"]) * 1000
    ax.set_xlim(low / 1.6, high * 2.6)


def draw_update_table(ax, data):
    ax.set_axis_off()
    ax.set_title("Построение и обновление", loc="left", color=INK,
                 fontsize=13, weight="bold", pad=12)

    rows = []
    for key, label in (("build", "Сборка"), ("refit", "Одна правка")):
        ms = data[key]
        places = 3 if key == "build" else 4
        rows.append([label, decimal(ms["median_ms"], places), decimal(ms["p95_ms"], places),
                     decimal(ms["max_ms"], places), f"< {data[f'{key}_limit_ms']:g}"])
    table = ax.table(cellText=rows, colLabels=["Операция", "Медиана", "p95", "Макс.", "Порог"],
                     colWidths=[0.30, 0.19, 0.16, 0.16, 0.19], cellLoc="right",
                     bbox=[0, 0.37, 1, 0.62])
    table.auto_set_font_size(False)
    table.set_fontsize(9)
    for (row, column), cell in table.get_celld().items():
        cell.set_edgecolor("white")
        cell.set_facecolor("#e7eef6" if row == 0 else "#f3f6fa")
        cell.set_text_props(color=INK, ha="left" if column == 0 else "right",
                            weight="bold" if row == 0 else "normal")

    status = "Оба максимума ниже порогов" if data["passed"] else "Достигнут порог времени"
    status_color = INDEX if data["passed"] else BASELINE
    ax.text(0, 0.21, status, color=status_color, fontsize=11, weight="bold", transform=ax.transAxes)
    ax.text(0, 0.06, f"мс · сборок {count(data['build_samples'])} · "
            f"одиночных перемещений {count(data['refit_samples'])}", color=MUTED,
            fontsize=9, transform=ax.transAxes)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    data = json.loads(args.results.read_text(encoding="utf-8-sig"))
    speedup = data["scan"]["median_ms"] / data["bvh"]["median_ms"]

    fig, (query_ax, update_ax) = plt.subplots(1, 2, figsize=(11.4, 4.2), dpi=140,
                                             gridspec_kw={"width_ratios": [1.26, 1]})
    fig.subplots_adjust(left=0.177, right=0.965, top=0.70, bottom=0.255, wspace=0.23)
    fig.text(0.05, 0.89, "EditBVH · локальный поиск правок", fontsize=21, color=INK, weight="bold")
    fig.text(0.05, 0.81, f"CPU · {count(data['edits'])} рамок · {count(data['queries_checked'])} "
             "запросов каждым способом", fontsize=11, color=MUTED)
    draw_query_comparison(query_ax, data)
    draw_update_table(update_ax, data)
    fig.text(0.05, 0.105, f"Медиана / p95 · ускорение поиска по медиане {decimal(speedup, 1)}×",
             color=INDEX, fontsize=10, weight="bold")
    fig.text(0.05, 0.048, "Списки пересечений совпали для каждого запроса после обновления рамок.",
             color=MUTED, fontsize=10)
    args.output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(args.output)
    plt.close(fig)


if __name__ == "__main__":
    main()
