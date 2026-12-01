"""Строит автономный HTML-отчёт проверки атласа SDF по логу стенда S4."""

import argparse
from math import isfinite
from pathlib import Path

from visual_brick_program import (
    SLICE_NEGATIVE, SLICE_POSITIVE, SLICE_ZERO, number, read_log, records, status, table,
)


def slice_values(log):
    planes = {}
    for row in records(log, "S4_ATLAS_SLICE"):
        try:
            brick = row["brick"]
            z = int(row["z"])
            gpu = [float(value) for value in row["gpu"].split(",")]
            ref = [float(value) for value in row["ref"].split(",")]
        except (KeyError, ValueError):
            continue
        if brick in {"left", "right"} and 0 <= z < 8 and len(gpu) == len(ref) == 64:
            if all(map(isfinite, gpu + ref)):
                planes.setdefault(z, {})[brick] = (gpu, ref)
    return planes


def grid(label, unit_left, unit_right, limit, shared_column):
    cells = []
    pitch = 19
    origin = 24
    columns = 15 if shared_column else 16
    for y in range(8):
        samples = unit_left[8 * y:8 * y + 8] + unit_right[8 * y + int(shared_column):8 * y + 8]
        for x, value in enumerate(samples):
            weight = abs(value) / limit if limit else 0
            endpoint = SLICE_NEGATIVE if value < 0 else SLICE_POSITIVE
            color = tuple(round(zero + weight * (edge - zero)) for zero, edge in zip(SLICE_ZERO, endpoint))
            offset = 4 if not shared_column and x >= 8 else 0
            lattice_x = x - int(bool(offset))
            cells.append(
                f'<rect x="{origin + x * pitch + offset}" y="{20 + (7 - y) * pitch}" '
                f'width="{pitch}" height="{pitch}" fill="rgb{color}" stroke="#fff" stroke-width=".5">'
                f"<title>x={lattice_x}, y={y} · {number(value)} мм</title></rect>"
            )
    seam = origin + 7 * pitch + pitch / 2 if shared_column else origin + 8 * pitch + 2
    end = origin + columns * pitch + (0 if shared_column else 4)
    return (
        f'<figure><figcaption>{label}</figcaption>'
        f'<svg viewBox="0 0 {end + 25} 196" role="img" aria-label="{label}">'
        + "".join(cells)
        + f'<path d="M{seam} 15V176" fill="none" stroke="#182b3b" '
          'stroke-dasharray="2.5 2.5" stroke-width="1.1" pointer-events="none"/>'
        + f'<text x="{seam}" y="12" text-anchor="middle">Шов</text>'
          '<text x="3" y="15">y</text><text x="3" y="30">7</text><text x="3" y="170">0</text>'
        + f'<text x="{origin}" y="190">0</text><text x="{end - 15}" y="190">14</text>'
          f'<text x="{end + 5}" y="190">x</text></svg></figure>'
    )


def slices_section(log):
    sections = []
    for z, planes in sorted(slice_values(log).items()):
        if planes.keys() != {"left", "right"}:
            continue
        left, right = planes["left"], planes["right"]
        shared_column = all(a[7::8] == b[::8] for a, b in zip(left, right))
        limit = max(abs(value) for field in (*left, *right) for value in field)
        scale = "<p>Все значения на сечении равны 0 мм.</p>"
        if limit:
            scale = (
                '<div class="scale"><div class="gradient"></div><div class="ticks">'
                f'<span>−{number(limit)} мм</span><span>0</span><span>+{number(limit)} мм</span></div></div>'
            )
        seam = (
            "Значения на общей плоскости в обеих картах совпали. "
            "Общий столбец показан один раз, всего 15×8 отсчётов на карту."
            if shared_column else
            "Показаны оба столбца шва, чтобы сохранить все исходные значения. "
            "На каждой карте 16×8 отсчётов."
        )
        sections.append(
            f"<h3>Сечение z = {z}</h3><div class='pair'>"
            + grid("GPU · текстурный атлас", left[0], right[0], limit, shared_column)
            + grid("CPU · опорные значения", left[1], right[1], limit, shared_column)
            + f"</div>{scale}<p>{seam}</p>"
        )
    if not sections:
        return ""
    return (
        "<section><h2>Сечения двух соседних блоков</h2>"
        "<p>В каждой ячейке показано знаковое расстояние SDF в узле сетки. "
        "Индекс x растёт вправо, y — вверх. Синий цвет соответствует отрицательному расстоянию, "
        "оранжевый — положительному. Шкала общая для обеих карт.</p>"
        + "".join(sections) + "</section>"
    )


