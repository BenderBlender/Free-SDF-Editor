"""Сверяет попадания GPU-атласа с аналитическим полем и проекцией силуэта."""

import argparse
import csv
import json
from base64 import b64encode
from dataclasses import dataclass, field
from math import hypot, isclose, isfinite
from pathlib import Path
from struct import pack, unpack

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


# Литералы C++ сначала хранятся во float. Сам эталон ниже вычисляется в double.
def f32(value):
    return unpack("<f", pack("<f", value))[0]


CENTER = (0.3125, -0.4375, 0.6875)
SPHERE_RADIUS = f32(4.3)
BOX_HALF = (3.5, 3.0, 2.5)
ROUND_RADIUS = 0.875
PANEL_HALF = (f32(4.3), f32(3.7), 2.5)
CUTTER_X = 0.5
SLIT_WIDTH = {"slit_0_5mm": 0.5, "slit_2mm": 2.0}
CHAMFER_K = 0.875
X_SLAB_HALF = (3.5, 20.0, 20.0)
Z_SLAB_HALF = (20.0, 3.0, 2.5)
CHAMFER_X, CHAMFER_Y = X_SLAB_HALF[0], Z_SLAB_HALF[1]
INNER_X, INNER_Y = CHAMFER_X - CHAMFER_K, CHAMFER_Y - CHAMFER_K
OCTAGON = (
    (CHAMFER_X, INNER_Y), (INNER_X, CHAMFER_Y), (-INNER_X, CHAMFER_Y), (-CHAMFER_X, INNER_Y),
    (-CHAMFER_X, -INNER_Y), (-INNER_X, -CHAMFER_Y), (INNER_X, -CHAMFER_Y), (CHAMFER_X, -INNER_Y),
)
OCTAGON_EDGES = tuple(zip(OCTAGON, (*OCTAGON[1:], OCTAGON[0])))
SCENES = {
    "sphere": "Сфера",
    "box": "Острый бокс",
    "rounded_box": "Бокс со скруглением",
    "slit_0_5mm": "Прорезь 0,5 мм",
    "slit_2mm": "Прорезь 2 мм",
    "chamfer_box": "Бокс с плоской фаской",
}
SPACINGS = (1.0, 0.5, 0.25)
RAY_SIDE = 128
RAY_COORDINATES = frozenset(-6 + (i + 0.5) * 12 / RAY_SIDE for i in range(RAY_SIDE))
FIELDS = ["scene", "x", "y", "reference_z", "atlas_z", "classification", "error_h", "spacing_mm"]
CLASSIFICATIONS = {
    (False, False): "both_miss", (True, True): "paired_hit",
    (True, False): "miss", (False, True): "false_hit",
}
DEFAULT_ROOT = Path(__file__).resolve().parents[1] / "results" / "s4-blend-band"
REFERENCE_TOLERANCE_MM = 2e-12


def box_sdf(point, half):
    distances = tuple(abs(p) - h for p, h in zip(point, half))
    return hypot(*(max(q, 0.0) for q in distances)) + min(max(distances), 0.0)


def rounded_box_sdf(point, half):
    return box_sdf(point, tuple(extent - ROUND_RADIUS for extent in half)) - ROUND_RADIUS


def relative(point, center):
    return tuple(p - c for p, c in zip(point, center))


def exact_field(scene, x, y, z):
    point = x, y, z
    if scene == "sphere":
        return hypot(*relative(point, CENTER)) - SPHERE_RADIUS
    if scene == "box":
        return box_sdf(relative(point, CENTER), BOX_HALF)
    if scene == "rounded_box":
        return rounded_box_sdf(relative(point, CENTER), BOX_HALF)
    if scene in SLIT_WIDTH:
        panel = box_sdf(point, PANEL_HALF)
        cutter = box_sdf((x - CUTTER_X, y, z), (SLIT_WIDTH[scene] / 2, 4.5, 3.5))
        return max(panel, -cutter)
    if scene == "chamfer_box":
        a = box_sdf(point, X_SLAB_HALF)
        b = box_sdf(point, Z_SLAB_HALF)
        return max(a, b, (a + b + CHAMFER_K) / 2)
    raise ValueError(f"Неизвестная сцена {scene}")


def rectangle_sdf(x, y, left, right, half_y):
    return box_sdf((x - (left + right) / 2, y), ((right - left) / 2, half_y))


def signed_octagon_distance(x, y):
    # Вершины идут против часовой стрелки. Знак устанавливается по сторонам,
    # модуль — минимальным евклидовым расстоянием до конечного отрезка.
    near = float("inf")
    inside = True
    for start, end in OCTAGON_EDGES:
        dx, dy = end[0] - start[0], end[1] - start[1]
        px, py = x - start[0], y - start[1]
        inside &= dx * py - dy * px >= 0
        t = min(1.0, max(0.0, (px * dx + py * dy) / (dx * dx + dy * dy)))
        near = min(near, hypot(px - t * dx, py - t * dy))
    return -near if inside else near


