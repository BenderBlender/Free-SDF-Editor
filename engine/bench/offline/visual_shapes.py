"""Построить объёмные виды и сечения выбранной пары форм из полей CPU-движка."""

import argparse
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.lines import Line2D
from matplotlib.patches import Rectangle
import numpy as np
from scipy.ndimage import map_coordinates


GRID_SIZE = 97
GRID_START = -12.0
GRID_STEP = 0.25
GRID_END = GRID_START + (GRID_SIZE - 1) * GRID_STEP
GRID_AXIS = np.linspace(GRID_START, GRID_END, GRID_SIZE)
BG = np.array([0.953, 0.966, 0.978], dtype=np.float32)
PAIRS = {
    "link-hex": (
        "Звено и шестигранная призма",
        (
            ("link", "Звено", "Длина по Y 16 мм  ·  ширина по X 8 мм  ·  отверстие по X 4 мм"),
            ("hex", "Шестигранная призма", "Между параллельными гранями 12 мм  ·  толщина 8 мм"),
        ),
    ),
    "coin-cylinder": (
        "Монета и вытянутый цилиндр",
        (
            ("coin", "Монета", "Диаметр 12 мм  ·  толщина 3 мм"),
            ("stretched", "Вытянутый цилиндр", "Длина по X 14 мм  ·  ширина 6 мм  ·  высота 5 мм"),
        ),
    ),
    "frustum-bicapsule": (
        "Скруглённый усечённый конус и бикапсула",
        (
            ("frustum", "Усечённый конус", "Торцы до скругления Ø12 и Ø5 мм  ·  высота 9 мм  ·  скругление 1 мм"),
            ("bicapsule", "Бикапсула", "Радиусы 4 и 2 мм  ·  расстояние между центрами 6 мм"),
        ),
    ),
}
CATALOG = (
    ("box", "Бокс"),
    ("rounded_box", "Скруглённый бокс"),
    ("cylinder", "Цилиндр"),
    ("rounded_cylinder", "Скруглённый цилиндр"),
    ("cone", "Конус"),
    ("rounded_cone", "Усечённый конус со скруглением"),
    ("capsule", "Капсула"),
    ("round_cone", "Капсула с разными радиусами"),
    ("torus", "Тор"),
    ("link", "Звено"),
    ("hex_prism", "Шестигранная призма"),
    ("coin", "Монета"),
    ("stretched_cylinder", "Вытянутый цилиндр"),
    ("bicapsule", "Бикапсула"),
)
COLORS = ([0.20, 0.58, 0.79], [0.77, 0.50, 0.26])


def load_field(path):
    values = np.fromfile(path, dtype="<f4")
    if values.size != GRID_SIZE**3 or not np.isfinite(values).all():
        raise ValueError(f"{path}: ожидалось {GRID_SIZE**3} конечных значений Float32")
    return values.reshape((GRID_SIZE,) * 3)


def sample_field(field, points):
    # В файле X меняется быстрее всего, поэтому scipy получает индексы Z, Y, X.
    indices = (points[..., ::-1] - GRID_START) / GRID_STEP
    return map_coordinates(field, np.moveaxis(indices, -1, 0), order=1,
                           mode="constant", cval=100.0, prefilter=False)


