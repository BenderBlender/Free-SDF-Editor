"""Строит автономный отчёт по дампам oracle_frame_bench."""

import argparse
import json
from base64 import b64encode
from dataclasses import dataclass
from html import escape
from math import isclose, isfinite
from pathlib import Path
from re import split
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import ListedColormap, SymLogNorm
from matplotlib.patches import Patch, Rectangle
import numpy as np


MODES = {
    "cache": ("A · Атлас R16_SNORM", "#397d80"),
    "hybrid": ("B · Атлас + точное поле", "#a45175"),
    "exact": ("C · Точное поле", "#4e6196"),
}
WIDTHS = {64, 320, 640, 1280, 2560}
CROP = (-16, 60, -2, 39)  # Одна физическая область контактной площадки и ряда отверстий.
MASK_COLORS = ("#e8eef3", "#536f81", "#be2978", "#eb842d")
MASK_LABELS = ("Оба промахнулись", "Оба попали", "Только B", "Только C")
INTERVAL_FIELDS = ("reference_hits", "observed_hits", "matched_hits", "matched_misses", "missed", "false_hits")
TRAVERSAL_COUNTERS = ("iterations", "interval_queries", "interval_jumps")


def require(condition, message):
    if not condition:
        raise ValueError(message)


def count(value, limit, name):
    require(type(value) is int and 0 <= value <= limit, f"{name} — недопустимый счётчик")
    return value


def measure(value, name):
    require(type(value) in (int, float) and isfinite(value) and value >= 0, f"{name} — недопустимое число")
    return value


def check_errors(errors, expected_count, label):
    require(count(errors["count"], expected_count, label) == expected_count,
            f"{label} — неверное число ошибок")
    p99, maximum = errors["p99_mm"], errors["max_mm"]
    if not expected_count:
        require(p99 is None and maximum is None, f"{label} — ожидаются пустые метрики")
        return
    require(measure(p99, label) <= measure(maximum, label), f"{label} — p99 больше максимума")


def check_classification(raw, total, label):
    ref, observed, paired, absent, missed, false = [count(raw[key], total, label) for key in INTERVAL_FIELDS]
    require(ref == paired + missed and observed == paired + false and paired + absent + missed + false == total,
            f"{label} — суммы классификаций расходятся")


def check_header(meta):
    require(meta["format"] == "float32_le" and meta["plane_order"] == ["depth", "R", "G", "B"]
            and meta["pixel_order"] == "row_major", "Неизвестный формат дампа")
    width, height = meta["width"], meta["height"]
    require(type(width) is int and width in WIDTHS and type(height) is int and height == width * 9 // 16,
            "Размер кадра не соответствует схеме")
    require(meta["scene"] == "oracle_s2_1000" and meta["source_edits"] == 1000 and meta["jobs"] == 1456
            and meta["ray_axis"] == "+Z" and meta["ray_z_mm"] == [-14, 14] and meta["frame_width_mm"] == 200
            and meta["atlas_spacing_mm"] == 1, "Неизвестная сцена или камера")
    rays = count(meta["interval_rays"], width * height, "interval_rays")
    stratified, targeted, full = (count(meta[key], rays, key)
                                  for key in ("interval_stratified", "interval_targeted", "interval_full_frame"))
    require(stratified + targeted + full == rays
            and ((full == width * height) if width == 64 else (stratified == 2048 and full == 0)),
            "Неверный состав выборки interval oracle")
    require(1 <= count(meta["batch_groups"], 128, "batch_groups"), "Пустой пакет Dispatch")
    require(1 <= count(meta["selected_total"], meta["jobs"] * meta["source_edits"], "selected_total"),
            "Пустой набор кирпичных программ")
    require(isclose(measure(meta["pixel_mm"], "pixel_mm"), 200 / width, rel_tol=1e-7)
            and isclose(measure(meta["band_mm"], "band_mm"), 3**0.5 / 2, rel_tol=1e-7),
            "Масштаб пикселя или лента атласа расходятся с камерой")
    for key in ("epsilon_mm", "normal_step_mm", "exact_error_mm", "advance_error_mm", "residual_bound_mm"):
        require(measure(meta[key], key) > 0, f"{key} должен быть положительным")
    require(1 <= count(meta["max_steps"], 512, "max_steps"), "Нулевой предел шагов")
    for key in ("pack_cpu_ms", "certify_cpu_ms", "reference_cpu_ms", "preflight_bake_gpu_ms"):
        measure(meta[key], key)
    cert = meta["certification"]
    nodes = meta["jobs"] * 8**3
    require(count(cert["nodes"], nodes, "certification.nodes") == nodes, "Число сертифицированных текселей расходится")
    require(count(cert["full_double_checks"], nodes, "full_double_checks") > 0
            and count(cert["hardware_probes"], 512, "hardware_probes") > 0, "Пустая сертификация атласа")
    for key in ("node_error_mm", "node_error_up_mm", "full_error_mm", "probe_error_mm"):
        measure(cert[key], key)
    require(cert["node_error_mm"] <= cert["node_error_up_mm"], "Верхняя граница ошибки текселя занижена")
    return width, height


