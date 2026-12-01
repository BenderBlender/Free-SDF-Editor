"""Строит автономный HTML-отчёт по логам EditBVH, BrickProgram и CTest."""

import argparse
from html import escape
from math import isfinite
from pathlib import Path
import re


PHASES = {
    "far": "Перенос за пределы ветви",
    "far_other": "Перенос другой правки",
    "inner": "Перенос внутри листа",
    "move_back": "Возврат правки",
}
SCENES = {
    "remote_intersect": "Пересечение с удалённой правкой",
    "nested_smooth": "Вложенные группы и сглаживание",
    "fallback": "Резервная ветка отбора",
}


def read_log(path):
    if not path.is_file():
        return ""
    data = path.read_bytes()
    if data.startswith((b"\xff\xfe", b"\xfe\xff")):
        return data.decode("utf-16", errors="replace")
    return data.decode("utf-8-sig", errors="replace")


def records(log, marker):
    return [
        dict(re.findall(r"(\w+)=([^\s]+)", line))
        for line in re.findall(rf"(?m)^\s*{marker}[ \t]+([^\r\n]*)", log)
    ]


def number(value):
    if isinstance(value, float):
        return f"{value:.6g}".replace(".", ",")
    return f"{value:,}".replace(",", "\u202f")


def status(passed, success, failure):
    css = "pass" if passed else "fail"
    return f'<p class="{css}">{success if passed else failure}</p>'


def chart(title, rows, full_label, reduced_label, unit):
    if not rows:
        return ""
    peak = max(max(full, reduced) for _, full, reduced in rows)
    parts = [f"<h3>{title}</h3>"]
    for name, full, reduced in rows:
        parts.append(f"<h4>{escape(name)}</h4>")
        for css, label, value in (("full", full_label, full), ("reduced", reduced_label, reduced)):
            width = 100 * value / peak if peak else 0
            parts.append(
                f'<div class="bar-row"><span>{label}</span>'
                f'<div class="track" aria-hidden="true"><div class="{css}" style="width:{width:.8f}%">'
                '</div></div>'
                f'<strong>{number(value)} {unit}</strong></div>'
            )
    return "".join(parts)


def table(headers, rows):
    if not rows:
        return ""
    cells = "".join(f"<th scope='col'>{escape(header)}</th>" for header in headers)
    body = "".join(
        "<tr>" + "".join(f"<td>{escape(str(cell))}</td>" for cell in row) + "</tr>"
        for row in rows
    )
    return f'<div class="scroll"><table><thead><tr>{cells}</tr></thead><tbody>{body}</tbody></table></div>'


def bvh_section(log):
    updates = records(log, "EDIT_BVH_GPU_UPDATE")
    passes = records(log, "EDIT_BVH_GPU_PASS")
    rows = []
    details = []
    passed = False
    summary = ""
    try:
        for update in updates:
            phase = PHASES.get(update["phase"], update["phase"])
            rows.append((phase, int(update["bulk_bytes"]), int(update["sparse_bytes"])))
            details.append((phase, int(update["dirty_nodes"]), int(update["changed_queries"])))
        if len(passes) == 1:
            result = passes[0]
            phases = int(result["phases"])
            queries = int(result["query_results"])
            passed = (
                phases == len(rows) + 1 and len(rows) == len(PHASES)
                and {update["phase"] for update in updates} == PHASES.keys()
                and queries > 0 and "EDIT_BVH_GPU_FAIL" not in log
            )
            if passed:
                summary = f"<p>Фазы вместе с исходной проверкой — {phases}. Результаты запросов — {queries}.</p>"
    except (KeyError, ValueError):
        passed = False
    return (
        "<h2>Передача EditBVH на GPU</h2>"
        + status(passed, "Проверка запросов GPU пройдена.", "Проверка запросов GPU не подтверждена.")
        + summary
        + chart("Данные на одно обновление", rows, "Полная копия", "Обновлённые записи", "байт")
        + table(("Перенос", "Изменённые узлы", "Запросы с изменившимся результатом"), details)
        + "<p>Частичная передача включает изменённые узлы и рамку правки. "
          "Таблица показывает объём передачи, время отдельных копий стенд не измеряет.</p>"
    )


SLICE_NEGATIVE = (43, 92, 149)
SLICE_ZERO = (248, 247, 240)
SLICE_POSITIVE = (194, 88, 48)


