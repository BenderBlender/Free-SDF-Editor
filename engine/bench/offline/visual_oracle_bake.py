"""Восстанавливает сечение фактического R16_SNORM-атласа сцены S2 и строит отчёт BAKE."""

import argparse
from base64 import b64encode
import csv
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
from html import escape
import json
from math import gcd, prod
from pathlib import Path
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import BoundaryNorm, TwoSlopeNorm
import numpy as np


DEFAULT = Path(__file__).resolve().parents[1] / "results" / "s4-oracle-bake"
PREFIX = "S4_ORACLE_BAKE_"
CSV_FIELDS = ("job", "bx", "by", "bz", "sx", "sy", "sz", "instructions")


@dataclass(frozen=True)
class Job:
    brick: tuple[int, int, int]
    slot: tuple[int, int, int]
    instructions: int


@dataclass(frozen=True)
class Run:
    config: str
    gpu: str
    pack_ms: Decimal
    warmup_ms: Decimal
    timings_ms: tuple[Decimal, ...]
    errors_mm: tuple[Decimal, ...]


def read_metadata(path):
    meta = json.loads(path.read_text(encoding="utf-8-sig"))
    expected = {"format": "R16_SNORM", "byte_order": "little", "layout": "physical_xyz_x_fast",
                "extent": [104, 112, 64], "world_grid": [26, 14, 4], "slot_grid": [13, 14, 8],
                "first_brick": [-13, -7, -2], "brick_side": 8, "brick_pitch": 7, "spacing": 1,
                "permutation_multiplier": 37, "permutation_offset": 17, "source_count": 1000}
    if any(meta[key] != value for key, value in expected.items()):
        raise ValueError(f"{path.name} — формат или геометрия не совпадают с фикстурой S2")
    # В дампе max_digits10 цифр для исходного float. Восстанавливаем именно это значение.
    meta["band"] = float(np.float32(meta["band"]))
    if not np.isfinite(meta["band"]) or meta["band"] <= 0:
        raise ValueError(f"{path.name} — полоса должна быть конечной и положительной")
    return meta


def xyz(index, shape):
    return index % shape[0], index // shape[0] % shape[1], index // (shape[0] * shape[1])


def read_jobs(path, meta):
    jobs = []
    count = prod(meta["world_grid"])
    multiplier, offset = meta["permutation_multiplier"], meta["permutation_offset"]
    if prod(meta["slot_grid"]) != count or gcd(multiplier, count) != 1:
        raise ValueError("Перестановка слотов должна быть биекцией")
    with path.open(encoding="utf-8-sig", newline="") as stream:
        reader = csv.DictReader(stream)
        if tuple(reader.fieldnames or ()) != CSV_FIELDS:
            raise ValueError(f"{path.name} — неверный заголовок CSV")
        for index, row in enumerate(reader):
            job, bx, by, bz, sx, sy, sz, size = (int(row[key]) for key in CSV_FIELDS)
            world = tuple(origin + coord for origin, coord in zip(meta["first_brick"], xyz(index, meta["world_grid"])))
            slot = xyz((multiplier * index + offset) % count, meta["slot_grid"])
            if job != index or (bx, by, bz) != world or (sx, sy, sz) != slot or not 0 <= size <= meta["source_count"]:
                raise ValueError(f"{path.name} — неверный блок, слот или размер программы в строке {reader.line_num}")
            jobs.append(Job(world, slot, size))
    if len(jobs) != count:
        raise ValueError(f"{path.name} — нужны все {count} блоков")
    return jobs