def check_mode(record, name, pixels, meta):
    require(record["file"] == name + ".f32", f"{name} — неверное имя файла")
    require(count(record["hits"], pixels, name) + count(record["misses"], pixels, name) == pixels,
            f"{name} — число пикселей расходится")
    repeats = record["repeats"]
    require([item["phase"] for item in repeats] == ["warmup", "measured", "measured", "measured"],
            f"{name} — ожидаются разогрев и три замера")
    for item in repeats:
        for key in ("sample_gpu_ms", "bake_gpu_ms"):
            measure(item[key], key)
    interval = record["interval"]
    check_classification(interval, meta["interval_rays"], f"{name} / interval")
    require(interval["observed_hits"] <= record["hits"]
            and meta["interval_rays"] - interval["observed_hits"] <= record["misses"],
            f"{name} — число попаданий на контрольной выборке расходится с кадром")
    check_errors(record["interval_depth_error"], interval["matched_hits"], f"{name} / interval depth")
    residual = record["full_double_residual"]
    check_errors(residual, interval["observed_hits"], f"{name} / residual")
    if name == "cache":
        checks = count(record["cache_checks"], meta["interval_rays"], "cache_checks")
        require(checks == meta["interval_rays"], "Неполная проверка CPU-атласа")
        count(record["filter_ambiguous"], checks, "filter_ambiguous")
        check_classification(record["cpu_cache"], checks, "CPU-атлас")
        check_errors(record["cpu_cache_depth_error"], record["cpu_cache"]["matched_hits"], "CPU-атлас / глубина")
        # Старые дампы содержат только прежний маркер схемы. Его значение не участвует в отчёте.
        require("cache_filter_diagnostic" in record or "cache_filter_bound_mm" in meta,
                "Отсутствует диагностика фильтра режима A")
        if "cache_filter_diagnostic" in record:
            diagnostic = record["cache_filter_diagnostic"]
            count(record["manual_ambiguous"], checks, "manual_ambiguous")
            for key in ("sample_gpu_ms", "bake_gpu_ms"):
                measure(diagnostic[key], key)
            bias = measure(diagnostic["max_abs_bias_mm"], "max_abs_bias_mm")
            guard = measure(diagnostic["manual_arithmetic_guard_mm"], "manual_arithmetic_guard_mm")
            require(bias <= 2 * meta["band_mm"] and guard > 0, "Неверные границы диагностики фильтра A")
    else:
        eps = count(record["strict_miss_epsilon_hits"], interval["false_hits"], "epsilon-only")
        require(eps == interval["false_hits"], f"{name} — epsilon-only расходится со строгими расхождениями")
        require(residual["max_mm"] is None or residual["max_mm"] <= meta["residual_bound_mm"],
                f"{name} — остаток поля выходит за допуск")
    if "traversal" in record:
        traversal = record["traversal"]
        for key in ("diagnostic_sample_gpu_ms", "diagnostic_bake_gpu_ms"):
            measure(traversal[key], key)
        for key in TRAVERSAL_COUNTERS:
            stats = traversal[key]
            total = count(stats["sum"], (1 << 64) - 1, key)
            maximum = count(stats["max"], total, key)
            require(total <= maximum * pixels, f"{name} — сумма {key} превышает максимум на пиксель")