def slice_grid(label, values, limit):
    cells = []
    for index, value in enumerate(values):
        x, y = index % 8, index // 8
        weight = abs(value) / limit if limit else 0
        endpoint = SLICE_NEGATIVE if value < 0 else SLICE_POSITIVE
        color = tuple(round(zero + weight * (edge - zero)) for zero, edge in zip(SLICE_ZERO, endpoint))
        cells.append(
            f'<rect x="{23 + x * 20}" y="{12 + (7 - y) * 20}" width="20" height="20" '
            f'fill="rgb{color}" stroke="#fff" stroke-width=".6">'
            f"<title>x={x}, y={y} · {number(value)} мм</title></rect>"
        )
    return (
        f'<figure><figcaption>{label}</figcaption>'
        f'<svg viewBox="0 0 205 204" role="img" aria-label="{label}, сетка 8 на 8">'
        + "".join(cells)
        + '<path d="M23 172H183 M23 172V12" fill="none" stroke="#576973"/>'
          '<text x="23" y="189">0</text><text x="172" y="189">7</text>'
          '<text x="190" y="189">x</text><text x="5" y="24">7</text>'
          '<text x="5" y="173">0</text><text x="5" y="10">y</text>'
          '</svg></figure>'
    )


def bake_slices(log):
    sections = []
    for row in records(log, "BRICK_BAKE_GPU_SLICE"):
        try:
            name = row["scene"]
            z = int(row["z"])
            full = [float(value) for value in row["full"].split(",")]
            selected = [float(value) for value in row["selected"].split(",")]
        except (KeyError, ValueError):
            continue
        values = full + selected
        if len(full) != 64 or len(selected) != 64 or not all(map(isfinite, values)):
            continue
        limit = max(map(abs, values))
        scale = '<div class="slice-scale"><span>0 мм</span></div>'
        if limit:
            scale = (
                '<div class="slice-scale"><div class="slice-gradient"></div>'
                f'<div class="slice-labels"><span>−{number(limit)} мм</span>'
                f'<span>0</span><span>+{number(limit)} мм</span></div></div>'
            )
        sections.append(
            f'<h4>{escape(SCENES.get(name, name))} · z = {z}</h4><div class="slice-pair">'
            + slice_grid("Полная программа", full, limit)
            + slice_grid("Сокращённая программа", selected, limit)
            + "</div>" + scale
        )
    if not sections:
        return ""
    return (
        "<h3>Сечения SDF из буфера GPU</h3>"
        "<p>В каждом сечении показаны расстояния в 8×8 центрах вокселей. "
        "Индекс x растёт вправо, y — вверх. Отрицательные расстояния показаны синим, "
        "положительные — оранжевым. У двух сеток одной сцены общая шкала с нулём посередине.</p>"
        + "".join(sections)
    )


def bake_section(log):
    cases = records(log, "BRICK_BAKE_GPU_CASE")
    passes = records(log, "BRICK_BAKE_GPU_PASS")
    rows = []
    details = []
    passed = False
    counter_keys = ("samples", "full_primitives", "selected_primitives", "culled_primitives", "bit_mismatches")
    try:
        for case in cases:
            name = SCENES.get(case["case"], case["case"])
            rows.append((name, int(case["full_primitives"]), int(case["selected_primitives"])))
            details.append((
                name, case["samples"], case["full_instructions"], case["selected_instructions"],
                case["bit_mismatches"], number(float(case["max_cpu_gpu_error_mm"])),
            ))
        if len(passes) == 1:
            result = passes[0]
            passed = (
                int(result["cases"]) == len(cases) == len(SCENES)
                and {case["case"] for case in cases} == SCENES.keys()
                and all(int(case["samples"]) == 512 for case in cases)
                and all(int(result[key]) == sum(int(case[key]) for case in cases) for key in counter_keys)
                and all(int(case[key]) == 0 for case in cases
                        for key in ("bit_mismatches", "nonfinite_samples", "cpu_gpu_errors"))
                and "BRICK_BAKE_GPU_FAIL" not in log
            )
    except (KeyError, ValueError):
        passed = False
    conclusion = "GPU выдал побитово одинаковые результаты для полной и сокращённой программ."
    if passed:
        conclusion += f' Сверено {number(int(passes[0]["samples"]))} значений SDF.'
    return (
        "<h2>Запекание воксельных блоков</h2>"
        + status(passed, conclusion, "Совпадение результатов запекания не подтверждено.")
        + bake_slices(log)
        + chart("Примитивы в программе одного блока", rows, "Полная программа", "Сокращённая программа", "")
        + table(("Сцена", "Отсчёты", "Инструкции, полная", "Инструкции, сокращённая",
                 "Побитовые расхождения GPU", "Макс. ошибка CPU/GPU, мм"), details)
        + "<p>Каждая программа запекает 512 отсчётов на блок. "
          "Число примитивов показывает разницу в объёме вычислений. "
          "Обе программы вычислялись вместе в каждом GPU-пакете. "
          "Время каждой программы, время кадра и FPS стенд не измерял.</p>"
    )


