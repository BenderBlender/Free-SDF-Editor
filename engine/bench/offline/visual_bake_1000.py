"""Строит автономный HTML-отчёт по проверенным журналам BAKE 1000."""

import argparse
from base64 import b64encode
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
from html import escape
from pathlib import Path
from statistics import median

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt


PREFIX = "S4_BAKE_1000_"
DEFAULT_DIR = Path(__file__).resolve().parents[1] / "results" / "s4-bake-1000"


@dataclass(frozen=True)
class Run:
    config: str
    gpu: str
    layout: dict
    summary: dict
    warmup: Decimal
    timings: tuple[Decimal, ...]


def read_run(path):
    lines = path.read_text(encoding="utf-8-sig").splitlines()

    def rows(kind):
        prefix = PREFIX + kind + " "
        return [dict(field.split("=", 1) for field in line[len(prefix):].split())
                for line in lines if line.startswith(prefix)]

    def row(kind):
        matches = rows(kind)
        if len(matches) != 1:
            raise ValueError(f"Ожидалась одна строка {kind}")
        return matches[0]

    verdicts = [line for line in lines if line in (PREFIX + "PASS", PREFIX + "FAIL")]
    if verdicts != [PREFIX + "PASS"] or any(line.startswith("BENCH_LIMIT") for line in lines):
        raise ValueError("Журнал не подтверждает PASS")

    devices = {line.removeprefix("GPU: ").strip() for line in lines if line.startswith("GPU: ")}
    if len(devices) != 1 or "" in devices:
        raise ValueError("Ожидалось одно устройство GPU")

    scope = row("TIMING")
    if scope != {"scope": "bake_dispatch", "warmup": "excluded",
                 "full_device_setup": "outside_gpu_timestamp", "workload": "isolated_boxes"}:
        raise ValueError("Не совпадают область измерения или сцена")

    layout = row("LAYOUT")
    expected = {"jobs": 1000, "source_edits": 1000, "source_instructions": 1000,
                "selected_min": 1, "selected_max": 1, "selected_total": 1000,
                "texels": 512_000, "texel_bytes": 1_024_000}
    if any(int(layout[key]) != value for key, value in expected.items()) or int(layout["packed_bytes"]) <= 0:
        raise ValueError("Не совпадают блоки, тексели или отбор инструкций")

    repeats = rows("REPEAT")
    sequence = [(int(r["repeat"]), r["phase"]) for r in repeats]
    if sequence != [(0, "warmup")] + [(r, "measured") for r in range(1, 8)]:
        raise ValueError("Ожидались один прогрев и семь измеренных повторов по порядку")
    warmup, *timings = [Decimal(r["bake_gpu_ms"]) for r in repeats]

    summary = row("SUMMARY")
    values = [Decimal(summary[key]) for key in ("min_gpu_ms", "median_gpu_ms", "max_gpu_ms")]
    limit = Decimal(summary["limit_ms"])
    errors = [Decimal(summary[key]) for key in ("max_texel_error_mm", "max_probe_error_mm")]
    if any(not v.is_finite() or v < 0 for v in (warmup, *timings, *values, *errors, limit)):
        raise ValueError("Ожидались конечные неотрицательные времена и ошибки")
    if (int(summary["measured"]) != len(timings) or int(summary["probes"]) != 32
            or values != [min(timings), median(timings), max(timings)] or max(timings) >= limit):
        raise ValueError("Итоговые времена, число проб или порог не согласованы с измерениями")
    return Run(path.stem, devices.pop(), layout, summary, warmup, tuple(timings))


def format_us(milliseconds):
    return format((milliseconds * 1000).normalize(), "f").replace(".", ",")


def plot(runs, path):
    figure, grid = plt.subplots(len(runs), 1, figsize=(9.4, 2.8 * len(runs)), squeeze=False,
                                sharey=True, layout="constrained", facecolor="white")
    ymax = float(max(max(run.timings) for run in runs) * 1000)
    for run, ax in zip(runs, grid[:, 0]):
        us = [float(value * 1000) for value in run.timings]
        bars = ax.bar(range(1, 8), us, width=0.58, color="#136a65")
        ax.bar_label(bars, labels=[format_us(value) for value in run.timings], padding=4, color="#173435")
        ax.set(title=run.config, ylabel="GPU-время, мкс", xlabel="Измеренный повтор", xticks=range(1, 8),
               ylim=(0, max(ymax * 1.24, 1)))
        ax.grid(axis="y", color="#dce5e5", linewidth=0.65)
        ax.set_axisbelow(True)
        for side in ("top", "right"):
            ax.spines[side].set_visible(False)
    figure.savefig(path, dpi=155)
    plt.close(figure)


