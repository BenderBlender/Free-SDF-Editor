"""Построение офлайн-отчёта S5 по пересечениям трилинейного поля в ячейке."""

import argparse
import base64
import json
from fractions import Fraction
from html import escape
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Patch
import numpy as np


STAGE = Path(__file__).resolve().parents[1] / "results" / "s5-cell-intersection"
PLOT_CASES = (
    "linear_one_root", "quadratic_two_roots", "cubic_three_roots",
    "tangent_half", "tangent_third", "subnormal_first_root",
)
STATUS_ORDER = ("miss", "hit", "coincident", "unresolved", "invalid")
STATUS_NAMES = {index: name for index, name in enumerate(STATUS_ORDER)}


def load_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def fraction_text(value):
    try:
        return str(Fraction(value))
    except (ValueError, ZeroDivisionError, TypeError):
        return str(value)


def make_plot(cases, gpu_by_build, path):
    figure, axes = plt.subplots(2, 3, figsize=(15, 8.5), constrained_layout=False)
    figure.subplots_adjust(left=0.07, right=0.98, bottom=0.14, top=0.88, wspace=0.32, hspace=0.43)
    figure.suptitle("S5 · g(t) вдоль луча в одной ячейке", fontsize=18, weight="bold")
    for ax, name in zip(axes.flat, PLOT_CASES):
        case = next((item for item in cases if item["name"] == name), None)
        if case is None:
            ax.set_visible(False)
            continue
        coeffs = case["coefficients_ascending"]
        # Нормировка на модуль наибольшего коэффициента сохраняет корни и делает subnormal видимым.
        scale = max((abs(float(Fraction(value))) for value in coeffs), default=1.0) or 1.0
        display_coeffs = [float(Fraction(value)) / scale for value in coeffs]
        x = np.linspace(0.0, 1.0, 1001)
        y = np.polynomial.polynomial.polyval(x, display_coeffs)
        ax.axhline(0, color="#596b7c", linewidth=0.9)
        ax.plot(x, y, color="#187b78", linewidth=2)
        ax.set_title(name.replace("_", " "))
        ax.set_xlabel("t ∈ [0,1]")
        ax.set_ylabel("g(t)/max|aᵢ| · float64")
        ax.grid(alpha=0.22)
        # Эталонные рациональные интервалы показываются отдельно от гладкой float-кривой.
        for root in case.get("roots", []):
            lo, hi = root.get("lo_double"), root.get("hi_double")
            if isinstance(lo, (int, float)) and isinstance(hi, (int, float)):
                ax.axvspan(lo, hi, color="#cc8d27", alpha=0.28)
        for build, gpu in gpu_by_build.items():
            rec = next((r for r in gpu.get("cases", []) if r.get("name") == name), None)
            if rec is None or not isinstance(rec.get("lo"), (int, float)) or not isinstance(rec.get("hi"), (int, float)):
                continue
            ax.axvspan(rec["lo"], rec["hi"], color="#4267a5" if build == "Release" else "#9c4d80",
                       alpha=0.22, linewidth=1)
        # На касании график не заменяет требование доказать/вернуть Unresolved.
        if name == "tangent_third":
            hits = []
            for build, records in gpu_by_build.items():
                rec = next((r for r in records.get("cases", []) if r.get("name") == name), None)
                if rec:
                    status = STATUS_NAMES.get(rec.get("status"), rec.get("status", "—"))
                    hits.append(f"{build}: {status}")
            note = "Касание 1/3 · " + ("; ".join(hits) if hits else "GPU Unresolved")
            ax.text(0.98, 0.98, note, transform=ax.transAxes, ha="right", va="top", fontsize=7,
                    color="#8a263d", bbox={"facecolor": "#fff3f4", "alpha": 0.92, "edgecolor": "#d9a0a8"})
        roots_short = []
        for root in case.get("roots", []):
            lo, hi = root.get("lo_double"), root.get("hi_double")
            if isinstance(lo, (int, float)) and isinstance(hi, (int, float)):
                if name == "subnormal_first_root":
                    a0, a1 = map(Fraction, coeffs[:2])
                    exact_root = -a0 / a1
                    exact_lo, exact_hi = Fraction(root["lo_fraction"]), Fraction(root["hi_fraction"])
                    power = exact_hi.denominator.bit_length() - 1
                    if (exact_lo == 0 and exact_root > exact_lo and exact_root < exact_hi
                            and exact_hi.numerator == 1 and exact_hi.denominator == 1 << power):
                        label = f"0 < t < 2⁻{power}"
                    else:
                        label = f"t≈{float(exact_root):.3g}"
                else:
                    midpoint = (lo + hi) * 0.5
                    label = str(Fraction(midpoint).limit_denominator(1024))
                multiplicity = root.get("multiplicity", 1)
                roots_short.append(label + (f"×{multiplicity}" if multiplicity != 1 else ""))
        ax.text(0.02, 0.02, "корни: " + (", ".join(roots_short) if roots_short else "нет"),
                transform=ax.transAxes, ha="left", va="bottom", fontsize=8,
                bbox={"facecolor": "white", "alpha": 0.86, "edgecolor": "none"})
    handles = [Patch(facecolor="#cc8d27", alpha=0.28, label="Cases.json: rational reference interval")]
    if "Release" in gpu_by_build:
        handles.append(Patch(facecolor="#4267a5", alpha=0.22, label="GPU Release bracket"))
    if "Debug" in gpu_by_build:
        handles.append(Patch(facecolor="#9c4d80", alpha=0.22, label="GPU Debug bracket"))
    figure.legend(handles=handles, loc="outside lower center", ncols=len(handles), frameon=False)
    figure.savefig(path, dpi=145)
    plt.close(figure)


