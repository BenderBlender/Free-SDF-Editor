"""Собирает автономный отчёт о пересечениях лучей с GPU-атласом SDF."""

import argparse
import csv
from base64 import b64encode
from dataclasses import dataclass
from html import escape
from math import ceil, isclose, isfinite
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import ListedColormap
from matplotlib.patches import Patch
import numpy as np


SCENES = {
    "sphere": "Смещённая сфера",
    "box": "Бокс с острыми рёбрами",
    "rounded_box": "Бокс со скруглением",
    "slit_0_5mm": "Прорезь 0,5 мм",
    "slit_2mm": "Прорезь 2 мм",
    "chamfer_box": "Бокс с плоской фаской",
}
SIDE = 128
PIXELS = {(-6 + (i + 0.5) * 12 / SIDE): i for i in range(SIDE)}
SPACING_LEVELS = {1.0: 0, 0.5: 1, 0.25: 2}
FIELDS = ["scene", "x", "y", "reference_z", "atlas_z", "classification", "error_h", "spacing_mm"]
CLASSIFICATION = {
    (False, False): "both_miss",
    (True, True): "paired_hit",
    (True, False): "miss",
    (False, True): "false_hit",
}
COLORS = ["#e8edf3", "#48647a", "#e77826", "#c2277b"]
EMPTY, MATCHED, LOST, FALSE = range(len(COLORS))
INDEX = dict(zip(CLASSIFICATION.values(), (EMPTY, MATCHED, LOST, FALSE)))


@dataclass(frozen=True)
class Summary:
    rays: int
    ref_hits: int
    cache_hits: int
    paired_hits: int
    misses: int
    false_hits: int
    p99_h: float
    max_h: float

    @property
    def depth_pass(self):
        return self.misses == self.false_hits == 0 and self.p99_h <= 0.5 and self.max_h <= 1


def read_depth(raw):
    if raw == "":
        return None
    value = float(raw)
    if not isfinite(value) or not -7 <= value <= 7:
        raise ValueError(f"Глубина за пределами сцены ({raw})")
    return value


def read_rays(path):
    # Маркер -1 позволяет проверить и уникальность координат, и заполнение всей сетки.
    masks = {name: np.full((SIDE, SIDE), -1, dtype=np.int8) for name in SCENES}
    references = {name: np.full((SIDE, SIDE), np.nan) for name in SCENES}
    errors = {name: [] for name in SCENES}
    spacing = None
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.DictReader(stream)
        if rows.fieldnames != FIELDS:
            raise ValueError("Неожиданные поля CSV")
        for row in rows:
            try:
                if None in row or None in row.values():
                    raise ValueError("Неверное число полей")
                spacing_mm = float(row["spacing_mm"])
                if spacing_mm not in SPACING_LEVELS or (spacing is not None and spacing != spacing_mm):
                    raise ValueError("Шаг атласа должен быть общим для всех лучей и равняться 1, 0,5 или 0,25 мм")
                spacing = spacing_mm
                scene = row["scene"]
                mask = masks[scene]
                column = PIXELS[float(row["x"])]
                line = PIXELS[float(row["y"])]
                if mask[line, column] >= 0:
                    raise ValueError("Повтор координаты луча")
                reference = read_depth(row["reference_z"])
                atlas = read_depth(row["atlas_z"])
                if reference is not None:
                    references[scene][line, column] = reference
                kind = CLASSIFICATION[reference is not None, atlas is not None]
                if kind != row["classification"]:
                    raise ValueError("Классификация расходится с наличием глубины")
                if kind == "paired_hit":
                    delta = abs(atlas - reference) / spacing
                    if not isclose(float(row["error_h"]), delta, rel_tol=1e-12, abs_tol=1e-12):
                        raise ValueError("Ошибка расходится с разностью глубин")
                    errors[scene].append(delta)
                elif row["error_h"] != "":
                    raise ValueError("Вне парного попадания поле error_h должно быть пустым")
                mask[line, column] = INDEX[kind]
            except (KeyError, ValueError) as error:
                raise ValueError(f"{path.name}, строка {rows.line_num} — {error}") from error

    # Ранние аппаратные прогоны содержат исходные пять сцен.
    if np.all(masks["chamfer_box"] < 0):
        del masks["chamfer_box"]
        del references["chamfer_box"]
    summaries = {}
    for scene, mask in masks.items():
        if np.any(mask < 0):
            raise ValueError(f"{scene} — неполная сетка лучей")
        empty, paired, lost, false = map(int, np.bincount(mask.ravel(), minlength=len(COLORS)))
        ordered = sorted(errors[scene])
        if empty + paired + lost + false != SIDE**2 or paired != len(ordered) or paired == 0:
            raise ValueError(f"{scene} — неверное число классифицированных или парных лучей")
        summaries[scene] = Summary(SIDE**2, paired + lost, paired + false, paired, lost, false,
                                   ordered[ceil(0.99 * paired) - 1], ordered[-1])
    return masks, references, summaries, spacing