def render_orthographic(field, color, width=530, height=330, pixels_per_mm=19):
    camera = np.array([0.32, 0.43, 1.0], dtype=np.float32)
    camera /= np.linalg.norm(camera)
    right = np.cross([0.0, 1.0, 0.0], camera).astype(np.float32)
    right /= np.linalg.norm(right)
    up = np.cross(camera, right)
    x = (np.arange(width, dtype=np.float32) + 0.5 - width / 2) / pixels_per_mm
    y = (height / 2 - np.arange(height, dtype=np.float32) - 0.5) / pixels_per_mm
    origin = x[None, :, None] * right + y[:, None, None] * up
    origin = origin.reshape(-1, 3)
    pixels = np.arange(origin.shape[0])
    image = np.broadcast_to(BG, origin.shape).copy()

    # Идём от камеры внутрь поля до первого перехода через ноль.
    depths = np.linspace(22.0, -22.0, 221, dtype=np.float32)
    previous = sample_field(field, origin + depths[0] * camera)
    light = np.array([-0.47, 0.61, 0.64], dtype=np.float32)
    light /= np.linalg.norm(light)
    half_vector = light + camera
    half_vector /= np.linalg.norm(half_vector)
    offsets = np.eye(3, dtype=np.float32) * (GRID_STEP / 2)
    for depth_before, depth in zip(depths[:-1], depths[1:]):
        if not pixels.size:
            break
        current = sample_field(field, origin + depth * camera)
        crossed = (previous > 0) & (current <= 0)
        if crossed.any():
            prev_dist = previous[crossed]
            fraction = prev_dist / (prev_dist - current[crossed])
            hit_depth = depth_before + fraction * (depth - depth_before)
            hit = origin[crossed] + hit_depth[:, None] * camera
            normal = np.stack([
                sample_field(field, hit + offset) - sample_field(field, hit - offset)
                for offset in offsets
            ], axis=1)
            normal /= np.maximum(np.linalg.norm(normal, axis=1, keepdims=True), 1e-8)
            diffuse = np.maximum(normal @ light, 0)
            specular = np.maximum(normal @ half_vector, 0) ** 24
            rim = (1 - np.clip(normal @ camera, 0, 1)) ** 2
            shade = (0.40 + 0.64 * diffuse + 0.08 * rim)[:, None]
            image[pixels[crossed]] = np.clip(shade * color + 0.16 * specular[:, None], 0, 1)
            remaining = ~crossed
            pixels = pixels[remaining]
            origin = origin[remaining]
            previous = current[remaining]
        else:
            previous = current
    return image.reshape(height, width, 3)


def draw_section(ax, section, ordinate, color):
    ax.set_facecolor(BG)
    ax.set_axisbelow(True)
    ax.grid(color="#dce4ef", linewidth=0.6)
    ax.axhline(0, color="#9baabd", linewidth=0.8, zorder=1)
    ax.axvline(0, color="#9baabd", linewidth=0.8, zorder=1)
    ax.contourf(GRID_AXIS, GRID_AXIS, section, levels=[-np.inf, 0],
                colors=[color], alpha=0.28, zorder=2)
    ax.contour(GRID_AXIS, GRID_AXIS, section, levels=[0],
               colors=[color * 0.66], linewidths=1.8, zorder=3)
    ax.set_xlim(-10, 10)
    ax.set_ylim(-9, 9)
    ax.set_aspect("equal")
    ax.set_xticks([-8, -4, 0, 4, 8])
    ax.set_yticks([-8, -4, 0, 4, 8])
    ax.set_xlabel("X, мм", labelpad=2)
    ax.set_ylabel(f"{ordinate}, мм", labelpad=2)
    ax.tick_params(length=2, color="#9baabd", labelcolor="#44546a")
    for spine in ax.spines.values():
        spine.set_color("#b9c6d7")


