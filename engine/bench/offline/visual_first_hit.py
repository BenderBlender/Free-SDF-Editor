"""Offline HTML comparison for the S4 first-hit frame captures."""

import argparse
import base64
import json
from statistics import median
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np


ROOT = Path(__file__).resolve().parents[1] / "results" / "s4-first-hit"
FRAMES = ("frame-64", "frame-320", "frame-640")
MODE_COLORS = ("#397d80", "#a45175", "#4e6196", "#d18c32")


def load_frame(directory):
    meta = json.loads((directory / "frame.json").read_text(encoding="utf-8-sig"))
    width, height = meta["width"], meta["height"]
    if width != 640 or height <= 0:
        raise ValueError(f"Expected a 640-wide capture in {directory}, got {width}x{height}")
    modes = meta.get("modes")
    if not isinstance(modes, list) or not modes:
        raise ValueError(f"No modes[] in {directory / 'frame.json'}")
    arrays = {}
    for entry in modes:
        name = entry["mode"]
        filename = entry.get("file", name + ".f32")
        expected = 4 * width * height * 4
        path = directory / filename
        if path.stat().st_size != expected:
            raise ValueError(f"Unexpected byte count for {path}: {path.stat().st_size} != {expected}")
        arrays[name] = np.fromfile(path, dtype="<f4").reshape(4, height, width)
    return meta, arrays


def mode_metrics(record):
    # Метрики не пересчитываются по изображениям; выводятся значения из JSON.
    interval = record.get("interval", {})
    timing = record.get("repeats", [])
    times = [item.get("sample_gpu_ms") for item in timing
             if item.get("phase") == "measured" and isinstance(item.get("sample_gpu_ms"), (int, float))]
    return {
        "gpu": " / ".join(f"{v:.6g}" for v in times) if times else "—",
        "depthmax": record.get("interval_depth_error", {}).get("max_mm"),
        "falsehits": interval.get("false_hits"),
        "missed": interval.get("missed"),
        "rays": interval.get("reference_hits") if interval else None,
        "total": None,
    }


def b64(path):
    return "data:image/png;base64," + base64.b64encode(path.read_bytes()).decode("ascii")