def read_frame(path, width, height, declared_hits):
    values_expected = 4 * width * height
    require(path.stat().st_size == values_expected * 4, f"{path.name} — неверный размер файла")
    values = np.fromfile(path, dtype="<f4", count=values_expected)
    require(values.size == values_expected, f"{path.name} — неполное чтение")
    values = values.reshape(4, height, width)
    depth, rgb = values[0], values[1:]
    hits = np.isfinite(depth)
    require(np.all((hits & (depth >= -14) & (depth <= 14)) | np.isposinf(depth)),
            f"{path.name} — глубина вне [-14, 14] или недопустимое бесконечное значение")
    require(np.count_nonzero(hits) == declared_hits, f"{path.name} — маска расходится с метаданными")
    require(np.all(np.isfinite(rgb) & (rgb >= 0) & (rgb <= 1)), f"{path.name} — RGB вне [0, 1] или неконечен")
    return values


def compare_bc(hybrid, exact):
    hit_b, hit_c = np.isfinite(hybrid), np.isfinite(exact)
    paired = hit_b & hit_c
    mask = np.where(paired, 1, np.where(hit_b, 2, np.where(hit_c, 3, 0))).astype(np.uint8)
    delta = np.abs(hybrid[paired].astype(np.float64) - exact[paired])
    counts = np.bincount(mask.ravel(), minlength=4)
    rank = (99 * len(delta) + 99) // 100 - 1
    stats = {
        "both_miss": int(counts[0]), "hybrid_only": int(counts[2]), "exact_only": int(counts[3]),
        "paired_depth_error": {
            "count": len(delta), "p99_mm": float(np.partition(delta, rank)[rank]) if len(delta) else None,
            "max_mm": float(delta.max()) if len(delta) else None,
        },
    }
    depth_map = np.full(mask.shape, np.nan)
    depth_map[paired] = delta
    return stats, mask, depth_map


@dataclass
class Run:
    directory: Path
    meta: dict
    records: dict
    frames: dict

    @property
    def dimensions(self):
        return f'{self.meta["width"]}×{self.meta["height"]}'


def invalid_json_constant(value):
    raise ValueError(f"Неконечная константа JSON {value}")


def unique_json_keys(pairs):
    value = dict(pairs)
    require(len(value) == len(pairs), "Повтор ключа метаданных")
    return value


def read_run(directory):
    meta = json.loads((directory / "frame.json").read_text(encoding="utf-8-sig"),
                      parse_constant=invalid_json_constant, object_pairs_hook=unique_json_keys)
    width, height = check_header(meta)
    records = {item["mode"]: item for item in meta["modes"]}
    require(records.keys() == MODES.keys() and len(meta["modes"]) == len(MODES), "Нужны все три режима A, B, C")
    frames = {}
    for name, record in records.items():
        check_mode(record, name, width * height, meta)
        frames[name] = read_frame(directory / record["file"], width, height, record["hits"])
    hits = {record["interval"]["reference_hits"] for record in records.values()}
    require(len(hits) == 1, "Режимы используют разные эталонные выборки")
    comparison, _, _ = compare_bc(frames["hybrid"][0], frames["exact"][0])
    claimed = meta["hybrid_vs_exact"]
    for key in ("both_miss", "hybrid_only", "exact_only"):
        require(count(claimed[key], width * height, key) == comparison[key], f"B/C — счётчик {key} расходится")
    measured, declared = comparison["paired_depth_error"], claimed["paired_depth_error"]
    check_errors(declared, measured["count"], "B/C / глубина")
    for key in ("p99_mm", "max_mm"):
        require(measured[key] == declared[key], f"B/C — погрешность {key} расходится с float32-дампами")
    return Run(directory, meta, records, frames)


def world_extent(run):
    width = run.meta["frame_width_mm"] / 2
    height = width * run.meta["height"] / run.meta["width"]
    return -width, width, -height, height


def crop_pixels(extent, shape):
    xmin, xmax, ymin, ymax = extent
    height, width = shape
    sx, sy = (xmax - xmin) / width, (ymax - ymin) / height
    x0, x1, y0, y1 = CROP
    # Ряды дампа идут от +Y к −Y. Округляем окно до границ целых пикселей.
    left, right = int(np.floor((x0 - xmin) / sx)), int(np.ceil((x1 - xmin) / sx))
    top, bottom = int(np.floor((ymax - y1) / sy)), int(np.ceil((ymax - y0) / sy))
    fitted = xmin + left * sx, xmin + right * sx, ymax - bottom * sy, ymax - top * sy
    return np.s_[top:bottom, left:right], fitted