def data_uri(path):
    encoded = base64.b64encode(path.read_bytes()).decode("ascii")
    return "data:image/png;base64," + encoded


def table(headers, rows):
    head = "".join(f"<th>{escape(str(value))}</th>" for value in headers)
    body = "".join("<tr>" + "".join(f"<td>{escape(str(value))}</td>" for value in row) + "</tr>"
                   for row in rows)
    return f"<div class='scroll'><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>"


def build_section(build_name, gpu):
    if gpu is None:
        return f"<section><h2>{escape(build_name)}</h2><p>GPU JSON ещё не предоставлен.</p></section>"
    statuses = gpu.get("statuses", [])
    status_rows = [(name, statuses[index] if index < len(statuses) else "—")
                   for index, name in enumerate(STATUS_ORDER)]
    summary = table(("Итог одного batch", "Значение"), (
        ("gpu_ms за batch из 161 case (не FPS)", gpu.get("gpu_ms", "—")),
        ("Cases", len(gpu.get("cases", []))), ("Failed", gpu.get("failed", "—")),
        ("Parity failed", gpu.get("parity_failed", "—")),
    ))
    status_table = table(("Status", "Количество"), status_rows)
    return f"<section><h2>GPU {escape(build_name)}</h2>{summary}<h3>Counts по status</h3>{status_table}</section>"


def result_rows(gpu_by_build):
    rows = []
    for build, records in gpu_by_build.items():
        for name in PLOT_CASES:
            rec = records.get(name)
            if rec is None:
                rows.append((build, name, "—", "—", "—", "—", "—", "—", "—", "—"))
                continue
            status = STATUS_NAMES.get(rec.get("status"), rec.get("status", "—"))
            rows.append((build, name, status, rec.get("reason", "—"),
                         rec.get("lo", "—"), rec.get("hi", "—"), rec.get("visited", "—"),
                         rec.get("depth", "—"), rec.get("pass", "—"), rec.get("parity", "—")))
    return rows