def build_plate(folder, output, pair="link-hex"):
    title, shapes = PAIRS[pair]
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    fig = plt.figure(figsize=(15, 8.5), dpi=100, facecolor="#ffffff")
    fig.text(0.045, 0.947, title, fontsize=26, weight="bold")
    fig.text(0.046, 0.909, "Поверхности и сечения из численного поля движка",
             fontsize=11, color="#44546a")
    grid = fig.add_gridspec(2, 3, width_ratios=[1.38, 1, 1], left=0.045,
                            right=0.962, bottom=0.085, top=0.839, wspace=0.27, hspace=0.30)
    mid = GRID_SIZE // 2
    for row, (filename, name, dimensions) in enumerate(shapes):
        field = load_field(folder / f"{filename}.f32")
        color = np.asarray(COLORS[row])
        view = fig.add_subplot(grid[row, 0])
        view.imshow(render_orthographic(field, color), interpolation="antialiased")
        view.set_axis_off()
        view.set_title(name, loc="left", pad=8, fontsize=16, fontweight="bold")
        view.text(0, -0.052, dimensions, transform=view.transAxes, va="top",
                  fontsize=9.5, color="#44546a")

        xy = fig.add_subplot(grid[row, 1])
        draw_section(xy, field[mid, :, :], "Y", color)
        xy.set_title("Сечение XY · Z = 0", pad=10, fontsize=12, fontweight="bold")
        xz = fig.add_subplot(grid[row, 2])
        draw_section(xz, field[:, mid, :], "Z", color)
        xz.set_title("Сечение XZ · Y = 0", pad=10, fontsize=12, fontweight="bold")

    fig.text(0.046, 0.025, "Слева ортографический вид. Контуры сечений показывают границу формы. "
             "Шаг исходной сетки 0,25 мм.", fontsize=9, color="#44546a")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def build_catalog(folder, output):
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 9,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    fig = plt.figure(figsize=(13, 9), dpi=100, facecolor="#ffffff")
    fig.text(0.045, 0.955, "Каталог примитивов", fontsize=24, weight="bold")
    fig.text(0.047, 0.916, "Движок построил все 14 форм по коду типа и геометрическим параметрам.",
             fontsize=11, color="#44546a")
    grid = fig.add_gridspec(4, 4, left=0.045, right=0.965, bottom=0.045,
                            top=0.87, wspace=0.14, hspace=0.24)
    for index, (filename, name) in enumerate(CATALOG):
        field = load_field(folder / "catalog" / f"{filename}.f32")
        color = np.asarray(COLORS[index % len(COLORS)])
        ax = fig.add_subplot(grid[index // 4, index % 4])
        ax.imshow(render_orthographic(field, color, width=220, height=160, pixels_per_mm=12),
                  interpolation="antialiased")
        ax.set_axis_off()
        ax.set_title(name, pad=4, fontsize=10.5, fontweight="bold")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def load_xy_section(path):
    values = np.fromfile(path, dtype="<f4")
    if values.size != GRID_SIZE**2 or not np.isfinite(values).all():
        raise ValueError(f"{path}: ожидается {GRID_SIZE**2} конечных значений Float32")
    return values.reshape(GRID_SIZE, GRID_SIZE)


def configure_operation_axes(ax):
    ax.set_facecolor(BG)
    ax.set_axisbelow(True)
    ax.grid(color="#dce4ef", linewidth=0.6)
    ax.set(xlim=(-8.5, 8.5), ylim=(-7.5, 7.5), aspect="equal",
           xticks=[-8, -4, 0, 4, 8], yticks=[-4, 0, 4], xlabel="X, мм", ylabel="Y, мм")
    ax.tick_params(length=2, color="#9baabd", labelcolor="#44546a")
    for spine in ax.spines.values():
        spine.set_color("#b9c6d7")


def build_operations(folder, output):
    fields = folder / "operations"
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    fig = plt.figure(figsize=(12.5, 6), dpi=100, facecolor="#ffffff")
    fig.text(0.055, 0.908, "Булевы операции SDF", fontsize=25, weight="bold")
    fig.text(0.056, 0.854, "Сечение XY при Z = 0", fontsize=12, color="#44546a")

    operands = fig.add_axes([0.744, 0.65, 0.195, 0.27])
    configure_operation_axes(operands)
    operands.set_title("Исходные сферы", pad=6, fontsize=12, weight="bold")
    operands.tick_params(labelbottom=False, labelleft=False)
    operands.set(xlabel="", ylabel="")
    for name, x, color in (("a", -2.5, "#006a8a"), ("b", 2.5, "#aa5024")):
        section = load_xy_section(fields / f"sphere_{name}.f32")
        operands.contour(GRID_AXIS, GRID_AXIS, section, levels=[0], colors=[color], linewidths=1.8)
        operands.text(x, 0, name.upper(), ha="center", va="center", color=color, weight="bold")

    hard_color = "#1b2940"
    smooth_color = "#087780"
    fig.legend(handles=[
        Line2D([], [], color=hard_color, linestyle="--", linewidth=1.0, label="Жёсткая граница"),
        Line2D([], [], color=smooth_color, linewidth=2.3, label="Плавная граница · k = 3 мм"),
    ], loc="upper left", bbox_to_anchor=(0.049, 0.783), ncol=2, frameon=False)
    fig.text(0.056, 0.696, "Радиус сфер 5 мм · расстояние между центрами 5 мм",
             fontsize=10, color="#44546a")

    grid = fig.add_gridspec(1, 3, left=0.057, right=0.945, bottom=0.13, top=0.575, wspace=0.23)
    operations = (
        ("union", "Объединение A ∪ B"),
        ("difference", "Вычитание A − B"),
        ("intersect", "Пересечение A ∩ B"),
    )
    for column, (name, title) in enumerate(operations):
        hard = load_xy_section(fields / f"{name}_hard.f32")
        smooth = load_xy_section(fields / f"{name}_smooth.f32")
        ax = fig.add_subplot(grid[0, column])
        configure_operation_axes(ax)
        ax.set_title(title, pad=8, fontsize=13, weight="bold")
        ax.contourf(GRID_AXIS, GRID_AXIS, smooth, levels=[-np.inf, 0],
                    colors=["#8ad6d5"], alpha=0.45, zorder=2)
        ax.contour(GRID_AXIS, GRID_AXIS, smooth, levels=[0],
                   colors=[smooth_color], linewidths=2.3, zorder=3)
        ax.contour(GRID_AXIS, GRID_AXIS, hard, levels=[0],
                   colors=[hard_color], linewidths=1.0, linestyles="--", zorder=4)

    fig.text(0.056, 0.031, "Нулевые контуры полей CPU-движка · шаг сетки 0,25 мм",
             fontsize=9, color="#44546a")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def build_operation_matrix(folder, output):
    fields = folder / "operations"
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    operations = (
        ("union", "Объединение"),
        ("difference", "Вычитание"),
        ("intersect", "Пересечение"),
        ("inset", "Врезка"),
    )
    blends = (
        ("hard", "Жёсткая кромка"),
        ("smooth", "Плавная"),
        ("chamfer", "Фаска"),
        ("inverted_round", "Обратное скругление"),
    )

    fig = plt.figure(figsize=(14, 10.5), dpi=100, facecolor="#ffffff")
    fig.text(0.055, 0.954, "Булевы операции и обработка кромки", fontsize=25, weight="bold")
    fig.text(0.056, 0.925, "Сечения XY при Z = 0 · радиус сфер 5 мм · центры X = ±2,5 мм · k = 3 мм",
             fontsize=11, color="#44546a")
    grid = fig.add_gridspec(4, 4, left=0.162, right=0.966, bottom=0.071, top=0.855,
                            wspace=0.20, hspace=0.14)

    for row, (name, row_title) in enumerate(operations):
        hard = load_xy_section(fields / f"{name}_hard.f32")
        for column, (suffix, title) in enumerate(blends):
            section = hard if suffix == "hard" else load_xy_section(fields / f"{name}_{suffix}.f32")
            ax = fig.add_subplot(grid[row, column])
            configure_operation_axes(ax)
            ax.set(xlabel="", ylabel="")
            ax.tick_params(labelbottom=row == len(operations) - 1, labelleft=column == 0)
            if row == 0:
                ax.set_title(title, pad=10, fontsize=12, weight="bold")
            if column == 0:
                ax.text(-0.16, 0.5, row_title, transform=ax.transAxes, ha="right", va="center",
                        fontsize=12, weight="bold")
            ax.contourf(GRID_AXIS, GRID_AXIS, section, levels=[-np.inf, 0],
                        colors=["#8ad6d5"], alpha=0.45, zorder=2)
            if suffix != "hard":
                ax.contour(GRID_AXIS, GRID_AXIS, hard, levels=[0], colors=["#50627b"],
                           linewidths=0.85, linestyles="--", zorder=3)
            ax.contour(GRID_AXIS, GRID_AXIS, section, levels=[0], colors=["#087780"],
                       linewidths=1.7, zorder=4)

    fig.legend(handles=[
        Line2D([], [], color="#087780", linewidth=1.7, label="Граница результата"),
        Line2D([], [], color="#50627b", linestyle="--", linewidth=0.85, label="Жёсткая граница для сравнения"),
    ], loc="upper left", bbox_to_anchor=(0.050, 0.916), ncol=2, frameon=False)
    fig.text(0.162, 0.022, "Оси X и Y в миллиметрах · шаг сетки 0,25 мм · поля CPU-движка",
             fontsize=9, color="#44546a")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def build_transform(folder, output):
    fields = folder / "transform"
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    fig = plt.figure(figsize=(12.5, 5.1), dpi=100, facecolor="#ffffff")
    fig.text(0.055, 0.911, "Трансформации примитива SDF", fontsize=24, weight="bold")
    fig.text(0.056, 0.855, "Сечение XY при Z = 0 · скруглённый бокс 8 × 4 × 5 мм · радиус 0,5 мм",
             fontsize=11, color="#44546a")
    figures = (
        ("original", "Исходная форма", (0, 0), "Центр (0; 0) мм · угол 0° · масштаб 1"),
        ("rotated", "Перенос и поворот", (2, 1), "Центр (2; 1) мм · угол 45° · масштаб 1"),
        ("scaled", "Равномерный масштаб", (2, 1), "Центр (2; 1) мм · угол 45° · масштаб 1,5"),
    )
    grid = fig.add_gridspec(1, 3, left=0.06, right=0.945, bottom=0.21, top=0.738, wspace=0.25)
    previous = None
    for column, (name, title, center, subtitle) in enumerate(figures):
        section = load_xy_section(fields / f"{name}.f32")
        ax = fig.add_subplot(grid[0, column])
        configure_operation_axes(ax)
        ax.set(xlim=(-9, 9), ylim=(-9, 9), yticks=[-8, -4, 0, 4, 8])
        ax.set_title(title, pad=10, fontsize=13, weight="bold")
        ax.text(0.5, -0.22, subtitle, transform=ax.transAxes, ha="center", fontsize=9, color="#44546a")
        ax.contourf(GRID_AXIS, GRID_AXIS, section, levels=[-np.inf, 0],
                    colors=["#8ad6d5"], alpha=0.45, zorder=2)
        if previous is not None:
            ax.contour(GRID_AXIS, GRID_AXIS, previous, levels=[0], colors=["#50627b"],
                       linewidths=1, linestyles="--", zorder=3)
        ax.contour(GRID_AXIS, GRID_AXIS, section, levels=[0], colors=["#087780"], linewidths=2, zorder=4)
        ax.plot(*center, marker="+", color="#142c48", markersize=9, markeredgewidth=1.5, zorder=5)
        previous = section

    fig.text(0.056, 0.025, "Пунктир — предыдущий контур · крест — центр · шаг сетки 0,25 мм",
             fontsize=9, color="#44546a")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def build_bounds(folder, output):
    fields = folder / "bounds"
    matplotlib.rcParams.update({
        "font.family": "DejaVu Sans", "font.size": 10,
        "text.color": "#142c48", "axes.labelcolor": "#44546a",
    })
    fig = plt.figure(figsize=(12.5, 5.3), dpi=100, facecolor="#ffffff")
    fig.text(0.055, 0.921, "Мировые рамки примитивов", fontsize=24, weight="bold")
    fig.text(0.056, 0.865, "Рамки охватывают весь объём · контуры формы взяты в сечении Z = 0",
             fontsize=11, color="#44546a")
    fig.legend(handles=[
        Line2D([], [], color="#087780", linewidth=2, label="Сечение формы при Z = 0"),
        Line2D([], [], color="#ab542d", linewidth=1.5, linestyle="--", label="Проекция мировой рамки на XY"),
    ], loc="upper left", bbox_to_anchor=(0.049, 0.833), ncol=2, frameon=False)

    examples = (
        ("cone", "Конус", "Основание на Y = 0"),
        ("bicapsule", "Асимметричная бикапсула", "Поворот на 90° вокруг Y"),
        ("rounded_box", "Скруглённый бокс", "Поворот на 45° вокруг Z"),
    )
    grid = fig.add_gridspec(1, 3, left=0.058, right=0.946, bottom=0.19, top=0.69, wspace=0.25)
    for column, (name, title, caption) in enumerate(examples):
        section = load_xy_section(fields / f"{name}.f32")
        bounds_path = fields / f"{name}.aabb"
        bounds = np.loadtxt(bounds_path)
        if bounds.shape != (2, 3) or not np.isfinite(bounds).all() or np.any(bounds[0] > bounds[1]):
            raise ValueError(f"{bounds_path}: ожидаются две строки XYZ с нижней и верхней границей")
        lower, upper = bounds
        ax = fig.add_subplot(grid[0, column])
        configure_operation_axes(ax)
        ax.set(xlim=(-8, 8), ylim=(-7, 8))
        ax.set_title(title, pad=8, fontsize=13, weight="bold")
        axial_range = f"Z рамки [{lower[2]:.2f}; {upper[2]:.2f}] мм".replace(".", ",")
        ax.text(0.5, -0.22, f"{caption} · {axial_range}", transform=ax.transAxes,
                ha="center", fontsize=9, color="#44546a")
        ax.contourf(GRID_AXIS, GRID_AXIS, section, levels=[-np.inf, 0],
                    colors=["#8ad6d5"], alpha=0.45, zorder=2)
        ax.contour(GRID_AXIS, GRID_AXIS, section, levels=[0], colors=["#087780"], linewidths=2, zorder=3)
        ax.add_patch(Rectangle(lower[:2], *(upper - lower)[:2], fill=False, edgecolor="#ab542d",
                               linewidth=1.5, linestyle="--", zorder=4))

    fig.text(0.056, 0.025, "Данные CPU-ядра · шаг сетки 0,25 мм", fontsize=9, color="#44546a")
    output.parent.mkdir(parents=True, exist_ok=True)
    fig.savefig(output)
    plt.close(fig)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path, help="каталог с полями Float32")
    parser.add_argument("output", type=Path, help="путь к PNG")
    parser.add_argument("--pair",
                        choices=(*PAIRS, "catalog", "operations", "operation-matrix", "transform", "bounds"),
                        default="link-hex",
                        help="пара файлов: " + "; ".join(
                            f"{name}: " + " и ".join(f"{shape[0]}.f32" for shape in pair[1])
                            for name, pair in PAIRS.items()) + "; catalog: 14 файлов форм"
                            "; operations: сечения двух сфер и шести комбинаций"
                            "; operation-matrix: все 16 комбинаций"
                            "; transform: перенос, поворот и масштаб"
                            "; bounds: мировые рамки трёх примитивов")
    args = parser.parse_args()
    if args.pair == "catalog":
        build_catalog(args.folder, args.output)
    elif args.pair == "operations":
        build_operations(args.folder, args.output)
    elif args.pair == "operation-matrix":
        build_operation_matrix(args.folder, args.output)
    elif args.pair == "transform":
        build_transform(args.folder, args.output)
    elif args.pair == "bounds":
        build_bounds(args.folder, args.output)
    else:
        build_plate(args.folder, args.output, args.pair)


if __name__ == "__main__":
    main()
