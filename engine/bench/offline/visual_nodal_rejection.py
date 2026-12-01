"""Отчёт об измеренном выигрыше strict same-sign nodal rejection."""

import argparse
import base64
import json
import statistics
from html import escape
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np


STAGE = Path(__file__).resolve().parents[1] / "results" / "s5-nodal-rejection"
RUNS = range(1, 4)
STATUS_NAMES = {0: "Miss", 1: "Hit", 2: "Coincident", 3: "Unresolved", 4: "Invalid"}


def read_json(path):
    return json.loads(path.read_text(encoding="utf-8-sig"))


def load_group(stage, group):
    records = []
    for index in RUNS:
        directory = stage / f"{group}-{index}"
        traversal = read_json(directory / "traversal.json")
        visual = read_json(directory / "visual.json")
        if len(traversal.get("cases", [])) != 1178:
            raise ValueError(f"{directory}: expected 1178 traversal cases")
        if traversal.get("failed") != 0 or traversal.get("parity_failed") != 0:
            raise ValueError(f"{directory}: traversal failure or parity mismatch")
        views = visual.get("views", [])
        if len(views) != 4 or any(len(v.get("rays", [])) != visual["width"] * visual["height"] for v in views):
            raise ValueError(f"{directory}: visual data must contain four complete row-major views")
        if visual.get("width") != 64 or visual.get("height") != 64:
            raise ValueError(f"{directory}: expected four 64x64 visual ray maps")
        if visual.get("parity_failed") != 0 or visual.get("unresolved") != 0 or visual.get("invalid") != 0:
            raise ValueError(f"{directory}: visual ray parity/status gate failed")
        records.append({"index": index, "traversal": traversal, "visual": visual})
    return records


def median_metric(records, section, key):
    return statistics.median(record[section][key] for record in records)


def fmt(value):
    return f"{value:.8g}"


def draw_chart(baseline, candidate, output):
    metrics = ("traversal", "visual")
    base_values = [median_metric(baseline, section, "gpu_ms") for section in metrics]
    candidate_values = [median_metric(candidate, section, "gpu_ms") for section in metrics]
    fig, axes = plt.subplots(1, 2, figsize=(11.5, 4.6), constrained_layout=False)
    fig.subplots_adjust(left=0.08, right=0.98, bottom=0.19, top=0.82, wspace=0.32)
    fig.suptitle("Nodal rejection · медиана трёх GPU запусков", fontsize=17, weight="bold")
    colors = ("#8394a8", "#167e75")
    positions = np.arange(2)
    width = 0.34
    for offset, label, values, color in ((-width / 2, "До оптимизации", base_values, colors[0]),
                                         (width / 2, "После оптимизации", candidate_values, colors[1])):
        bars = axes[0].bar(positions + offset, values, width, label=label, color=color)
        axes[0].bar_label(bars, fmt="%.4g", padding=3)
    axes[0].set_xticks(positions, ["Traversal batch\n1178 случаев", "4 visual кадра\n16384 луча"])
    axes[0].set_ylabel("Время GPU, мс")
    axes[0].set_title("Время измеренных серий")
    axes[0].grid(axis="y", alpha=0.24)
    axes[0].set_axisbelow(True)
    axes[0].legend(frameon=False)
    reductions = [(before - after) / before * 100 for before, after in zip(base_values, candidate_values)]
    bars = axes[1].bar(["Traversal batch", "4 visual кадра"], reductions, color="#bd7838")
    axes[1].bar_label(bars, fmt="%.2f%%", padding=3)
    axes[1].set_ylim(0, max(reductions) * 1.25 if reductions else 1)
    axes[1].set_ylabel("Снижение медианного времени, %")
    axes[1].set_title("Относительное изменение")
    axes[1].grid(axis="y", alpha=0.24)
    axes[1].set_axisbelow(True)
    fig.savefig(output, dpi=150, facecolor="white")
    plt.close(fig)


def table(headers, rows):
    head = "".join(f"<th>{escape(str(item))}</th>" for item in headers)
    body = "".join("<tr>" + "".join(f"<td>{escape(str(item))}</td>" for item in row) + "</tr>" for row in rows)
    return f"<div class='scroll'><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>"