def atlas_summary(log):
    results = records(log, "S4_ATLAS_PASS")
    heading = "<section><h2>Проверка атласа</h2>"
    failure = heading + status(False, "", "Итог проверки атласа не подтверждён.") + "</section>"
    if len(results) != 1:
        return failure
    result = results[0]
    try:
        extent = tuple(map(int, result["extent"].split(",")))
        bricks = int(result["bricks"])
        texels = int(result["baked_texels"])
        untouched = int(result["sentinel_texels"])
        probes = int(result["probes"])
        raw_pairs = int(result["raw_face_pairs"])
        sampled_pairs = int(result["sampled_face_pairs"])
        marker_pairs = int(result["marker_gap_pairs"])
        spacing = float(result["spacing_mm"])
        band = float(result["band_mm"])
        lsb = float(result["lsb_mm"])
        tolerance = float(result["tolerance_mm"])
        seam_tolerance = float(result["seam_tolerance_mm"])
        texel_error = float(result["max_texel_error_mm"])
        sample_error = float(result["max_sample_error_mm"])
        seam_error = float(result["max_seam_error_mm"])
        width, height, depth = extent
    except (KeyError, ValueError):
        return failure
    lengths = (spacing, band, lsb, tolerance, seam_tolerance, texel_error, sample_error, seam_error)
    if not all(isfinite(value) and value >= 0 for value in lengths):
        return failure
    passed = (
        result.get("format") == "R16_SNORM" and bricks == 3 and texels == bricks * 8**3
        and texels + untouched == width * height * depth and untouched > 0 and min(extent) > 0
        and raw_pairs == 8**2 and sampled_pairs > 0 and marker_pairs > 0 and probes >= 2 * sampled_pairs
        and min(spacing, band, lsb, tolerance, seam_tolerance) > 0
        and texel_error <= tolerance and sample_error <= tolerance and seam_error <= seam_tolerance
    )
    dimensions = "×".join(map(str, extent))
    rows = (
        ("Квантизация узлов SDF", texel_error, tolerance),
        ("Аппаратная трилинейная выборка", sample_error, tolerance),
        ("Разность аппаратных выборок на шве", seam_error, seam_tolerance),
    )
    return (
        heading
        + status(passed, "Стенд проверки атласа пройден.", "Итог проверки атласа не подтверждён.")
        + f"<p>Текстура R16_SNORM {dimensions}. Запечено {number(texels)} текселов в {bricks} блоках. "
          f"Проверены {number(untouched)} незанятых текселов. Шаг сетки — {number(spacing)} мм. "
          f"Узкополосное поле ограничено диапазоном ±{number(band)} мм. Шаг квантизации — {number(lsb)} мм.</p>"
        + f"<p>Выполнено {number(probes)} аппаратных проб. На общей грани проверены "
          f"{number(raw_pairs)} пар целочисленных кодов и {number(sampled_pairs)} пар аппаратных выборок. "
          f"Проверено {number(marker_pairs)} пар проб с контрольным слотом.</p>"
        + table(("Проверка", "Максимальная ошибка, мм", "Допуск, мм"),
                [(label, number(error), number(limit)) for label, error, limit in rows])
        + "<p>Квантизация сверяется с узкополосным полем CPU. Аппаратная фильтрация сверяется "
          "с трилинейной интерполяцией на CPU по декодированным текселам из GPU. "
          "Эти измерения характеризуют точность хранения и выборки поля в тестовом атласе.</p>"
        + "</section>"
    )


def sphere_histogram(counts, width, first, overflow):
    active = [index for index, count in enumerate(counts[:-1]) if count]
    svg = ""
    if active:
        low, high = active[0], active[-1]
        step = 500 / (high - low + 1)
        peak = max(counts[:-1])
        bars = []
        for index in range(low, high + 1):
            height = 125 * counts[index] / peak
            x, y = 32 + step * (index - low), 151 - height
            lo, hi = first + width * index, first + width * (index + 1)
            bars.append(
                f'<rect x="{x:.2f}" y="{y:.2f}" width="{step * .88:.2f}" height="{height:.2f}" fill="#087c79">'
                f'<title>[{number(lo)}; {number(hi)}) h · {number(counts[index])}</title></rect>'
            )
        left = number(first + width * low)
        right = number(first + width * (high + 1))
        svg = (
            '<svg class="histogram" viewBox="0 0 565 183" role="img" '
            'aria-label="Распределение позиционной ошибки сферы">'
            '<path d="M32 22V151H532" fill="none" stroke="#576973"/>'
            + "".join(bars)
            + f'<text x="32" y="14">Пик: {number(peak)} направлений</text>'
              f'<text x="32" y="170">{left}</text>'
              f'<text x="532" y="170" text-anchor="end">{right} h</text></svg>'
        )
    return (
        "<h3>Распределение позиционной ошибки</h3>" + svg
        + f"<p>Ширина интервала — {number(width)} h. Ошибка ≥ {number(overflow)} h — "
          f"{number(counts[-1])} направлений. Промахи учтены отдельно.</p>"
    )