def make_figure(old_meta, old_arrays, new_meta, new_arrays, path):
    old_modes, new_modes = list(old_arrays), list(new_arrays)
    old_name = "exact" if "exact" in old_arrays else old_modes[-1]
    new_name = "exact" if "exact" in new_arrays else new_modes[-1]
    old_rgb = np.moveaxis(old_arrays[old_name][1:], 0, -1)
    new_rgb = np.moveaxis(new_arrays[new_name][1:], 0, -1)
    old_hit, new_hit = np.isfinite(old_arrays[old_name][0]), np.isfinite(new_arrays[new_name][0])
    changes = np.where(old_hit == new_hit, 0, np.where(new_hit, 1, 2))
    h, w = old_hit.shape
    # Центрировать кроп на первом изменившемся hit/miss, иначе — на максимуме |delta depth|.
    changed = np.argwhere(old_hit != new_hit)
    change_kind = "изменение hit/miss"
    if len(changed):
        cy, cx = map(int, changed[0])
    else:
        paired = old_hit & new_hit
        delta = np.zeros_like(old_hit, dtype=np.float64)
        delta[paired] = np.abs(old_arrays[old_name][0][paired] - new_arrays[new_name][0][paired])
        cy, cx = map(int, np.unravel_index(int(np.argmax(delta)), delta.shape))
        change_kind = "максимум |разности depth|"
    pixel_mm = old_meta.get("pixel_mm", old_meta.get("frame_width_mm", 200) / w)
    world_x = (cx + 0.5 - w / 2) * pixel_mm
    world_y = (h / 2 - cy - 0.5) * pixel_mm
    ry, rx = max(20, h // 16), max(25, w // 16)
    sl = np.s_[max(0, cy-ry):min(h, cy+ry), max(0, cx-rx):min(w, cx+rx)]
    fig, axes = plt.subplots(2, 3, figsize=(14, 8), layout="constrained")
    fig.suptitle("S4 first-hit: frame 640, старый / новый GPU кадр", fontsize=17, weight="bold")
    axes[0, 0].imshow(np.clip(old_rgb, 0, 1)); axes[0, 0].set_title(f"Старый RGB · {old_name}")
    axes[0, 1].imshow(np.clip(new_rgb, 0, 1)); axes[0, 1].set_title(f"Новый RGB · {new_name}")
    axes[0, 2].imshow(changes, cmap=matplotlib.colors.ListedColormap(["#e8eef3", "#d18c32", "#a45175"]), vmin=0, vmax=2)
    axes[0, 2].set_title("Изменение hit/miss")
    axes[1, 0].imshow(np.clip(old_rgb[sl], 0, 1), interpolation="nearest"); axes[1, 0].set_title("Старый · кроп изменения")
    axes[1, 1].imshow(np.clip(new_rgb[sl], 0, 1), interpolation="nearest"); axes[1, 1].set_title("Новый · кроп изменения")
    axes[1, 2].imshow(changes[sl], cmap=matplotlib.colors.ListedColormap(["#e8eef3", "#d18c32", "#a45175"]), vmin=0, vmax=2, interpolation="nearest")
    axes[1, 2].set_title(f"Пиксель ({cx}, {cy}) · ({world_x:.3f}, {world_y:.3f}) мм")
    axes[1, 2].text(0.02, 0.02, change_kind, transform=axes[1, 2].transAxes, color="#1c2b3e",
                    bbox={"facecolor": "white", "alpha": 0.85, "edgecolor": "none"}, fontsize=9)
    for ax in axes.flat: ax.set_axis_off()
    fig.savefig(path, dpi=150)
    plt.close(fig)


def make_timing_figure(old_meta, new_meta, path):
    selected = ("hybrid", "exact")
    records = [{r["mode"]: r for r in meta.get("modes", [])} for meta in (old_meta, new_meta)]
    labels = ("До", "После")
    fig, ax = plt.subplots(figsize=(8, 4.2), layout="constrained")
    x = np.arange(len(selected))
    width = 0.34
    for offset, (label, recs, color) in enumerate(zip(labels, records, ("#8294a8", "#147d73"))):
        vals = []
        for mode in selected:
            repeats = recs.get(mode, {}).get("repeats", [])
            samples = [r["sample_gpu_ms"] for r in repeats
                       if r.get("phase") == "measured" and isinstance(r.get("sample_gpu_ms"), (int, float))]
            vals.append(median(samples) if samples else 0)
        bars = ax.bar(x + (offset - 0.5) * width, vals, width, label=label, color=color)
        ax.bar_label(bars, fmt="%.4g", padding=3)
    ax.set_xticks(x, selected)
    ax.set_ylabel("Median sample GPU time, ms")
    ax.set_title("Медиана измеренных повторов по frame.json")
    ax.legend()
    ax.grid(axis="y", alpha=0.25)
    ax.set_axisbelow(True)
    fig.savefig(path, dpi=150)
    plt.close(fig)


def esc(value):
    return str(value).replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def html_report(old_meta, old_arrays, new_meta, new_arrays, output, summary=None):
    names = list(dict.fromkeys([*old_arrays.keys(), *new_arrays.keys()]))
    rows = []
    old_records = {x["mode"]: x for x in old_meta.get("modes", [])}
    new_records = {x["mode"]: x for x in new_meta.get("modes", [])}
    for mode in names:
        for label, recs in (("Исходный", old_records), ("Исправленный", new_records)):
            if mode not in recs: continue
            m = mode_metrics(recs[mode])
            rows.append("<tr>" + "".join(f"<td>{esc(v)}</td>" for v in
                (label, mode, m['gpu'], m['depthmax'] if m['depthmax'] is not None else "—",
                 m['falsehits'] if m['falsehits'] is not None else "—",
                 m['missed'] if m['missed'] is not None else "—")) + "</tr>")
    coverage = []
    for label, meta in (("Исходный контроль", old_meta), ("Исправленный контроль", new_meta)):
        rays = meta.get("interval_rays")
        full = meta.get("interval_full_frame")
        if rays is not None:
            coverage.append(f"<li>{label}: контрольные лучи — {rays}; full-frame oracle — {full if full is not None else 'поле отсутствует'}.</li>")
    summary_html = ""
    if summary:
        completed_rows = []
        for size in (640, 1280):
            frame_dir = ROOT / f"frame-{size}"
            frame_path = frame_dir / "frame.json"
            if not frame_path.exists():
                continue
            frame = json.loads(frame_path.read_text(encoding="utf-8-sig"))
            for mode in ("hybrid", "exact"):
                record = next((r for r in frame.get("modes", []) if r.get("mode") == mode), None)
                if not record:
                    continue
                measured = [r["sample_gpu_ms"] for r in record.get("repeats", [])
                            if r.get("phase") == "measured" and isinstance(r.get("sample_gpu_ms"), (int, float))]
                interval = record.get("interval", {})
                completed_rows.append((f"{size}×{frame['height']}", mode,
                    f"{median(measured):.6g}" if measured else "—",
                    record.get("interval_depth_error", {}).get("max_mm", "—"),
                    interval.get("false_hits", "—"), interval.get("missed", "—"),
                    frame.get("interval_rays", "—"), frame.get("interval_full_frame", 0)))
        complete_table = "<table><thead><tr>" + "".join(
            f"<th>{x}</th>" for x in ("Кадр", "Режим", "Медиана sample GPU, мс", "Interval depth max, мм", "False hits", "Missed", "Контрольных лучей", "Full-frame лучей")) + "</tr></thead><tbody>" + "".join(
            "<tr>" + "".join(f"<td>{esc(v)}</td>" for v in row) + "</tr>" for row in completed_rows) + "</tbody></table>"
        partial = summary.get("partial_2560", {})
        partial_html = (f"<p><strong>2560×1440 — НЕЗАВЕРШЁННО:</strong> остановка по BENCH_LIMIT WALL_TIME15000 после mode diagnostics, до итогового сравнения и JSON dump. "
                        f"В raw run.txt есть только частичные measured медианы: hybrid {esc(partial.get('hybrid_median_ms', '—'))} мс, exact {esc(partial.get('exact_median_ms', '—'))} мс; "
                        f"interval oracle: {esc(partial.get('false_hits', '—'))} false hits и {esc(partial.get('missed', '—'))} missed среди {esc(partial.get('interval_rays', '—'))} контрольных лучей. Это не завершённый кадр и не полная классификация.")
        checks = summary.get("checks", {})
        checks_html = (f"<p>CTest: Release {esc(checks.get('ctest_release', '—'))}; Debug {esc(checks.get('ctest_debug', '—'))}. "
                       f"Fixture: Release {esc(checks.get('fixture_release', '—'))}; Debug {esc(checks.get('fixture_debug', '—'))}. "
                       "Общие G1/G2 не приняты.</p>")
        summary_html = ("<section><h2>Завершённые кадры и проверки</h2>" + complete_table + checks_html +
                        "<h3>Частичная попытка 1440p</h3>" + partial_html + "</section>")
    return f'''<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>S4 first-hit frame comparison</title><style>body{{font:16px/1.5 system-ui,sans-serif;color:#1c2b3e;background:#f2f5f8;margin:0}}main{{max-width:1100px;margin:auto;padding:2rem}}section{{background:white;padding:1rem 1.4rem;margin:1rem 0;border-radius:10px}}img{{width:100%;height:auto}}table{{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}}td,th{{padding:.5rem;border-bottom:1px solid #d4dde6;text-align:right}}td:nth-child(-n+2),th:nth-child(-n+2){{text-align:left}}small{{color:#526477}}</style><main>
<h1>S4 first-hit: сравнение кадров 640×{old_meta['height']}</h1>
<p>Сопоставлены существующий кадр P-011 и новый first-hit кадр. Значения таблицы взяты из соответствующих frame.json; отсутствующие поля не вычисляются по изображению.</p>
<p><strong>Статус:</strong> специализированный FP64 алгоритм для осевого hardCSG S2, +Z, h=1 мм. Общие G1/G2 не приняты.</p>
<section><h2>Визуальное сравнение</h2><img src="{b64(output / 'comparison.png')}" alt="Старый и новый RGB, изменения hit/miss и увеличенные сравнительные кропы"></section>
<section><h2>Время GPU</h2><p>Столбцы показывают медианы измеренных повторов sample_gpu_ms для hybrid и exact до и после исправления.</p><img src="{b64(output / 'timing.png')}" alt="Медианное время GPU режимов hybrid и exact до и после"></section>
<section><h2>Метрики из JSON</h2><div style="overflow:auto"><table><thead><tr><th>Набор</th><th>Режим</th><th>GPU sample measured, мс (повторы)</th><th>Interval depth max, мм</th><th>False hits</th><th>Missed</th></tr></thead><tbody>{''.join(rows)}</tbody></table></div>
<h3>Объём проверки</h3><p>Лучевые false hits/missed относятся к oracle-классификации, если interval-поля есть в JSON. Они не означают проверку каждого пикселя.</p><ul>{''.join(coverage) or '<li>В frame.json нет полей о контрольных лучах.</li>'}</ul><small>RGB берётся из f32 плоскостей соответствующего режима; hit определяется конечностью depth. Изображение показывает форму данных, а не доказательство точности глубины.</small></section>{summary_html}</main></html>'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--old", type=Path, default=Path(__file__).resolve().parents[1] / "results" / "p011-frame-640")
    parser.add_argument("--new", type=Path, default=ROOT / "frame-640")
    parser.add_argument("--output", type=Path, default=ROOT)
    args = parser.parse_args()
    old_meta, old = load_frame(args.old)
    new_meta, new = load_frame(args.new)
    if old_meta["width"] != new_meta["width"] or old_meta["height"] != new_meta["height"]:
        raise ValueError("Old and new frame dimensions must match")
    args.output.mkdir(parents=True, exist_ok=True)
    make_figure(old_meta, old, new_meta, new, args.output / "comparison.png")
    summary_path = args.new.parent / "summary.json"
    summary = json.loads(summary_path.read_text(encoding="utf-8-sig")) if summary_path.exists() else None
    make_timing_figure(old_meta, new_meta, args.output / "timing.png")
    report = html_report(old_meta, old, new_meta, new, args.output, summary)
    (args.output / "report.html").write_text(report, encoding="utf-8")
    print(f"FIRST_HIT_REPORT_PASS path={args.output / 'report.html'}")


if __name__ == "__main__":
    main()