def signed_silhouette_distance(scene, x, y):
    shifted = x - CENTER[0], y - CENTER[1]
    if scene == "sphere":
        return hypot(*shifted) - SPHERE_RADIUS
    if scene == "box":
        return box_sdf(shifted, BOX_HALF[:2])
    if scene == "rounded_box":
        return rounded_box_sdf(shifted, BOX_HALF[:2])
    if scene in SLIT_WIDTH:
        half_gap = SLIT_WIDTH[scene] / 2
        hx, hy = PANEL_HALF[:2]
        # Оба прямоугольника раздельны. Их рёбра входят в границу объединения.
        return min(rectangle_sdf(x, y, -hx, CUTTER_X - half_gap, hy),
                   rectangle_sdf(x, y, CUTTER_X + half_gap, hx, hy))
    if scene == "chamfer_box":
        return signed_octagon_distance(x, y)
    raise ValueError(f"Неизвестная сцена {scene}")


def check_known_points():
    cx, cy, cz = CENTER
    diagonal = ROUND_RADIUS / hypot(1, 1)
    rounded_xy = (cx + BOX_HALF[0] - ROUND_RADIUS + diagonal,
                  cy + BOX_HALF[1] - ROUND_RADIUS + diagonal)
    tests = (
        (exact_field("sphere", cx, cy, cz), -SPHERE_RADIUS),
        (exact_field("sphere", cx + SPHERE_RADIUS, cy, cz), 0),
        (exact_field("box", cx + 4.5, cy + 4, cz), hypot(1, 1)),
        (exact_field("rounded_box", *rounded_xy, cz), 0),
        (exact_field("slit_0_5mm", CUTTER_X, 0, 0), 0.25),
        (exact_field("slit_2mm", 0, 0, 0), 0.5),
        (exact_field("slit_2mm", 2, 0, 0), -0.5),
        (exact_field("chamfer_box", 3.125, 0, -2), 0),
        (exact_field("chamfer_box", 3.125, 0, -2.25), 0.125),
        (exact_field("chamfer_box", 3.125, 2.75, 0), 0.125),
        (signed_silhouette_distance("sphere", cx, cy), -SPHERE_RADIUS),
        (signed_silhouette_distance("box", cx + 4.5, cy + 4), hypot(1, 1)),
        (signed_silhouette_distance("rounded_box", *rounded_xy), 0),
        (signed_silhouette_distance("slit_0_5mm", CUTTER_X, 0), 0.25),
        (signed_silhouette_distance("slit_2mm", 2, 0), -0.5),
        (signed_silhouette_distance("chamfer_box", 3.125, 2.75), 0.25 / hypot(1, 1)),
        (signed_silhouette_distance("chamfer_box", 4.5, 2.125), 1.0),
        (signed_silhouette_distance("chamfer_box", 0, 0), -3.0),
    )
    for index, (actual, expected) in enumerate(tests, 1):
        if not isclose(actual, expected, rel_tol=0, abs_tol=REFERENCE_TOLERANCE_MM):
            raise ValueError(f"Аналитическая проверка {index}: {actual:.17g} вместо {expected:.17g}")
    return len(tests)


def percentiles(values):
    if not values:
        return {"count": 0, "p99_h": None, "max_h": None}
    ordered = sorted(values)
    rank = (99 * len(ordered) + 99) // 100
    return {"count": len(ordered), "p99_h": ordered[rank - 1], "max_h": ordered[-1]}


@dataclass
class Measurements:
    ref_hits: int = 0
    paired_hits: int = 0
    max_reference_field_mm: float = 0
    field_at_cache_hit_h: list = field(default_factory=list)
    silhouette_at_miss_h: list = field(default_factory=list)
    silhouette_at_false_hit_h: list = field(default_factory=list)

    def summarize(self, scene, rays):
        return {
            "scene": scene,
            "rays": rays,
            "ref_hits": self.ref_hits,
            "cache_hits": len(self.field_at_cache_hit_h),
            "paired_hits": self.paired_hits,
            "misses": len(self.silhouette_at_miss_h),
            "false_hits": len(self.silhouette_at_false_hit_h),
            "max_reference_field_mm": self.max_reference_field_mm,
            "field_at_cache_hit": percentiles(self.field_at_cache_hit_h),
            "silhouette_at_miss": percentiles(self.silhouette_at_miss_h),
            "silhouette_at_false_hit": percentiles(self.silhouette_at_false_hit_h),
            "silhouette_at_mismatch": percentiles(self.silhouette_at_miss_h + self.silhouette_at_false_hit_h),
        }