def sphere_section(log):
    if not log:
        return ""
    heading = "<section><h2>Положение поверхности сферы</h2>"
    failure = heading + status(False, "", "Результат проверки сферы не подтверждён.") + "</section>"
    results = records(log, "S4_SPHERE_PASS")
    histogram = records(log, "S4_SPHERE_HISTOGRAM")
    if len(results) != 1 or len(histogram) != 1:
        return failure
    result, hist = results[0], histogram[0]
    try:
        points, roots, misses, over_half, over_one, bricks, probes = (
            int(result[key]) for key in ("points", "roots", "misses", "over_0_5_h", "over_1_h", "bricks", "probes")
        )
        p99, worst, fraction, radius, spacing, band = (
            float(result[key]) for key in
            ("p99_h", "max_h", "fraction_over_0_5_h", "radius_mm", "spacing_mm", "band_mm")
        )
        center = tuple(map(float, result["center_mm"].split(",")))
        width, first, overflow = (float(hist[key]) for key in ("bin_width_h", "first_lower_h", "overflow_lower_h"))
        missing = int(hist["missing"])
        counts = list(map(int, hist["counts"].split(",")))
    except (KeyError, ValueError):
        return failure
    values = (p99, worst, fraction, radius, spacing, band, width, first, overflow, *center)
    passed = (
        all(map(isfinite, values)) and len(center) == 3 and points > 0 and roots > 0
        and roots + misses == points and 0 <= over_one <= over_half <= roots
        and 0 <= p99 <= worst and 0 <= fraction <= 1 and min(radius, spacing, band, width, bricks, probes) > 0
        and misses == missing and missing >= 0 and len(counts) == 41 and min(counts) >= 0
        and sum(counts) == roots and abs(first + width * (len(counts) - 1) - overflow) < 1e-6
    )
    if not passed:
        return failure
    coordinate = ", ".join(number(value) for value in center)
    return (
        heading
        + f"<p>Ошибка положения нулевой поверхности вдоль {number(points)} направлений, "
          f"равномерно распределённых по сфере методом Фибоначчи. Радиус — {number(radius)} мм, "
          f"центр — ({coordinate}) мм. Шаг h = {number(spacing)} мм, полоса ±{number(band)} мм. "
          f"В прогоне использовано {number(bricks)} блоков и {number(probes)} аппаратных проб.</p>"
        + table(("Показатель", "Результат"), (
            ("Найдено пересечений", number(roots)),
            ("Промахи", number(misses)),
            ("Ошибка p99", f"{number(p99)} h"),
            ("Максимальная ошибка", f"{number(worst)} h"),
            ("Выше 0,5 h", f"{number(over_half)} ({number(fraction * 100)} %)"),
            ("Выше 1 h", number(over_one)),
        ))
        + sphere_histogram(counts, width, first, overflow)
        + "<p>Распределение относится к этой сфере и этому положению сетки.</p></section>"
    )


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--atlas", type=Path, required=True)
    parser.add_argument("--sphere", type=Path)
    parser.add_argument("--output", type=Path, required=True)
    args = parser.parse_args()
    log = read_log(args.atlas)
    sphere_log = read_log(args.sphere) if args.sphere else ""
    css = """
    :root { color-scheme: light; color: #162a37; background: #eef3f5;
            font: 16px/1.5 "Segoe UI", system-ui, sans-serif; }
    body { max-width: 960px; margin: 2rem auto; padding: 0 1rem; }
    section { background: white; margin: 1rem 0; padding: .8rem 1.4rem 1.3rem;
              border: 1px solid #d9e2e7; border-radius: .6rem; }
    h1, h2, h3 { line-height: 1.25; }
    .pair { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: 1rem; }
    figure { margin: 0; }
    figcaption { font-weight: 600; margin-bottom: .2rem; }
    svg { display: block; width: 100%; font-size: 10px; fill: #364c59; }
    .histogram { max-width: 38rem; }
    .scale { max-width: 28rem; font-size: .85rem; margin: 1rem auto; }
    .gradient { height: .7rem; border-radius: .12rem;
                background: linear-gradient(to right, #2b5c95, #f8f7f0, #c25830); }
    .ticks { display: grid; grid-template-columns: 1fr auto 1fr; }
    .ticks span:last-child { text-align: right; }
    .pass { color: #075b50; font-weight: 650; } .fail { color: #9b320c; font-weight: 650; }
    .scroll { overflow: auto; }
    table { width: 100%; border-collapse: collapse; margin-top: 1rem; font-variant-numeric: tabular-nums; }
    th, td { border-bottom: 1px solid #d9e2e7; padding: .45rem; }
    th { text-align: left; background: #eef3f5; }
    @media (max-width: 600px) {
      .pair { grid-template-columns: 1fr; }
      section { padding-inline: .8rem; }
    }
    """
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        '<!doctype html><html lang="ru"><meta charset="utf-8">'
        '<meta name="viewport" content="width=device-width, initial-scale=1">'
        '<title>S4 · Атлас блоков SDF</title>'
        f"<style>{css}</style><body><main>"
        "<h1>S4 · Атлас блоков SDF</h1>"
        "<p>На каждой оси блока 8 отсчётов и 7 интервалов. "
        "Соседние блоки имеют общую плоскость отсчётов.</p>"
        + slices_section(log) + atlas_summary(log) + sphere_section(sphere_log) + "</main></body></html>",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