def format_int(raw):
    return f"{int(raw):,}".replace(",", "\u202f")


def table_rows(runs):
    for run in runs:
        fields = [run.config, run.gpu, format_us(run.warmup)]
        fields.extend(format_us(Decimal(run.summary[field]))
                      for field in ("min_gpu_ms", "median_gpu_ms", "max_gpu_ms"))
        fields.extend(run.summary[field].replace(".", ",")
                      for field in ("max_texel_error_mm", "max_probe_error_mm"))
        yield "<tr>" + "".join(f"<td>{escape(data)}</td>" for data in fields) + "</tr>"


def write_report(runs, image, path):
    layout = runs[0].layout
    pack_sizes = ", ".join(f"{escape(run.config)} — {format_int(run.layout['packed_bytes'])} байт" for run in runs)
    data = b64encode(image.read_bytes()).decode("ascii")
    rows = "\n".join(table_rows(runs))
    path.write_text(f"""<!doctype html>
<html lang="ru">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>S4 · BAKE {format_int(layout['jobs'])} блоков</title>
<style>
body {{font: 16px/1.55 system-ui, sans-serif; color:#173435; background:#eff5f4; margin:0}}
main {{max-width:960px; margin:auto; padding:36px 24px 48px}}
h1 {{font-size:2rem; margin:0 0 8px}} p {{margin:12px 0}} strong {{color:#0d5f50}}
figure {{margin:20px 0 12px; background:white; border:1px solid #dce5e5; padding:12px}}
img {{display:block; width:100%}} .table {{overflow-x:auto}}
table {{width:100%; border-collapse:collapse; background:white; font-variant-numeric:tabular-nums}}
th, td {{padding:8px 10px; text-align:left; border-bottom:1px solid #dce5e5}}
th {{background:#dcebe7; font-size:.83rem}}
</style>
<main>
<h1>BAKE {format_int(layout['jobs'])} блоков</h1>
<p><strong>PASS.</strong> {format_int(layout['source_edits'])} пространственно разнесённых боксов, один на мировой блок.
После отбора в каждой программе блока осталась одна инструкция из общего стека
из {format_int(layout['source_instructions'])} инструкций.</p>
<figure><img src="data:image/png;base64,{data}"
alt="GPU-время семи измеренных повторов BAKE в микросекундах для каждой сборки"></figure>
<div class="table"><table aria-label="GPU-время и максимумы ошибок">
<thead><tr><th>Сборка</th><th>GPU</th><th>Прогрев, мкс</th><th>Мин., мкс</th><th>Медиана, мкс</th>
<th>Макс., мкс</th><th>Ошибка текселя, мм</th><th>Ошибка пробы, мм</th></tr></thead>
<tbody>{rows}</tbody>
</table></div>
<p>В каждой сборке все восемь запеканий дали побитово одинаковые {format_int(layout['texels'])} текселей
R16_SNORM ({format_int(layout['texel_bytes'])} байт). Аналитический эталон проверяет каждый тексель.
В каждом запуске {int(runs[0].summary['probes'])} аппаратные пробы сравнивались с трилинейной интерполяцией
декодированных текселей. Таблица показывает максимумы абсолютных ошибок. Размер упакованных данных: {pack_sizes}.</p>
<p>GPU timestamp охватывает только Dispatch BAKE. Прогрев исключён из статистики. Упаковка CPU,
создание устройства и ресурсов, копирование и readback находятся за пределами измерения.
Полный кадр и приёмка mechanic_1k/G3 требуют отдельных испытаний.</p>
</main>
</html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("directory", nargs="?", type=Path, default=DEFAULT_DIR,
                        help="Каталог с Release.txt и необязательным Debug.txt")
    directory = parser.parse_args().directory
    logs = [directory / "Release.txt"]
    if (directory / "Debug.txt").exists():
        logs.append(directory / "Debug.txt")
    runs = []
    for log in logs:
        try:
            runs.append(read_run(log))
        except (OSError, KeyError, ValueError, InvalidOperation) as error:
            parser.exit(1, f"{log}: {error}\n")
    image = directory / "timing.png"
    plot(runs, image)
    write_report(runs, image, directory / "report.html")


if __name__ == "__main__":
    main()