def validate_release(log, summaries, spacing):
    log_results = {}
    final = []
    devices = set()
    for line in log.splitlines():
        if line.startswith("GPU: "):
            devices.add(line.removeprefix("GPU: ").strip())
        if line.startswith("ATLAS_AXIS scene="):
            _, scene, quality, *fields = line.split()
            name = scene.removeprefix("scene=")
            if name in log_results:
                raise ValueError(f"{name} — повтор строки сцены в Release.txt")
            log_results[name] = quality, dict(field.split("=", 1) for field in fields)
        if line.startswith("ATLAS_AXIS DATA_PASS "):
            final.append(line)
    if log_results.keys() != summaries.keys() or len(devices) != 1:
        raise ValueError("Release.txt должен содержать те же сцены, что и CSV, с одного устройства")
    level = SPACING_LEVELS[spacing]
    bricks = (2 << level)**3
    for name, summary in summaries.items():
        quality, logged = log_results[name]
        if (float(logged["spacing_mm"]) != spacing or int(logged["refine"]) != level or
                int(logged["bricks"]) != bricks):
            raise ValueError(f"{name} — шаг или размеры сетки расходятся с Release.txt")
        expected_quality = "DEPTH_DIAGNOSTIC_PASS" if summary.depth_pass else "DEPTH_DIAGNOSTIC_FAIL"
        if quality != expected_quality:
            raise ValueError(f"{name} — результат диагностики в CSV расходится с Release.txt")
        for key, value in vars(summary).items():
            if isinstance(value, int):
                matches = int(logged[key]) == value
            else:
                # Стенд печатает вещественные результаты с девятью значащими цифрами.
                matches = isclose(float(logged[key]), value, rel_tol=5.1e-9, abs_tol=1e-12)
            if not matches:
                raise ValueError(f"{name} — {key} расходится с Release.txt")
    quality = "PASS" if all(summary.depth_pass for summary in summaries.values()) else "FAIL"
    if final != [f"ATLAS_AXIS DATA_PASS DEPTH_DIAGNOSTIC_{quality}"]:
        raise ValueError("В Release.txt отсутствует согласованный итог прогона")
    return devices.pop(), quality


def draw_ray_mask(axis, values, colormap, bottom, left):
    axis.imshow(values, origin="lower", extent=(-6, 6, -6, 6), interpolation="nearest",
                cmap=colormap, vmin=0, vmax=len(COLORS) - 1)
    axis.set_xticks((-6, 0, 6), labels=None if bottom else ("", "", ""))
    axis.set_yticks((-6, 0, 6), labels=None if left else ("", "", ""))
    axis.tick_params(colors="#55647a", length=3, labelsize=9)
    for spine in axis.spines.values():
        spine.set_color("#aebccc")
    if bottom:
        axis.set_xlabel("X, мм", color="#384a60")


def add_ray_legend(figure, hit_label):
    labels = ("Промах в обоих полях", hit_label, "Пропуск атласа", "Ложное попадание")
    figure.legend([Patch(facecolor=color) for color in COLORS], labels, loc="outside lower center",
                  ncols=4, frameon=False, fontsize=10)