def read_run(path, meta, jobs, require_dump=False):
    lines = path.read_text(encoding="utf-8-sig").splitlines()

    def rows(kind):
        prefix = PREFIX + kind + " "
        return [dict(field.split("=", 1) for field in line[len(prefix):].split())
                for line in lines if line.startswith(prefix)]

    def row(kind):
        items = rows(kind)
        if len(items) != 1:
            raise ValueError(f"{path.name} — ожидалась одна строка {kind}")
        return items[0]

    verdicts = [line for line in lines if line in (PREFIX + "PASS", PREFIX + "FAIL")]
    devices = {line.removeprefix("GPU: ").strip() for line in lines if line.startswith("GPU: ")}
    if (verdicts != [PREFIX + "PASS"] or len(devices) != 1 or "" in devices
            or any(line.startswith("BENCH_LIMIT") for line in lines)):
        raise ValueError(f"{path.name} — нужны проходящий прогон и одно устройство GPU")
    if row("TIMING") != {"scope": "bake_dispatch", "warmup": "excluded", "workload": "oracle_s2_1000",
                         "spacing_mm": "1", "cpu_pack_includes_bvh": "yes",
                         "device_setup_upload_readback": "outside_gpu_timestamp"}:
        raise ValueError(f"{path.name} — область измерения или сцена не совпадают")

    layout = row("LAYOUT")
    lengths = [job.instructions for job in jobs]
    texels = prod(meta["extent"])
    expected = {"source_instructions": meta["source_count"], "jobs": len(jobs), "selected_min": min(lengths),
                "selected_median": median(lengths), "selected_max": max(lengths), "selected_total": sum(lengths),
                "texels": texels, "texel_bytes": texels * 2}
    if any(Decimal(layout[k]) != value for k, value in expected.items()) or int(layout["packed_bytes"]) <= 0:
        raise ValueError(f"{path.name} — статистика компоновки не согласуется с дампом")
    if require_dump and row("DUMP") != {"jobs": str(len(jobs)), "texels": str(texels)}:
        raise ValueError(f"{path.name} — журнал Release должен относиться к выгрузке атласа")

    repeats = rows("REPEAT")
    expected_repeats = [("0", "warmup"), ("1", "measured"), ("2", "measured"), ("3", "measured")]
    if [(item["repeat"], item["phase"]) for item in repeats] != expected_repeats:
        raise ValueError(f"{path.name} — ожидались один прогрев и три измеренных повтора")
    pack = Decimal(layout["pack_cpu_ms"])
    warmup, *timings = [Decimal(item["bake_gpu_ms"]) for item in repeats]
    summary = row("SUMMARY")
    logged = tuple(Decimal(summary[key]) for key in ("min_gpu_ms", "median_gpu_ms", "max_gpu_ms"))
    errors = tuple(Decimal(summary[key]) for key in
                   ("max_selected_error_mm", "max_double_error_mm", "max_probe_error_mm"))
    if any(not value.is_finite() or value < 0 for value in (pack, warmup, *timings, *logged, *errors)):
        raise ValueError(f"{path.name} — неверное время или ошибка")
    checks = {"measured": len(timings), "selected_checks": texels, "double_checks": 1024, "probes": 32}
    if (any(int(summary[key]) != value for key, value in checks.items())
            or logged != (min(timings), median(timings), max(timings)) or not max(timings) < Decimal(summary["limit_ms"])):
        raise ValueError(f"{path.name} — итоги и отдельные измерения не согласуются")
    return Run(path.stem, devices.pop(), pack, warmup, tuple(timings), errors)


def extract_section(path, meta, jobs):
    nx, ny, nz = meta["extent"]
    if path.stat().st_size != nx * ny * nz * 2:
        raise ValueError(f"{path.name} — размер файла не совпадает с атласом")
    # Физический X меняется первым, затем Y и Z. Индексы NumPy идут в обратном порядке.
    atlas = np.fromfile(path, dtype="<i2").reshape(nz, ny, nx)
    side, pitch = meta["brick_side"], meta["brick_pitch"]
    wx, wy, wz = meta["world_grid"]
    bx0, by0, bz0 = meta["first_brick"]
    codes = np.empty((wz * pitch + 1, wx * pitch + 1), dtype="<i2")
    coverage = np.zeros(codes.shape, dtype=np.uint8)
    programs = np.full((wy, wx), -1, dtype=int)
    for job in jobs:
        bx, by, bz = job.brick
        sx, sy, sz = (slot * side for slot in job.slot)
        if bz == -1:
            programs[by - by0, bx - bx0] = job.instructions
        local_y = -by * pitch
        if not 0 <= local_y < side:
            continue
        x = (bx - bx0) * pitch
        z = (bz - bz0) * pitch
        region = np.s_[z:z + side, x:x + side]
        tile = atlas[sz:sz + side, sy + local_y, sx:sx + side]
        known = coverage[region] > 0
        if np.any(codes[region][known] != tile[known]):
            raise ValueError(f"Расходятся коды общих текселей при y=0 в блоке {job.brick}")
        codes[region] = tile
        coverage[region] += 1
    if np.any(coverage < 2) or np.any(programs < 0):
        raise ValueError("Сечение y=0 не покрыто с двух сторон или слой zbrick=-1 неполон")
    decoded = np.maximum(codes.astype(np.float64) / 32767, -1) * meta["band"]
    duplicates = int(coverage.sum()) - codes.size
    return decoded, programs, duplicates


def ru(value):
    return str(value).replace(".", ",")


def count_label(number):
    return f"{number:,}".replace(",", "\u202f")


def decimal_label(value):
    return ru(format(value.normalize(), "f"))