def read_depth(raw):
    if raw == "":
        return None
    depth = float(raw)
    if not isfinite(depth) or not -7 <= depth <= 7:
        raise ValueError(f"Глубина за пределами сцены ({raw})")
    return depth


def analyze_run(path, spacing):
    samples = {scene: Measurements() for scene in SCENES}
    seen = {scene: set() for scene in SCENES}
    with path.open(encoding="utf-8-sig", newline="") as stream:
        rows = csv.DictReader(stream)
        if rows.fieldnames != FIELDS:
            raise ValueError(f"{path}: неожиданные столбцы CSV")
        for row in rows:
            try:
                if None in row or None in row.values() or float(row["spacing_mm"]) != spacing:
                    raise ValueError("Неверное число полей или шаг")
                scene = row["scene"]
                points = seen[scene]
                x, y = float(row["x"]), float(row["y"])
                if x not in RAY_COORDINATES or y not in RAY_COORDINATES or (x, y) in points:
                    raise ValueError("Луч отсутствует в сетке или повторяется")
                points.add((x, y))
                reference = read_depth(row["reference_z"])
                atlas = read_depth(row["atlas_z"])
                ref_hit, cache_hit = reference is not None, atlas is not None
                if row["classification"] != CLASSIFICATIONS[ref_hit, cache_hit]:
                    raise ValueError("Классификация расходится с наличием глубины")
                silhouette = signed_silhouette_distance(scene, x, y)
                if ref_hit != (silhouette <= 0):
                    raise ValueError(f"Эталонное попадание расходится с проекцией (d = {silhouette:.17g})")
                measured = samples[scene]
                if ref_hit:
                    measured.ref_hits += 1
                    residual = abs(exact_field(scene, x, y, reference))
                    if residual > REFERENCE_TOLERANCE_MM:
                        raise ValueError(f"Эталонная глубина не соответствует нулю поля (|F| = {residual:.17g})")
                    measured.max_reference_field_mm = max(measured.max_reference_field_mm, residual)
                if cache_hit:
                    measured.field_at_cache_hit_h.append(abs(exact_field(scene, x, y, atlas)) / spacing)
                if ref_hit and cache_hit:
                    measured.paired_hits += 1
                elif ref_hit:
                    measured.silhouette_at_miss_h.append(abs(silhouette) / spacing)
                elif cache_hit:
                    measured.silhouette_at_false_hit_h.append(abs(silhouette) / spacing)
            except (KeyError, ValueError) as error:
                raise ValueError(f"{path}, строка {rows.line_num} — {error}") from error
    for scene, points in seen.items():
        if len(points) != RAY_SIDE**2 or not samples[scene].ref_hits:
            raise ValueError(f"{path}, {scene} — неполная сетка или нет эталонных попаданий")
    return {
        "spacing_mm": spacing,
        "source": f"{path.parent.name}/{path.name}",
        "scenes": [m.summarize(scene, len(seen[scene])) for scene, m in samples.items()],
    }


def plot_metrics(runs, path):
    fig, axes = plt.subplots(1, 2, figsize=(11.5, 5.7), layout="constrained", facecolor="#ffffff")
    fig.suptitle("Точное поле и расстояние до силуэта", fontsize=18, fontweight="bold", color="#1b2b42")
    colors = ("#287c82", "#586377", "#7757b8", "#bb306e", "#888800", "#bd5a27")
    positions = range(len(runs))
    for index, label in enumerate(SCENES.values()):
        for axis, key in zip(axes, ("field_at_cache_hit", "silhouette_at_mismatch")):
            axis.plot(positions, [run["scenes"][index][key]["p99_h"] for run in runs],
                      label=label, color=colors[index], marker=("o", "s", "D", "^", "v", "P")[index],
                      linewidth=1.7, markersize=6)
    for axis, title in zip(axes, ("Поле в попаданиях атласа", "Контур при расхождении попаданий")):
        axis.set_title(title, fontsize=13)
        axis.set_xlabel("Шаг атласа h, мм")
        axis.set_ylabel("p99, в единицах h")
        axis.set_ylim(bottom=0)
        axis.set_xticks(list(positions), [f'{run["spacing_mm"]:g}'.replace(".", ",") for run in runs])
        axis.grid(axis="y", alpha=0.3)
        axis.spines[["top", "right"]].set_visible(False)
    handles, labels = axes[0].get_legend_handles_labels()
    fig.legend(handles, labels, loc="outside lower center", ncols=3, frameon=False)
    fig.savefig(path, dpi=150)
    plt.close(fig)


def quantity(value):
    return "—" if value is None else f"{value:.6f}".replace(".", ",")