def group_rows(label, records):
    traversal = [record["traversal"] for record in records]
    visual = [record["visual"] for record in records]
    statuses = traversal[0].get("statuses", [])
    rows = [
        (label, "Traversal GPU time, ms", fmt(median_metric(records, "traversal", "gpu_ms")),
         fmt(min(r["gpu_ms"] for r in traversal)), fmt(max(r["gpu_ms"] for r in traversal))),
        (label, "Четыре visual frames, ms", fmt(median_metric(records, "visual", "gpu_ms")),
         fmt(min(r["gpu_ms"] for r in visual)), fmt(max(r["gpu_ms"] for r in visual))),
        (label, "Traversal cases / failed / parity_failed",
         f"{len(traversal[0].get('cases', []))} / {traversal[0].get('failed')} / {traversal[0].get('parity_failed')}", "—", "—"),
        (label, "Traversal statuses [Miss, Hit, Coincident, Unresolved, Invalid]", statuses, "—", "—"),
        (label, "Visual rays / cells / unresolved / invalid / parity_failed",
         f"{sum(len(v['rays']) for v in visual[0]['views'])} / {visual[0].get('cells')} / "
         f"{visual[0].get('unresolved')} / {visual[0].get('invalid')} / {visual[0].get('parity_failed')}", "—", "—"),
    ]
    return rows