def timing_plot(ax, runs, series, title, units, color):
    groups = np.arange(len(runs))
    heights = [float(median(values)) for values in series]
    bars = ax.bar(groups, heights, width=0.48, color=color, zorder=2)
    if len(series[0]) > 1:
        lo = [height - float(min(values)) for height, values in zip(heights, series)]
        hi = [float(max(values)) - height for height, values in zip(heights, series)]
        ax.errorbar(groups, heights, yerr=[lo, hi], fmt="none", color="#173434", capsize=5, zorder=3)
    labels = [decimal_label(median(values)) for values in series]
    # Подписи выше максимума каждого повтора, чтобы интервалы не перекрывали текст.
    for bar, values, label in zip(bars, series, labels):
        ax.annotate(label, (bar.get_x() + bar.get_width() / 2, float(max(values))),
                    xytext=(0, 6), textcoords="offset points", ha="center", color="#173434")
    ax.set(title=title, ylabel=units, ylim=(0, max(float(max(max(values) for values in series)) * 1.24, 1e-9)),
           xticks=groups, xticklabels=[run.config for run in runs])
    ax.grid(axis="y", color="#dce7e4", linewidth=0.7)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)


def plot(section, programs, runs, meta, jobs, path):
    figure = plt.figure(figsize=(10.2, 8.3), layout="constrained", facecolor="white")
    layout = figure.add_gridspec(3, 2, height_ratios=(1.12, 2.08, 1.25))
    cut = figure.add_subplot(layout[0, :])
    middle = layout[1, :].subgridspec(1, 2, width_ratios=(1, 2.65))
    counts, selection = figure.add_subplot(middle[0, 0]), figure.add_subplot(middle[0, 1])
    cpu, gpu = figure.add_subplot(layout[2, 0]), figure.add_subplot(layout[2, 1])
    bx0, by0, bz0 = meta["first_brick"]
    wx, wy, _ = meta["world_grid"]
    step, pitch, band = meta["spacing"], meta["brick_pitch"], meta["band"]
    x0, z0 = bx0 * pitch * step, bz0 * pitch * step
    rows, columns = section.shape
    area = (x0 - step / 2, x0 + (columns - 0.5) * step, z0 - step / 2, z0 + (rows - 0.5) * step)
    image = cut.imshow(section, origin="lower", interpolation="nearest", extent=area, cmap="RdBu",
                       norm=TwoSlopeNorm(vmin=-band, vcenter=0, vmax=band), aspect="equal")
    cut.set(title="Узлы GPU-поля в плоскости y=0", xlabel="X, мм", ylabel="Z, мм")
    figure.colorbar(image, ax=cut, label="SDF, мм", ticks=[-band, -band / 2, 0, band / 2, band],
                    format="%.2f", fraction=0.048, pad=0.02)

    lengths = [job.instructions for job in jobs]
    counts.set_axis_off()
    counters = [(len(jobs), "блоков в атласе"), (meta["source_count"], "инструкций в исходном стеке"),
                (sum(lengths), "вхождений инструкций в блоки")]
    for i, (value, label) in enumerate(counters):
        y = 0.82 - 0.27 * i
        counts.text(0.07, y, count_label(value), fontsize=20, fontweight="bold", color="#173434")
        counts.text(0.07, y - 0.085, label, fontsize=9.2, color="#375a53")

    top = int(programs.max())
    cmap = plt.get_cmap("viridis", top + 1)
    area = (bx0 - 0.5, bx0 + wx - 0.5, by0 - 0.5, by0 + wy - 0.5)
    image = selection.imshow(programs, origin="lower", interpolation="nearest", extent=area, cmap=cmap,
                             norm=BoundaryNorm(np.arange(-0.5, top + 1.5), cmap.N), aspect="equal")
    selection.set(title="Длина программ на переднем слое zbrick=−1", xlabel="Мировой блок X", ylabel="Мировой блок Y")
    figure.colorbar(image, ax=selection, label="Инструкций на блок", ticks=np.arange(top + 1), fraction=0.048, pad=0.02)

    timing_plot(cpu, runs, [(run.pack_ms,) for run in runs], "CPU: BVH и упаковка", "мс", "#326c59")
    timing_plot(gpu, runs, [tuple(x * 1000 for x in run.timings_ms) for run in runs],
                "GPU: Dispatch BAKE", "мкс", "#276b91")
    figure.savefig(path, dpi=150)
    plt.close(figure)