def write_report(path, png, results):
    body_rows = []
    for run in results["runs"]:
        for scene in run["scenes"]:
            position = scene["field_at_cache_hit"]
            silhouette = scene["silhouette_at_mismatch"]
            cells = [
                f'{run["spacing_mm"]:g}'.replace(".", ","), scene["cache_hits"], scene["misses"], scene["false_hits"],
                quantity(position["p99_h"]), quantity(position["max_h"]),
                quantity(silhouette["p99_h"]), quantity(silhouette["max_h"]),
            ]
            body_rows.append(f'<tr><th scope="row">{SCENES[scene["scene"]]}</th>'
                             + "".join(f"<td>{value}</td>" for value in cells) + "</tr>")
    embedded = b64encode(png.read_bytes()).decode("ascii")
    path.write_text(f"""<!doctype html>
<html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>Точное поле и силуэт SDF-атласа</title>
<style>
body {{ margin: 0; background: #f2f5f8; color: #1c2b3e; font: 16px/1.55 system-ui, sans-serif; }}
main {{ max-width: 74rem; margin: auto; padding: 2rem clamp(1rem, 4vw, 3.5rem); }}
p {{ max-width: 83ch; }} .scroll {{ overflow-x: auto; }}
table {{ width: 100%; border-collapse: collapse; background: white; font-variant-numeric: tabular-nums; }}
td, th {{ border-bottom: 1px solid #d4dde6; padding: .55rem .65rem; text-align: right; }}
th:first-child {{ text-align: left; }} thead {{ background: #dfe8ef; }}
tbody tr:nth-child(n+7):nth-child(-n+12) {{ background: #f6f8fb; }}
img {{ display: block; width: 100%; height: auto; }}
</style></head><body><main>
<h1>Точное поле в попаданиях атласа и расстояние до силуэта</h1>
<p>Шесть сцен, три шага атласа и 128² лучей вдоль +Z на сцену при каждом шаге.
Площадь выборки 12×12 мм. В точках, найденных GPU-атласом, вычислено аналитическое поле F без
ограничения лентой. В расчёт |F(x,y,z<sub>атлас</sub>)|/h вошли все попадания атласа,
включая ложные. Для булевых сцен F — поле операции в полном диапазоне.
Составное поле может отличаться от евклидова расстояния до ближайшей точки поверхности.</p>
<div class="scroll"><table><thead><tr>
<th scope="col">Сцена</th><th scope="col">h, мм</th><th scope="col">Попадания атласа</th>
<th scope="col">Пропуски</th><th scope="col">Ложные попадания</th>
<th scope="col">p99 поля, h</th><th scope="col">Макс. поля, h</th>
<th scope="col">p99 до контура, h</th><th scope="col">Макс. до контура, h</th>
</tr></thead><tbody>{"".join(body_rows)}</tbody></table></div>
<p>До контура измерено кратчайшее евклидово расстояние в плоскости XY от луча до границы
аналитического силуэта. В таблице объединены пропуски и ложные попадания. Для пропуска луч проходит
внутри эталонного силуэта и пересекает 3D-поверхность. Число в таблице показывает,
насколько далеко этот луч находится от границы силуэта. p99 — элемент с рангом ⌈0,99n⌉.</p>
<img alt="Две диаграммы p99 поля и расстояния до контура для шести сцен на трёх шагах сетки"
src="data:image/png;base64,{embedded}">
<p>Проверены {results["analytic_tests"]} контрольных аналитических точек, проекция всех лучей и нулевое поле
во всех эталонных попаданиях. Максимальный остаток у эталонной глубины —
{results["max_reference_field_mm"]:.3g} мм.</p>
<p>Выборка лучей в плоскости XY и шаг атласа задают условия стенда. Экранный LOD и допуски
в пикселях нужно измерить в полном кадре. На основе этих данных итоговый вердикт G1 не выставлен.</p>
</main></body></html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("root", type=Path, nargs="?", default=DEFAULT_ROOT)
    root = parser.parse_args().root
    analytic_tests = check_known_points()
    runs = [analyze_run(root / f"axis-refine-{level}" / "rays.csv", spacing)
            for level, spacing in enumerate(SPACINGS)]
    results = {
        "analytic_tests": analytic_tests,
        "max_reference_field_mm": max(row["max_reference_field_mm"] for run in runs for row in run["scenes"]),
        "runs": runs,
    }
    target = root / "position"
    target.mkdir(exist_ok=True)
    (target / "metrics.json").write_text(json.dumps(results, ensure_ascii=False, indent=2, allow_nan=False) + "\n",
                                         encoding="utf-8")
    chart = target / "position.png"
    plot_metrics(runs, chart)
    write_report(target / "report.html", chart, results)
    print(f"POSITION_DATA_PASS rays={sum(s['rays'] for run in runs for s in run['scenes'])} "
          f"analytic_tests={analytic_tests} max_reference_field_mm={results['max_reference_field_mm']:.9g}")


if __name__ == "__main__":
    main()