def plot_comparison(masks, path, spacing):
    rows = len(masks)
    figure, axes = plt.subplots(rows, 3, figsize=(11, 3 * rows), layout="constrained", facecolor="white")
    figure.suptitle(f"Первое пересечение вдоль +Z · h = {millimeters(spacing)} мм",
                    fontsize=21, color="#1c2b3e", fontweight="bold")
    colormap = ListedColormap(COLORS)
    titles = ("Эталон", "Атлас R16_SNORM", "Расхождения")
    for row, (scene, mask) in enumerate(masks.items()):
        # На бинарных картах обе категории попаданий имеют один цвет.
        reference = np.where((mask == MATCHED) | (mask == LOST), MATCHED, EMPTY)
        atlas = np.where((mask == MATCHED) | (mask == FALSE), MATCHED, EMPTY)
        for column, image in enumerate((reference, atlas, mask)):
            axis = axes[row, column]
            draw_ray_mask(axis, image, colormap, bottom=row == rows - 1, left=column == 0)
            if row == 0:
                axis.set_title(titles[column], fontsize=13, fontweight="bold", pad=9)
            if column == 0:
                axis.set_ylabel(f"{SCENES[scene]}\nY, мм", fontsize=11, labelpad=8, color="#1c2b3e")
    add_ray_legend(figure, "Попадание / совпадение")
    figure.savefig(path, dpi=155)
    plt.close(figure)


def integer(n):
    return f"{n:,}".replace(",", " ")


def millimeters(value):
    return f"{value:g}".replace(".", ",")


def write_report(path, image_path, summaries, spacing, device, quality, log):
    image = b64encode(image_path.read_bytes()).decode("ascii")
    rows = []
    for name, summary in summaries.items():
        counts = (summary.rays, summary.ref_hits, summary.cache_hits, summary.misses, summary.false_hits)
        cells = [*map(integer, counts), f"{summary.p99_h:.4f}", f"{summary.max_h:.4f}"]
        rows.append(f'<tr><th scope="row">{SCENES[name]}</th>'
                    + "".join(f"<td>{value}</td>" for value in cells) + "</tr>")
    narrow = summaries["slit_0_5mm"]
    wide = summaries["slit_2mm"]
    path.write_text(f"""<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Пересечение лучей с SDF-атласом</title>
<style>
:root {{ color-scheme: light; font: 16px/1.55 system-ui, sans-serif; color: #1c2b3e; background: #f2f5f8; }}
body {{ margin: 0; }} main {{ max-width: 74rem; margin: auto; padding: 2rem clamp(1rem, 4vw, 3.5rem); }}
h1 {{ font-size: clamp(1.7rem, 4vw, 2.7rem); line-height: 1.1; margin: .45em 0; }}
h2 {{ font-size: 1.3rem; margin-top: 1.8rem; }} p {{ max-width: 79ch; }}
.results {{ background: white; border: 1px solid #d4dde6; padding: .7rem 1rem; }}
.results code {{ white-space: nowrap; }} .table-scroll {{ overflow-x: auto; }}
table {{ width: 100%; background: white; border-collapse: collapse; font-variant-numeric: tabular-nums; }}
td, th {{ border-bottom: 1px solid #d4dde6; padding: .65rem .7rem; text-align: right; }}
th:first-child {{ text-align: left; }} thead {{ background: #dfe8ef; }}
figure {{ margin: 1rem 0; }} img {{ width: 100%; height: auto; display: block; }} figcaption {{ color: #43566c; }}
pre {{ background: white; border: 1px solid #d4dde6; overflow: auto; padding: 1rem; }}
</style></head>
<body><main>
<header><h1>Первое пересечение лучей с SDF-атласом</h1>
<p>Аппаратный прогон Release на {escape(device)}. Для {integer(sum(s.rays for s in summaries.values()))}
лучей сравнили глубину первого пересечения. Сцен в прогоне — {len(summaries)}.</p>
<p class="results"><code>DATA_PASS</code> — проверка данных атласа завершена.
<code>DEPTH_DIAGNOSTIC_{quality}</code> — итог диагностики глубины и попаданий.</p></header>
<section><h2>Результаты по сценам</h2>
<div class="table-scroll"><table><thead><tr>
<th scope="col">Сцена</th><th scope="col">Лучи</th><th scope="col">Эталон · попадания</th>
<th scope="col">Атлас · попадания</th><th scope="col">Пропуски</th><th scope="col">Ложные попадания</th>
<th scope="col">p99 ошибки глубины, h</th><th scope="col">Макс. ошибка глубины, h</th>
</tr></thead><tbody>{"".join(rows)}</tbody></table></div>
<p>На сцене с прорезью шириной 0,5 мм ложных попаданий {integer(narrow.false_hits)}.
При ширине 2 мм ложных попаданий {integer(wide.false_hits)}, пропусков по всей сцене {integer(wide.misses)}.</p>
</section>
<section><h2>Карты попаданий</h2>
<figure><img alt="Карты попаданий эталона, GPU-атласа и расхождений по сценам"
src="data:image/png;base64,{image}">
<figcaption>На карте расхождений оранжевым показаны пропуски, пурпурным — ложные попадания,
сланцевым — парные попадания, светло-серым — промахи обоих полей.</figcaption></figure>
</section>
<section><h2>Условия замера</h2>
<p>Шаг атласа h = {millimeters(spacing)} мм, лента band = (√3/2)h. На каждую сцену приходится 128² лучей
через центры ячеек сетки 12×12 мм. Лучи идут вдоль +Z от z = −7 мм.
Плотность измерительной сетки задаёт шаг выборки 0,09375 мм и сама по себе
не гарантирует экранную точность при выборе LOD.</p>
<p>Пропуск — попадание в эталоне без попадания в атласе. Ложное попадание — попадание
в атласе при промахе эталона. Столбцы p99 и максимум показывают |z<sub>атлас</sub>−z<sub>эталон</sub>|/h
среди парных попаданий. Для p99 взят элемент с рангом ⌈0,99n⌉ в отсортированной выборке.</p>
<p>Пороги этой диагностики составляют p99 ≤ 0,5h и максимум ≤ 1h при отсутствии пропусков
и ложных попаданий. Оценка G1 использует другую метрику SDF/px и отдельное измерение у силуэта.
В этом прогоне время кадра и производительность не измерялись.</p></section>
<details><summary>Вывод Release</summary><pre>{escape(log.strip())}</pre></details>
</main></body></html>
""", encoding="utf-8")