def render(stage, output, baseline, candidate, comparison_doc, summary, packet, cell_checks, source_hashes):
    image_path = output / "comparison.png"
    draw_chart(baseline, candidate, image_path)
    image = "data:image/png;base64," + base64.b64encode(image_path.read_bytes()).decode("ascii")
    baseline_traversal = comparison_doc["medians"]["traversal"]["baseline_ms"]
    candidate_traversal = comparison_doc["medians"]["traversal"]["candidate_ms"]
    baseline_visual = comparison_doc["medians"]["visual"]["baseline_ms"]
    candidate_visual = comparison_doc["medians"]["visual"]["candidate_ms"]
    traversal_reduction = comparison_doc["medians"]["traversal"]["time_reduction_percent"]
    visual_reduction = comparison_doc["medians"]["visual"]["time_reduction_percent"]
    metric_rows = group_rows("Baseline", baseline) + group_rows("Candidate", candidate)
    validation = []
    for group, records in (("Baseline", baseline), ("Candidate", candidate)):
        for record in records:
            validation.append((group, record["index"], record["traversal"]["gpu_ms"],
                               record["visual"]["gpu_ms"], record["traversal"]["failed"],
                               record["traversal"]["parity_failed"], record["visual"]["parity_failed"]))
    packet_html = ""
    if packet is not None:
        packet_html = "<section><h2>Сравнение source-cell packet</h2>" + table(("Поле", "Значение"), [
            ("Cases", packet.get("cases", "—")), ("Packet bytes", packet.get("packet_bytes", "—")),
            ("Mismatches", len(packet.get("mismatches", []))), ("Comparison pass", packet.get("pass", "—")),
            ("Zero sign preserved", packet.get("zero_sign_preserved", "—")),
            ("Baseline packet SHA-256", packet.get("baseline_packet_sha256", "—")),
            ("Candidate packet SHA-256", packet.get("candidate_packet_sha256", "—")),
        ]) + "</section>"
    parity_rows = []
    for repeat in comparison_doc.get("repeats", []):
        raw = repeat.get("raw_files", {})
        parity_rows.append((repeat.get("repeat", "—"),
                            f"{repeat.get('traversal', {}).get('rows', '—')} / {repeat.get('traversal', {}).get('mismatches', '—')}",
                            f"{repeat.get('visual', {}).get('rows', '—')} / {repeat.get('visual', {}).get('mismatches', '—')}",
                            "; ".join(f"{name}: {item.get('bytes', '—')} B · {item.get('sha256', '—')}"
                                      for name, item in raw.items())))
    parity_html = "<section><h2>Сверка сохранённых выходных данных</h2><p>Сравнение использует только сохранённые JSON и raw-file fingerprints; baseline-файлы не изменяются.</p>" + table(
        ("Повтор", "Traversal rows / mismatches", "Visual rows / mismatches", "Неизменяемые raw-файлы"),
        parity_rows) + f"<p>Overall comparison: pass={escape(str(comparison_doc.get('pass')))}; zero_sign_preserved={escape(str(comparison_doc.get('zero_sign_preserved')))}.</p></section>"
    cell_rows = []
    for build, cell in cell_checks.items():
        cell_rows.append((build, cell.get("rows", len(cell.get("cases", []))), cell.get("mismatches", "—"),
                          cell.get("gpu_ms", "—"), cell.get("statuses", "—")))
    cell_html = "<section><h2>Отдельный cell intersection check</h2>" + table(
        ("Сборка", "Cases", "Mismatches", "Batch GPU, ms", "Statuses [Miss, Hit, Coincident, Unresolved, Invalid]"), cell_rows) + "</section>"
    check_rows = []
    for build, record in summary.get("ctest", {}).items():
        total = record.get("passed", 0) + record.get("failed", 0)
        check_rows.append(("CTest " + build, f"{record.get('passed', '—')}/{total}", f"{record.get('failed', '—')} failed"))
    cpu = summary.get("cell_cpu", {})
    check_rows.append(("CPU cell tests", f"{cpu.get('cases', '—')} cases / {cpu.get('assertions', '—')} assertions", cpu.get("result", "—")))
    offline = summary.get("offline_verification", {})
    offline_pass = bool(offline) and all(x.get("result") == "ATLAS_OFFLINE_VERIFICATION_PASS" for x in offline.values())
    check_rows.append(("Offline Fraction verification", "candidate-1..3 + Debug", "PASS" if offline_pass else "NOT PASS"))
    summary_html = "<section><h2>Итоговые Release/Debug проверки</h2>" + table(("Проверка", "Объём", "Результат"), check_rows) + "</section>"
    reviews = summary.get("reviews", [])
    if reviews:
        summary_html += "<section><h2>Ссылки на review</h2><ul>" + "".join(
            f"<li>{escape(str(item))}</li>" for item in reviews) + "</ul></section>"
    eligibility = summary["eligible_cells"] / summary["visited_cells"] * 100
    (output / "report.html").write_text(f'''<!doctype html><html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>S5 nodal rejection · измеренное сравнение</title><style>body{{margin:0;background:#f2f5f8;color:#1c2b3e;font:16px/1.55 system-ui,sans-serif}}main{{max-width:1180px;margin:auto;padding:2rem}}section{{background:#fff;padding:1rem 1.4rem;margin:1rem 0;border-radius:10px}}img{{display:block;width:100%;height:auto}}.scroll{{overflow:auto}}table{{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}}th,td{{padding:.5rem .6rem;border-bottom:1px solid #d4dde6;text-align:right}}td:first-child,td:nth-child(2),th:first-child,th:nth-child(2){{text-align:left}}pre{{white-space:pre-wrap;overflow:auto;background:#f5f7fa;padding:1rem}}</style></head><body><main>
<h1>S5 · Nodal rejection: измеренный выигрыш</h1>
<p>Candidate использует строгий same-sign тест по восьми узлам и пропускает FP64 вычисление клетки только в eligible случаях. Доля eligible: {eligibility:.2f}%; это доля случаев, не процент ускорения. Результаты baseline/candidate сверены по сохранённым полям; их совпадение не означает, что этот proof path уже стал целевым renderer.</p>
<section><h2>Медиана трёх GPU запусков</h2><p>Две отдельные пары измерений: traversal batch на reference corpus и сумма четырёх небольших visual reference frames. Ни одно значение не является FPS.</p><img src="{image}" alt="GPU время baseline и candidate для traversal batch и четырёх visual frames"></section>
<section><h2>Измеренные метрики</h2>{table(("Серия", "Метрика", "Медиана", "Минимум", "Максимум"), metric_rows)}
<p>Traversal median: {fmt(baseline_traversal)} → {fmt(candidate_traversal)} ms ({traversal_reduction:.2f}% меньше). Четыре visual frames: {fmt(baseline_visual)} → {fmt(candidate_visual)} ms ({visual_reduction:.2f}% меньше).</p></section>
<section><h2>Повторы</h2>{table(("Серия", "Повтор", "Traversal, ms", "Visual frames, ms", "Failed", "Parity failed", "Visual parity failed"), validation)}</section>
{parity_html}{packet_html}{cell_html}<section><h2>Зафиксированные source SHA-256</h2>{table(("Путь", "SHA-256"), sorted(source_hashes.items()))}</section>
<section><h2>Интерпретация и границы среза</h2><p>1178 reference traversal cases дают проверку по фиксированному корпусу. Равенство source-cell packet и совпадение выходов подтверждают этот ограниченный путь. Срез не равен целевому renderer: произвольная камера и production float путь остаются следующей работой. Он не доказывает G2 и не измеряет full-frame renderer.</p><p>Сравнение baseline/candidate использует только файлы повторов; baseline входы читаются без изменения.</p></section>
{summary_html}</main></body></html>''', encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", type=Path, default=STAGE)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    stage = args.stage
    summary_path = stage / "summary.json"
    if not summary_path.exists():
        parser.error("Итоговый summary.json ещё не готов; отчёт публикуется после финальных Release/Debug checks")
    baseline = load_group(stage, "baseline")
    candidate = load_group(stage, "candidate")
    summary = read_json(summary_path)
    for build in ("Release", "Debug"):
        check = summary.get("ctest", {}).get(build, {})
        total = check.get("passed", 0) + check.get("failed", 0)
        if total == 0 or check.get("failed") != 0 or check.get("passed") != total:
            parser.error(f"Final summary lacks a full passing {build} CTest result")
    if summary.get("cell_cpu", {}).get("result") != "PASS":
        parser.error("CPU cell test summary is not PASS")
    offline = summary.get("offline_verification", {})
    if not offline or any(record.get("result") != "ATLAS_OFFLINE_VERIFICATION_PASS" for record in offline.values()):
        parser.error("Fraction offline verification is not fully PASS")
    comparison_path = stage / "comparison.json"
    if not comparison_path.exists():
        parser.error("comparison.json с повторами, parity и медианами отсутствует")
    comparison_doc = read_json(comparison_path)
    if comparison_doc.get("pass") is not True:
        parser.error("comparison.json не подтверждает совпадение измеренных выходов")
    packet = read_json(stage / "cell-packet-comparison.json") if (stage / "cell-packet-comparison.json").exists() else None
    cell_checks = {build: read_json(stage / f"cell-{build}.json") for build in ("Release", "Debug")
                   if (stage / f"cell-{build}.json").exists()}
    for build, result in cell_checks.items():
        rows = result.get("rows", len(result.get("cases", [])))
        mismatch = result.get("mismatches", result.get("failed", 0))
        if rows != 161 or mismatch != 0:
            parser.error(f"{build} cell GPU result is not complete and passing")
    if set(cell_checks) != {"Release", "Debug"}:
        parser.error("Release and Debug cell GPU summaries are required")
    source_hash_path = stage / "source-sha256.json"
    if not source_hash_path.exists():
        parser.error("source-sha256.json is not available")
    source_hashes = read_json(source_hash_path)
    output = args.output or stage
    output.mkdir(parents=True, exist_ok=True)
    observed = {
        "traversal": (median_metric(baseline, "traversal", "gpu_ms"), median_metric(candidate, "traversal", "gpu_ms")),
        "visual": (median_metric(baseline, "visual", "gpu_ms"), median_metric(candidate, "visual", "gpu_ms")),
    }
    for key, (before, after) in observed.items():
        declared = comparison_doc["medians"][key]
        if before != declared["baseline_ms"] or after != declared["candidate_ms"]:
            parser.error(f"{key}: raw JSON medians differ from comparison.json")
    render(stage, output, baseline, candidate, comparison_doc, summary, packet, cell_checks, source_hashes)
    print(f"NODAL_REJECTION_REPORT_PASS path={output / 'report.html'}")


if __name__ == "__main__":
    main()
