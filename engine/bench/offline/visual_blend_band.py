"""Строит отчёт об ошибке SDF на плоскости фаски по журналам запуска."""

import argparse
from base64 import b64encode
from dataclasses import dataclass
from decimal import Decimal, InvalidOperation
from html import escape
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.ticker import FuncFormatter


PROJECT = Path(__file__).resolve().parents[3]
RESULTS = PROJECT / "engine" / "bench" / "results" / "s4-blend-band"
BEFORE = PROJECT / ".work" / "continuation" / "chamfer-band-before.txt"
STEPS = tuple(map(Decimal, ("1", "0.5", "0.25")))


@dataclass(frozen=True)
class Probe:
    band: Decimal
    expected: Decimal
    actual: Decimal

    @property
    def error(self):
        return abs(self.actual - self.expected)


def fields(line):
    return dict(field.split("=", 1) for field in line.split()[1:])


def read_probes(path, verdict):
    probes = {}
    for line in path.read_text(encoding="utf-8-sig").splitlines():
        if not line.startswith("CHAMFER_BAND_"):
            continue
        if line.split()[0] != f"CHAMFER_BAND_{verdict}":
            raise ValueError(f"{path.name} — ожидался {verdict}")
        row = fields(line)
        step, band, expected, actual = (Decimal(row[k]) for k in
                                         ("spacing_mm", "band_mm", "expected_mm", "actual_mm"))
        if any(not value.is_finite() for value in (step, band, expected, actual)):
            raise ValueError(f"{path.name} — ожидались конечные значения")
        if step not in STEPS or step in probes or band <= 0 or expected != 0:
            raise ValueError(f"{path.name} — неверный шаг, полоса или эталон")
        if (actual == expected) != (verdict == "PASS"):
            raise ValueError(f"{path.name} — результат расходится с вердиктом {verdict}")
        probes[step] = Probe(band, expected, actual)
    if probes.keys() != set(STEPS):
        raise ValueError(f"{path.name} — нужны три шага h")
    return probes


def read_gpu(path):
    lines = path.read_text(encoding="utf-8-sig").splitlines()
    devices = {line.removeprefix("GPU: ") for line in lines if line.startswith("GPU: ")}
    summary = [fields(line) for line in lines if line.startswith("BRICK_BAKE_GPU_PASS ")]
    cases = [fields(line) for line in lines if line.startswith("BRICK_BAKE_GPU_CASE ")]
    if len(devices) != 1 or len(summary) != 1 or not cases or any(line.startswith("BENCH_LIMIT") for line in lines):
        raise ValueError(f"{path.name} — нужны один итог PASS и одно устройство GPU")
    total = summary[0]
    if int(total["cases"]) != len(cases) or len({case["case"] for case in cases}) != len(cases):
        raise ValueError(f"{path.name} — не совпадает число сцен")
    counts = ("samples", "full_primitives", "selected_primitives", "culled_primitives", "bit_mismatches")
    if any(sum(int(case[k]) for case in cases) != int(total[k]) for k in counts):
        raise ValueError(f"{path.name} — итоговые счётчики расходятся со строками сцен")
    for case in cases:
        if any(int(case[k]) != 0 for k in ("bit_mismatches", "nonfinite_samples", "cpu_gpu_errors")):
            raise ValueError(f"{path.name} — расхождение GPU в {case['case']}")
    errors = [Decimal(case["max_cpu_gpu_error_mm"]) for case in cases]
    if any(not value.is_finite() or value < 0 for value in errors):
        raise ValueError(f"{path.name} — неверные ошибки CPU/GPU")
    if max(errors) != Decimal(total["max_cpu_gpu_error_mm"]):
        raise ValueError(f"{path.name} — не совпадает максимум ошибки CPU/GPU")
    return devices.pop(), cases, total


def ru(value):
    return str(value).replace(".", ",")


def plot(before, after, path):
    figure, ax = plt.subplots(figsize=(8.2, 3.25), layout="constrained", facecolor="white")
    old = [before[h].error for h in STEPS]
    new = [after[h].error for h in STEPS]
    x = range(len(STEPS))
    bars = ax.bar(x, [float(v) for v in old], width=0.38, color="#b65d2b", label="До исправления", zorder=3)
    ax.bar_label(bars, labels=[ru(f"{v:.6f}") for v in old], padding=5, color="#713817")
    ax.scatter(x, [float(v) for v in new], s=63, color="#16756d", edgecolor="white", linewidth=0.8,
               label="После исправления", zorder=4)
    ax.axhline(0, color="#708582", linewidth=0.8, zorder=2)
    top = float(max(old))
    ax.set(ylabel="Абсолютная ошибка SDF, мм", xlabel="Шаг сетки h, мм",
           xticks=list(x), xticklabels=[ru(h) for h in STEPS], ylim=(-top * 0.07, top * 1.37))
    ax.yaxis.set_major_formatter(FuncFormatter(lambda y, _: ru(f"{y:g}")))
    ax.grid(axis="y", color="#dce7e4", linewidth=0.65)
    ax.set_axisbelow(True)
    for side in ("top", "right"):
        ax.spines[side].set_visible(False)
    ax.legend(loc="upper left", frameon=False)
    figure.savefig(path, dpi=155)
    plt.close(figure)