def tests_section(path):
    log = read_log(path)
    heading = f"<h2>CTest · {escape(path.stem)}</h2>"
    summaries = re.findall(r"(\d+)% tests passed,\s*(\d+) tests failed out of (\d+)", log)
    times = re.findall(r"Total Test time \(real\)\s*=\s*([\d.]+) sec", log)
    if not summaries:
        return heading + status(False, "", "Итог прогона CTest отсутствует.")
    percent, failed, total = map(int, summaries[-1])
    passed = percent == 100 and failed == 0 and total > 0
    details = f"<p>Пройдено {total - failed} из {total}."
    if times:
        details += f" Общее время прогона — {number(float(times[-1]))} с."
    return heading + status(passed, "Прогон завершён.", "Есть непройденные тесты.") + details + "</p>"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("bvh", "bake", "output"):
        parser.add_argument(f"--{name}", type=Path, required=True)
    parser.add_argument("--tests", nargs="+", type=Path, required=True)
    args = parser.parse_args()
    bvh = read_log(args.bvh)
    bake = read_log(args.bake)
    tests = "".join(f"<section>{tests_section(path)}</section>" for path in args.tests)
    css = """
    :root { color-scheme: light; color: #162a37; background: #eef3f5;
            font: 16px/1.55 "Segoe UI", system-ui, sans-serif; }
    body { max-width: 960px; margin: 2rem auto; padding: 0 1rem; }
    section { background: white; margin: 1rem 0; padding: .8rem 1.4rem 1.3rem;
              border: 1px solid #d9e2e7; border-radius: .6rem; }
    h1, h2, h3, h4 { line-height: 1.25; }
    h4 { margin: 1rem 0 .25rem; }
    .bar-row { display: grid; grid-template-columns: minmax(8rem, 12rem) 1fr 7rem;
               align-items: center; gap: .5rem; margin: .3rem 0; }
    .bar-row strong, td:not(:first-child) { text-align: right; }
    .track { background: #e9eef1; height: .8rem; border-radius: .15rem; }
    .track div { height: 100%; border-radius: inherit; }
    .full { background: #866143; } .reduced { background: #087c79; }
    .pass { color: #075b50; font-weight: 650; } .fail { color: #9b320c; font-weight: 650; }
    .slice-pair { display: grid; grid-template-columns: repeat(2, minmax(0, 1fr)); gap: .75rem;
                  max-width: 32rem; margin: .25rem 0; }
    .slice-pair figure { margin: 0; }
    .slice-pair figcaption { font-size: .9rem; font-weight: 600; }
    .slice-pair svg { display: block; width: 100%; font-size: 11px; fill: #364c59; }
    .slice-scale { margin: 0 0 1.25rem; max-width: 28rem; font-size: .85rem; }
    .slice-gradient { height: .7rem; border-radius: .12rem;
                      background: linear-gradient(to right, #2b5c95, #f8f7f0, #c25830); }
    .slice-labels { display: grid; grid-template-columns: 1fr auto 1fr; }
    .slice-labels span:last-child { text-align: right; }
    .scroll { overflow: auto; }
    table { width: 100%; border-collapse: collapse; margin-top: 1.2rem; font-variant-numeric: tabular-nums; }
    th, td { border-bottom: 1px solid #d9e2e7; padding: .45rem; }
    th { text-align: left; background: #eef3f5; }
    footer { color: #445766; overflow-wrap: anywhere; }
    @media (max-width: 500px) {
      .bar-row { font-size: .84rem; grid-template-columns: 7rem 1fr 4rem; }
      section { padding-inline: .8rem; }
    }
    """
    sources = " · ".join(escape(path.name) for path in (args.bvh, args.bake, *args.tests))
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(
        '<!doctype html><html lang="ru"><meta charset="utf-8">'
        '<meta name="viewport" content="width=device-width, initial-scale=1">'
        '<title>Обновление EditBVH и запекание блоков</title>'
        f"<style>{css}</style><body><main>"
        "<h1>Обновление EditBVH и запекание блоков</h1>"
        f"<section>{bvh_section(bvh)}</section>"
        f"<section>{bake_section(bake)}</section>"
        f"{tests}"
        f"</main><footer>Логи прогона — {sources}</footer></body></html>",
        encoding="utf-8",
    )


if __name__ == "__main__":
    main()