def write_report(path, picture, runs, meta, jobs, section, duplicates):
    lengths = [job.instructions for job in jobs]
    rows = []
    for run in runs:
        timings_us = [min(run.timings_ms) * 1000, median(run.timings_ms) * 1000, max(run.timings_ms) * 1000]
        values = (run.config, run.gpu, decimal_label(run.pack_ms), decimal_label(run.warmup_ms * 1000),
                  " / ".join(decimal_label(number) for number in timings_us), " / ".join(ru(e) for e in run.errors_mm))
        rows.append("<tr>" + "".join(f"<td>{escape(value)}</td>" for value in values) + "</tr>")
    embedded = b64encode(picture.read_bytes()).decode("ascii")
    path.write_text(f"""<!doctype html>
<html lang="ru">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>S4 · BAKE механической панели S2</title>
<style>
body {{font:16px/1.55 system-ui,sans-serif; color:#193433; background:#edf4f2; margin:0}}
main {{max-width:1000px; margin:auto; padding:32px 22px 44px}} h1 {{font-size:2rem; margin:0 0 10px}}
figure {{margin:16px 0; padding:10px; background:white; border:1px solid #dce7e4}}
figure img {{display:block; width:100%}} .table {{overflow-x:auto}}
table {{width:100%; border-collapse:collapse; background:white; font-variant-numeric:tabular-nums}}
th,td {{padding:8px 10px; text-align:left; border-bottom:1px solid #dce7e4}} th {{background:#dfece9}}
footer {{margin-top:20px; font-size:.85rem; color:#3b5c59}}
</style>
<main>
<h1>BAKE механической панели S2</h1>
<p>Движок запёк исходный стек из {count_label(meta['source_count'])} операций Union/Difference в
{count_label(len(jobs))} блоках с шагом 1 мм. На блок приходилось от {min(lengths)} до {max(lengths)} инструкций
после отбора, медиана {median(lengths):g}. Всего по блокам отобрано {count_label(sum(lengths))} вхождений инструкций.</p>
<figure><img src="data:image/png;base64,{embedded}"
alt="Сечение фактического атласа, карта длины программ переднего слоя и отдельные времена CPU и GPU"></figure>
<p>Сечение y=0 содержит {count_label(section.size)} мировых узлов из дампа Release. Цвет показывает декодированные
значения R16_SNORM в узлах без интерполяции при полосе ±{ru(f'{meta["band"]:.9g}')} мм.
Сверены {count_label(duplicates)} повторных копий узлов на общих гранях.
На карте переднего слоя каждая ячейка показывает размер фактической программы одного блока.</p>
<div class="table"><table aria-label="Время и контроль ошибок по сборкам">
<thead><tr><th>Сборка</th><th>GPU</th><th>Упаковка CPU, мс</th><th>Прогрев GPU, мкс</th>
<th>GPU мин. / медиана / макс., мкс</th><th>Макс. ошибки GPU против CPU / double / трилинейной выборки, мм</th></tr></thead>
<tbody>{''.join(rows)}</tbody></table></div>
<p>В каждой сборке сверены все {count_label(prod(meta['extent']))} физических текселей по отобранным программам CPU,
1 024 узла по независимому полному double-эталону и 32 аппаратные пробы в каждом прогоне.
Коды текселей совпали во всех четырёх запеканиях. В статистику GPU вошли три измеренных повтора.</p>
<p>GPU timestamp охватывает только Dispatch BAKE. Подготовка устройства, упаковка на CPU, загрузка данных,
копирование и readback измеряются отдельно или находятся за пределами этого интервала.
На сетке 1 мм могут пропасть тонкие отверстия. Время полного кадра и приёмка G1/G3 требуют отдельных проверок.</p>
<footer>Источники <code>atlas.i16</code>, <code>atlas.json</code>, <code>programs.csv</code> и журналы сборок.</footer>
</main>
</html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path, default=DEFAULT)
    directory = parser.parse_args().directory
    try:
        meta = read_metadata(directory / "atlas.json")
        jobs = read_jobs(directory / "programs.csv", meta)
        runs = [read_run(directory / "Release.txt", meta, jobs, require_dump=True)]
        if (directory / "Debug.txt").exists():
            runs.append(read_run(directory / "Debug.txt", meta, jobs))
        section, programs, duplicates = extract_section(directory / "atlas.i16", meta, jobs)
    except (OSError, KeyError, TypeError, ValueError, InvalidOperation) as error:
        parser.exit(1, f"{error}\n")
    picture = directory / "comparison.png"
    plot(section, programs, runs, meta, jobs, picture)
    write_report(directory / "report.html", picture, runs, meta, jobs, section, duplicates)
    print(f"ORACLE_BAKE_VISUAL_PASS points={section.size} duplicate_codes={duplicates} layer_jobs={programs.size}")


if __name__ == "__main__":
    main()