def plot_rgb(run, path):
    extent = world_extent(run)
    crop, fitted = crop_pixels(extent, run.frames["exact"][0].shape)
    figure, axes = plt.subplots(3, 2, figsize=(13, 10.5), width_ratios=(1.9, 1), layout="constrained")
    figure.suptitle(f"Исходные GPU-кадры · {run.dimensions}", fontsize=20, fontweight="bold", color="#1c2b3e")
    for row, (name, (label, _)) in enumerate(MODES.items()):
        # RGB уже рассчитан шейдером. Меняем только порядок осей и разрядность PNG.
        rgb = np.rint(np.moveaxis(run.frames[name][1:], 0, -1) * 255).astype(np.uint8)
        full, zoom = axes[row]
        full.imshow(rgb, extent=extent, origin="upper", interpolation="nearest")
        zoom.imshow(rgb[crop], extent=fitted, origin="upper", interpolation="nearest")
        x0, x1, y0, y1 = fitted
        full.add_patch(Rectangle((x0, y0), x1 - x0, y1 - y0, fill=False, color="#f3ae5b", linewidth=1.2))
        full.set_title(label, loc="left", fontsize=12, fontweight="bold")
        zoom.set_title("Увеличение области отверстий", fontsize=11)
        for axis in (full, zoom):
            axis.set_axis_off()
    figure.savefig(path, dpi=155)
    plt.close(figure)


def plot_differences(run, path):
    stats, mask, delta = compare_bc(run.frames["hybrid"][0], run.frames["exact"][0])
    extent = world_extent(run)
    figure, axes = plt.subplots(1, 2, figsize=(12, 5.4), layout="constrained")
    figure.suptitle(f"B и C · {run.dimensions}", fontsize=18, fontweight="bold", color="#1c2b3e")
    axes[0].imshow(mask, origin="upper", extent=extent, interpolation="nearest",
                   cmap=ListedColormap(MASK_COLORS), vmin=0, vmax=3)
    axes[0].set_title("Различия масок")
    maximum = stats["paired_depth_error"]["max_mm"] or 0
    color_map = matplotlib.colormaps["viridis"].with_extremes(bad="#e8eef3")
    colors = SymLogNorm(linthresh=min(1e-4, maximum or 1), vmin=0, vmax=maximum or 1)
    drawn = axes[1].imshow(delta, origin="upper", extent=extent, interpolation="nearest",
                           cmap=color_map, norm=colors)
    axes[1].set_title("Абсолютная разность парных глубин")
    if maximum:
        figure.colorbar(drawn, ax=axes[1], label="|zB − zC|, мм", shrink=0.8)
    else:
        axes[1].text(0.5, 0.09, "Все парные глубины совпали" if stats["paired_depth_error"]["count"]
                     else "Парных попаданий нет", transform=axes[1].transAxes, ha="center",
                     bbox={"facecolor": "white", "alpha": 0.9, "edgecolor": "none"})
    for axis in axes:
        axis.set_xlabel("X, мм")
        axis.set_ylabel("Y, мм")
    figure.legend([Patch(facecolor=color) for color in MASK_COLORS], MASK_LABELS,
                  loc="outside lower center", ncols=4, frameon=False)
    figure.savefig(path, dpi=155)
    plt.close(figure)


def timing(record, field):
    # Отдельно собираем только строки measured. Строка warmup нужна для проверки формата.
    values = [item[field] for item in record["repeats"] if item["phase"] == "measured"]
    return min(values), median(values), max(values)


def plot_timing(runs, path):
    figure, axes = plt.subplots(1, 2, figsize=(11.5, 4.8), layout="constrained")
    figure.suptitle("GPU Dispatch · медиана и диапазон", fontsize=18, fontweight="bold", color="#1c2b3e")
    positions = np.arange(len(runs))
    for axis, key, label in zip(axes, ("sample_gpu_ms", "bake_gpu_ms"), ("Первичный кадр", "Отдельный BAKE")):
        for offset, (name, (series, color)) in zip((-0.09, 0.0, 0.09), MODES.items()):
            minimum, middle, maximum = np.array([timing(run.records[name], key) for run in runs]).T
            axis.errorbar(positions + offset, middle, yerr=(middle - minimum, maximum - middle),
                          color=color, label=series, marker="o", linewidth=1.5, capsize=3)
        axis.set_title(label)
        axis.set_xticks(positions, [run.dimensions for run in runs])
        axis.set_ylabel("мс")
        axis.set_ylim(bottom=0)
        axis.grid(axis="y", alpha=0.28)
    handles, labels = axes[0].get_legend_handles_labels()
    figure.legend(handles, labels, loc="outside lower center", ncols=3, frameon=False)
    figure.savefig(path, dpi=150)
    plt.close(figure)