def read_run(directory):
    masks, references, summaries, spacing = read_rays(directory / "rays.csv")
    log = (directory / "Release.txt").read_text(encoding="utf-8-sig")
    device, quality = validate_release(log, summaries, spacing)
    return masks, references, summaries, spacing, device, quality, log


def write_refinement(directory, sources):
    runs = {}
    devices = set()
    for source in sources:
        masks, references, summaries, spacing, device, _, _ = read_run(source)
        if spacing in runs:
            raise ValueError(f"В сравнении повторяется шаг h = {millimeters(spacing)} мм")
        runs[spacing] = masks, references, summaries
        devices.add(device)
    if runs.keys() != SPACING_LEVELS.keys() or len(devices) != 1:
        raise ValueError("Для сравнения нужны три разных шага на одном устройстве")
    spacings = sorted(runs, reverse=True)
    base_references = runs[spacings[0]][1]
    for _, references, _ in runs.values():
        if references.keys() != base_references.keys():
            raise ValueError("В сравниваемых прогонах должны совпадать наборы сцен")
        for name, depth in references.items():
            if not np.array_equal(depth, base_references[name], equal_nan=True):
                raise ValueError(f"{name} — эталонная геометрия изменилась между уровнями")

    row_count = len(base_references)
    figure, axes = plt.subplots(row_count, 3, figsize=(11, 3 * row_count), layout="constrained")
    figure.suptitle("Расхождения с эталоном при уточнении сетки", fontsize=21, color="#1c2b3e", fontweight="bold")
    colormap = ListedColormap(COLORS)
    data_rows = []
    for row, name in enumerate(base_references):
        for column, spacing in enumerate(spacings):
            masks, _, summaries = runs[spacing]
            summary = summaries[name]
            axis = axes[row, column]
            draw_ray_mask(axis, masks[name], colormap, bottom=row == row_count - 1, left=column == 0)
            step = millimeters(spacing)
            if row == 0:
                axis.set_title(f"h = {step} мм", fontsize=13, fontweight="bold", pad=9)
            if column == 0:
                axis.set_ylabel(f"{SCENES[name]}\nY, мм", fontsize=11, labelpad=8, color="#1c2b3e")
            counts = map(integer, (summary.paired_hits, summary.misses, summary.false_hits))
            cells = [step, *counts, f"{summary.p99_h * spacing:.4f}", f"{summary.max_h * spacing:.4f}"]
            data_rows.append(f'<tr><th scope="row">{SCENES[name]}</th>'
                             + "".join(f"<td>{value}</td>" for value in cells) + "</tr>")
    add_ray_legend(figure, "Парное попадание")
    image_path = directory / "refinement.png"
    figure.savefig(image_path, dpi=155)
    plt.close(figure)
    image = b64encode(image_path.read_bytes()).decode("ascii")
    device = devices.pop()
    (directory / "refinement.html").write_text(f"""<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Уточнение сетки SDF-атласа</title>
<style>
body {{ background: #f2f5f8; color: #1c2b3e; font: 16px/1.55 system-ui, sans-serif; margin: 0; }}
main {{ max-width: 74rem; margin: auto; padding: 2rem clamp(1rem, 4vw, 3.5rem); }}
p {{ max-width: 79ch; }} .table-scroll {{ overflow-x: auto; }}
table {{ width: 100%; border-collapse: collapse; background: white; font-variant-numeric: tabular-nums; }}
td, th {{ border-bottom: 1px solid #d4dde6; padding: .55rem .7rem; text-align: right; }}
th:first-child {{ text-align: left; }} thead {{ background: #dfe8ef; }}
tr:nth-child(6n+4), tr:nth-child(6n+5), tr:nth-child(6n+6) {{ background: #f6f8fb; }}
img {{ display: block; width: 100%; height: auto; margin-top: 1rem; }}
</style></head><body><main>
<h1>Уточнение сетки SDF-атласа</h1>
<p>Три аппаратных прогона Release на {escape(device)}. Геометрия и положение лучей одинаковы.
Для каждой сцены проведено 128² лучей через поле 12×12 мм вдоль +Z.
При уменьшении шага атласа h лента сохраняет ширину (√3/2)h.</p>
<div class="table-scroll"><table><thead><tr><th scope="col">Сцена</th><th scope="col">h, мм</th>
<th scope="col">Парные попадания</th><th scope="col">Пропуски</th><th scope="col">Ложные попадания</th>
<th scope="col">p99 ошибки, мм</th><th scope="col">Макс. ошибка, мм</th></tr></thead>
<tbody>{"".join(data_rows)}</tbody></table></div>
<p>Ошибки глубины указаны в мировых миллиметрах среди парных попаданий. Пропуски и ложные попадания
учтены отдельно. Плотность выборки лучей фиксирована. Критерий G1 оценивается отдельно по SDF/px.
Время кадра и производительность в этом прогоне не измерялись.</p>
<img alt="Карты расхождений с эталоном для шагов 1, 0,5 и 0,25 мм" src="data:image/png;base64,{image}">
</main></body></html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path,
                        default=Path(__file__).resolve().parents[1] / "results" / "s4-axis-surface")
    parser.add_argument("--compare", nargs=3, type=Path, metavar="RUN",
                        help="Сравнить три папки аппаратных прогонов, сохранив результат в directory")
    args = parser.parse_args()
    directory = args.directory
    if args.compare:
        write_refinement(directory, args.compare)
        return
    masks, _, summaries, spacing, device, quality, log = read_run(directory)
    image_path = directory / "comparison.png"
    plot_comparison(masks, image_path, spacing)
    write_report(directory / "report.html", image_path, summaries, spacing, device, quality, log)
    for scene, summary in summaries.items():
        print(f"{scene} rays={summary.rays} classified={summary.rays} paired={summary.paired_hits} "
              f"misses={summary.misses} false_hits={summary.false_hits}")


if __name__ == "__main__":
    main()