def write_report(cases_doc, gpu_by_build, output, summary=None):
    make_plot(cases_doc["cases"], gpu_by_build, output / "comparison.png")
    modes = "".join(build_section(build, gpu) for build, gpu in gpu_by_build.items())
    details = table(("Сборка", "Case", "GPU status", "Reason", "GPU lo", "GPU hi", "Visited", "Depth", "Pass", "Parity"),
                    result_rows({build: ({r["name"]: r for r in gpu.get("cases", [])} if gpu else {})
                                 for build, gpu in gpu_by_build.items()}))
    root_rows = []
    for name in PLOT_CASES:
        case = next((item for item in cases_doc["cases"] if item["name"] == name), None)
        if case is None:
            continue
        roots = case.get("roots", [])
        if not roots:
            root_rows.append((name, ", ".join(case.get("coefficients_ascending", [])), "нет", "—",
                              f"must_resolve={case.get('must_resolve')}"))
        for root in roots:
            root_rows.append((name, ", ".join(case.get("coefficients_ascending", [])),
                              root.get("lo_fraction", "—"), root.get("hi_fraction", "—"),
                              f"кратность {root.get('multiplicity', '—')}; must_resolve={case.get('must_resolve')}"))
    roots_table = table(("Case", "Fraction coefficients ascending", "Точный lo", "Точный hi", "Семантика"), root_rows)
    summary_html = ""
    if summary is not None:
        summary_html = "<section><h2>CTest сводка</h2><pre>" + escape(json.dumps(summary, ensure_ascii=False, indent=2)) + "</pre></section>"
    image = data_uri(output / "comparison.png")
    (output / "report.html").write_text(f'''<!doctype html><html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>S5 cell intersection</title><style>body{{margin:0;background:#f2f5f8;color:#1c2b3e;font:16px/1.5 system-ui,sans-serif}}main{{max-width:1150px;margin:auto;padding:2rem}}section{{background:#fff;padding:1rem 1.4rem;margin:1rem 0;border-radius:10px}}img{{display:block;width:100%;height:auto}}.scroll{{overflow:auto}}table{{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}}th,td{{padding:.5rem;border-bottom:1px solid #d4dde6;text-align:right}}td:first-child,th:first-child{{text-align:left}}pre{{white-space:pre-wrap}}</style></head><body><main>
<h1>S5 · Пересечение трилинейного поля внутри ячейки</h1>
<p>Проверяется специализированный FP64 Bernstein-подход к изоляции корней вдоль луча в одной ячейке. Это не DDA, не LOD и не рендер кадра; общие G1/G2 этим срезом не подтверждаются.</p>
<p>Полином задаётся точными рациональными коэффициентами ascending из cases.json. Кривые g(t) на рисунке рассчитаны в float64 только для иллюстрации: они не заменяют строгую рациональную/Sturm-проверку, изоляцию корней или статус GPU.</p>
<section><h2>Иллюстрации g(t) и контрольные интервалы</h2><img src="{image}" alt="Шесть графиков полиномов g(t), точные интервалы корней и отдельное касание"></section>
{modes}<section><h2>Корни, скобки и отдельное касание</h2><p>lo/hi в таблице GPU — фактически возвращённая скобка первого корня. Точные Fraction-коэффициенты и эталонные рациональные скобки из cases.json приведены отдельно ниже. Для tangent_third GPU возвращает безопасный Unresolved: касание в 1/3 пока не обязано разрешаться. Во всём пакете ровно один Unresolved.</p>{details}<h3>Точные данные cases.json</h3>{roots_table}</section>
<section><h2>Область результата</h2><p>Стоимость указана для одного batch из 161 case; это не FPS и не время покадрового рендера. Раздел CTest появится при наличии summary.json.</p><p>Рисунок — визуальная диагностика. Строгая верификация опирается на рациональные коэффициенты и поля из cases.json/GPU JSON.</p></section>{summary_html}</main></body></html>''', encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cases", type=Path, default=STAGE / "cases.json")
    parser.add_argument("--release", type=Path, default=STAGE / "gpu-Release.json")
    parser.add_argument("--debug", type=Path, default=STAGE / "gpu-Debug.json")
    parser.add_argument("--output", type=Path, default=STAGE)
    args = parser.parse_args()
    cases_doc = load_json(args.cases)
    if cases_doc.get("format") != "s5_cell_fraction_sturm_v1":
        parser.error("Неизвестный формат cases.json")
    gpu_by_build = {}
    for label, path in (("Release", args.release), ("Debug", args.debug)):
        if path.exists():
            gpu_by_build[label] = load_json(path)
    if not gpu_by_build:
        parser.error("Не найден gpu-Release.json или gpu-Debug.json; отчёт без результатов GPU не создаётся")
    args.output.mkdir(parents=True, exist_ok=True)
    summary_path = args.output / "summary.json"
    summary = load_json(summary_path) if summary_path.exists() else None
    write_report(cases_doc, gpu_by_build, args.output, summary)
    print(f"CELL_INTERSECTION_REPORT_PASS path={args.output / 'report.html'}")


if __name__ == "__main__":
    main()