def number(value):
    return "—" if value is None else f"{value:.6g}".replace(".", ",")


def table(headers, rows):
    heading = "".join(f'<th scope="col">{value}</th>' for value in headers)
    body = "".join("<tr>" + "".join(f"<td>{value}</td>" for value in row) + "</tr>" for row in rows)
    return f'<div class="scroll"><table><thead><tr>{heading}</tr></thead><tbody>{body}</tbody></table></div>'


def embedded_image(path, alt):
    image = b64encode(path.read_bytes()).decode("ascii")
    return f'<img src="data:image/png;base64,{image}" alt="{alt}">'


def write_report(runs, output, run_notes=()):
    largest = runs[-1]
    timing_rows, interval_rows, comparison_rows, sampling_rows, traversal_rows = [], [], [], [], []
    filter_rows = []
    for run in runs:
        meta = run.meta
        comparison = meta["hybrid_vs_exact"]
        paired = comparison["paired_depth_error"]
        sampling_rows.append((run.dimensions, meta["interval_rays"], meta["interval_full_frame"],
                              meta["interval_stratified"], meta["interval_targeted"]))
        comparison_rows.append((run.dimensions, comparison["hybrid_only"], comparison["exact_only"], paired["count"],
                                comparison["both_miss"], number(paired["p99_mm"]), number(paired["max_mm"])))
        for name, (label, _) in MODES.items():
            record = run.records[name]
            sample = timing(record, "sample_gpu_ms")
            bake = timing(record, "bake_gpu_ms")
            timing_rows.append((run.dimensions, label, *(number(value) for value in (*sample, *bake))))
            interval = record["interval"]
            depth, residual = record["interval_depth_error"], record["full_double_residual"]
            interval_rows.append((run.dimensions, label, interval["reference_hits"], interval["observed_hits"],
                                  interval["missed"], interval["false_hits"], record.get("strict_miss_epsilon_hits", "—"),
                                  number(depth["p99_mm"]), number(depth["max_mm"]),
                                  number(residual["p99_mm"]), number(residual["max_mm"])))
            if "traversal" in record:
                diagnostics = record["traversal"]
                counters = [diagnostics[key][stat] for key in TRAVERSAL_COUNTERS for stat in ("sum", "max")]
                traversal_rows.append((run.dimensions, label, *counters,
                                       number(diagnostics["diagnostic_sample_gpu_ms"]),
                                       number(diagnostics["diagnostic_bake_gpu_ms"])))
            if "cache_filter_diagnostic" in record:
                diagnostic = record["cache_filter_diagnostic"]
                cache_depth = record["cpu_cache_depth_error"]
                filter_rows.append((run.dimensions, record["cache_checks"], record["filter_ambiguous"],
                                    record["manual_ambiguous"], number(diagnostic["max_abs_bias_mm"]),
                                    number(diagnostic["manual_arithmetic_guard_mm"]), cache_depth["count"],
                                    number(cache_depth["p99_mm"]), number(cache_depth["max_mm"]),
                                    number(diagnostic["sample_gpu_ms"]), number(diagnostic["bake_gpu_ms"])))
    timing_table = table(("Кадр", "Режим", "Кадр мин., мс", "Кадр медиана, мс", "Кадр макс., мс",
                          "BAKE мин., мс", "BAKE медиана, мс", "BAKE макс., мс"), timing_rows)
    comparison_table = table(("Кадр", "Только B", "Только C", "Оба попали", "Оба промахнулись",
                              "p99 |Δz|, мм", "Макс. |Δz|, мм"), comparison_rows)
    interval_table = table(("Кадр", "Режим", "Эталон попал", "Режим попал", "Пропуски", "Ложные",
                            "Только ε", "p99 |Δz|, мм", "Макс. |Δz|, мм",
                            "p99 |F|, мм", "Макс. |F|, мм"), interval_rows)
    sampling_table = table(("Кадр", "Всего лучей", "Полный кадр", "По всему кадру", "У отверстий и выемок"),
                           sampling_rows)
    traversal_section = ""
    if traversal_rows:
        traversal_table = table(("Кадр", "Режим", "Итерации, сумма", "Итерации, макс.",
                                 "Запросы, сумма", "Запросы, макс.", "Переходы, сумма", "Переходы, макс.",
                                 "Диагн. Dispatch, мс", "Диагн. BAKE, мс"), traversal_rows)
        traversal_section = f"""<h2>Отдельная диагностика обхода</h2>
<p>B и C используют общий переход по интервалу луча. Он помогает на почти параллельных стенкам лучах
в отверстиях, где малые шаги вдоль прилегающей поверхности иначе исчерпывают лимит итераций.
Для прохода со счётчиками глубина побитово совпала с глубиной первичного кадра.
Сумма относится ко всему кадру, максимум — к одному лучу. Времена диагностики исключены из замеров кадра.</p>
{traversal_table}"""
    filter_section = ""
    if filter_rows:
        filter_table = table(("Кадр", "Корней проверено", "Неоднозначных · аппаратно", "Неоднозначных · вручную",
                              "Макс. |смещение|, мм", "Запас арифметики, мм", "Парных глубин",
                              "Сырой p99 |Δz|, мм", "Сырой макс. |Δz|, мм",
                              "Диагн. Dispatch, мс", "Диагн. BAKE, мс"), filter_rows)
        filter_section = f"""<h2>Аппаратный фильтр режима A</h2>
<p>Дополнительный проход сверяет атлас и побитовое совпадение глубины с исходным кадром.
На каждом луче он измеряет минимум и максимум разности между аппаратной выборкой и ручной
трилинейной интерполяцией по восьми Texture.Load на 29 узлах Z. Времена прохода приведены отдельно.</p>
<p>Для проверяемых корней CPU независимо декодирует тексели и ограничивает положение корня
с помощью измеренного диапазона смещения данного луча и запаса на арифметику ручной интерполяции.
Неоднозначность означает, что этот диапазон допускает и попадание, и промах.
Сырые ошибки глубины посчитаны по парным попаданиям с номинальным корнем CPU без поправки на смещение.</p>
{filter_table}
<p>Максимум смещения относится к конкретному GPU-кадру. Сравнение со строгим эталоном геометрии
приведено отдельно в разделе interval oracle S2.</p>"""
    notes_section = ""
    if run_notes:
        notes_section = ("<section><h2>Ограничения прогона и следующий шаг</h2>"
                         + "".join(f"<p>{escape(paragraph)}</p>" for paragraph in run_notes) + "</section>")
    (output / "report.html").write_text(f"""<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>P-011 · Первичный кадр механической панели S2</title>
<style>
body {{ margin: 0; background: #f2f5f8; color: #1c2b3e; font: 16px/1.55 system-ui, sans-serif; }}
main {{ max-width: 80rem; margin: auto; padding: 2rem clamp(1rem, 4vw, 4rem); }}
h1 {{ font-size: clamp(1.8rem, 4.7vw, 3rem); line-height: 1.12; margin-bottom: .45em; }}
h2 {{ margin-top: 1.6em; }} p {{ max-width: 88ch; }}
.scroll {{ overflow-x: auto; }} table {{ width: 100%; background: white; border-collapse: collapse;
font-variant-numeric: tabular-nums; }}
th, td {{ padding: .55rem .65rem; border-bottom: 1px solid #d4dde6; text-align: right; }}
th:nth-child(-n+2), td:nth-child(-n+2) {{ text-align: left; }} thead {{ background: #dfe8ef; }}
img {{ width: 100%; height: auto; display: block; margin: 1rem 0; }}
</style></head><body><main>
<h1>Первичный кадр механической панели S2</h1>
<p>Три режима на сцене из 1000 правок. Камера ортографическая, лучи идут вдоль +Z, ширина кадра 200 мм.
Показаны исходные RGB-плоскости GPU для {largest.dimensions} и одно окно вокруг отверстий.
Первичный рендер использует общее простое освещение. AO, тени и PBR в эксперимент не входят.</p>
<p><strong>A</strong> находит пересечение и нормаль по атласу.
<strong>B</strong> использует атлас для безопасных шагов там, где применима его оценка, и точное поле для попадания.
<strong>C</strong> ведёт луч по точному полю отобранных операций без выборки атласа.
Атлас с шагом h = 1 мм — грубое представление, особенно для узких отверстий.</p>
{embedded_image(output / "comparison.png", "Три исходных GPU-кадра и общий увеличенный фрагмент")}
<h2>Время GPU</h2>
<p>Время первичного кадра — сумма GPU timestamps всех Dispatch этого режима. Разогрев исключён.
Статистика рассчитана по трём замерам. BAKE приведён отдельно.
Подготовка CPU, загрузка, чтение, ожидание и паузы ограничителя за пределами этих GPU timestamps.</p>
{timing_table}
{embedded_image(output / "timing.png", "Медиана и диапазон GPU Dispatch для первичного кадра и отдельного BAKE")}
{traversal_section}
{filter_section}
<h2>Расхождения между B и C</h2>
<p>Карты относятся к {largest.dimensions}. Сравниваются два режима GPU. Строгий независимый эталон
приведён в следующем разделе. Разность глубин считается только при попадании обоих режимов.</p>
{comparison_table}
{embedded_image(output / "differences.png", "Маска различий B и C и абсолютная разность парных глубин")}
<h2>Независимый interval oracle S2</h2>
<p>Для 64×36 проверяется весь кадр. При большем разрешении к 2048 стратифицированным лучам
добавляются целевые лучи у отверстий и выемок.</p>
{sampling_table}
<p>«Пропуски» и «ложные» следуют строгой интервальной классификации. «Только ε» входит в число строгих
ложных попаданий B/C. Это попадания, которые выдержали критерий остатка поля при промахе interval oracle.
Ошибки глубины вычислены по парным попаданиям, остаток |F| — в найденных режимом точках.
Остаток поля и допуск ε сами по себе не ограничивают позиционную ошибку или ошибку глубины.</p>
<p>Для кадра {largest.dimensions} ε = {number(largest.meta["epsilon_mm"])} мм.
Граница независимой проверки остатка поля B/C — {number(largest.meta["residual_bound_mm"])} мм.</p>
{interval_table}
<p>Кадры показывают поведение режимов при h = 1 мм. Критерий G1 требует отдельной проверки
экранного LOD и точности по допускам в пикселях.</p>
{notes_section}
</main></body></html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("runs", nargs="+", type=Path, metavar="DIR", help="Папка с frame.json и тремя *.f32")
    parser.add_argument("--output", type=Path, metavar="DIR", help="Папка для HTML и PNG")
    parser.add_argument("--note-file", "--run-notes", type=Path, metavar="PATH",
                        help="Заметки о незавершённых прогонах и дальнейшей проверке, текст UTF-8")
    options = parser.parse_args()
    run_notes = ()
    if options.note_file:
        try:
            text = options.note_file.read_text(encoding="utf-8-sig").strip()
            require(bool(text), "Файл заметок пуст")
            # Пустая строка разделяет абзацы, остальные переносы считаются оформлением исходника.
            run_notes = tuple(" ".join(part.splitlines()) for part in split(r"\n[^\S\n]*\n+", text))
        except (OSError, ValueError) as error:
            parser.error(f"{options.note_file} — {error}")
    runs = []
    for directory in options.runs:
        try:
            runs.append(read_run(directory))
        except (KeyError, TypeError, ValueError, OSError, OverflowError) as error:
            parser.error(f"{directory} — {error}")
    runs.sort(key=lambda run: run.meta["width"])
    if len({run.dimensions for run in runs}) != len(runs):
        parser.error("Каждый размер кадра должен встречаться один раз")
    largest = runs[-1]
    output = options.output or (largest.directory if len(runs) == 1 else largest.directory.parent / "report")
    output.mkdir(parents=True, exist_ok=True)
    plot_rgb(largest, output / "comparison.png")
    plot_differences(largest, output / "differences.png")
    plot_timing(runs, output / "timing.png")
    write_report(runs, output, run_notes)
    print(f"FRAME_REPORT_PASS sizes={','.join(run.dimensions for run in runs)} path={output / 'report.html'}")


if __name__ == "__main__":
    main()