def write_report(path, image, before, after, device, cases, total):
    data = b64encode(image.read_bytes()).decode("ascii")
    table = "\n".join(
        "<tr>" + "".join(f"<td>{ru(value)}</td>" for value in
                           (h, before[h].band, before[h].expected, before[h].actual, after[h].actual)) + "</tr>"
        for h in STEPS
    )
    full_count = sum(int(case["full_instructions"]) for case in cases)
    selected_count = sum(int(case["selected_instructions"]) for case in cases)
    point_count = f"{int(total['samples']):,}".replace(",", "\u202f")
    path.write_text(f"""<!doctype html>
<html lang="ru">
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>S4 · Рабочая полоса сопряжений</title>
<style>
body {{font:16px/1.55 system-ui,sans-serif; color:#183131; background:#eef4f3; margin:0}}
main {{max-width:850px; margin:auto; padding:32px 22px 44px}}
h1 {{font-size:2rem; margin:0 0 10px}} h2 {{font-size:1.2rem; margin:26px 0 6px}} p {{margin:10px 0}}
figure {{margin:18px 0 12px; padding:9px; background:white; border:1px solid #dce7e4}}
img {{display:block; width:100%}} .table {{overflow-x:auto}}
table {{width:100%; border-collapse:collapse; background:white; font-variant-numeric:tabular-nums}}
th,td {{padding:8px 11px; text-align:left; border-bottom:1px solid #dce7e4}}
th {{background:#dfece9}} footer {{margin-top:20px; font-size:.85rem; color:#3e5b59}}
</style>
<main>
<h1>Полоса хранения и плоская фаска</h1>
<p>Тест пересекает две пластины с плоской фаской шириной 0,875 мм.
Контрольная точка (0, 0, −2,5) мм лежит на плоском участке поверхности за пределами фаски,
где эталон SDF равен нулю. Раньше промежуточный зажим менял результат при всех трёх шагах h.
Рабочая полоса W сохраняет запас расстояния для сопряжений. После вычисления поле зажимается
в полосу хранения B. На всех трёх шагах контрольная точка теперь даёт ноль.</p>
<figure><img src="data:image/png;base64,{data}"
alt="Абсолютная ошибка на точной плоскости в тесте фаски; после исправления ноль при каждом из трёх шагов"></figure>
<div class="table"><table aria-label="Значения SDF в контрольной точке">
<thead><tr><th>Шаг h, мм</th><th>Полоса B, мм</th><th>Эталон, мм</th><th>До, мм</th><th>После, мм</th></tr></thead>
<tbody>{table}</tbody></table></div>
<h2>Отбор инструкций на GPU</h2>
<p>В отдельном прогоне Release на {escape(device)} полная и отобранная программы дали одинаковые биты
во всех {point_count} точках трёх сцен. В сумме тесты отобрали {selected_count} из {full_count}
инструкций и {int(total['selected_primitives'])} из {int(total['full_primitives'])} примитивов.
Максимальная разница GPU и CPU в этих сценах составила {ru(Decimal(total['max_cpu_gpu_error_mm']))} мм.</p>
<p>На длинных историях с несколькими сопряжениями рост W может расширить выборку кандидатов.
Приёмка G1 остаётся открытой. Интерполяция у силуэтов и в тонких прорезях проверяется отдельно.</p>
<footer>Журналы <code>chamfer-band-before.txt</code>, <code>chamfer-after.txt</code> и <code>gpu-Release.txt</code>.</footer>
</main>
</html>
""", encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--before", type=Path, default=BEFORE)
    parser.add_argument("--results", type=Path, default=RESULTS)
    args = parser.parse_args()
    try:
        before = read_probes(args.before, "FAIL")
        after = read_probes(args.results / "chamfer-after.txt", "PASS")
        if any(before[h].band != after[h].band for h in STEPS):
            raise ValueError("Полосы хранения до и после различаются")
        device, cases, total = read_gpu(args.results / "gpu-Release.txt")
    except (OSError, KeyError, InvalidOperation, ValueError) as error:
        parser.exit(1, f"{error}\n")
    image = args.results / "comparison.png"
    plot(before, after, image)
    write_report(args.results / "report.html", image, before, after, device, cases, total)


if __name__ == "__main__":
    main()
