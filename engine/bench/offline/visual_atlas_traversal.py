"""Автономный отчёт по traversal лучей через S5 brick atlas."""

import argparse
import base64
import json
from collections import Counter
from html import escape
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np
from matplotlib.colors import ListedColormap
from matplotlib.lines import Line2D


STAGE = Path(__file__).resolve().parents[1] / "results" / "s5-atlas-traversal"
STATUS_NAMES = {0: "Miss", 1: "Hit", 2: "Coincident", 3: "Unresolved", 4: "Invalid"}
STATUS_COLORS = ("#edf1f5", "#177e78", "#d3912c", "#b32658", "#596985")
DEPTH_CMAP = "viridis"
SEAM_COORD = 7.0
TICKS_PER_CELL = 256.0
SEAM_TOLERANCE_TICKS = 0.5
FIELD_LABELS = {2: "Сферический пример", 3: "Три плоскости"}


def read_json(path, required=False):
    if not path.exists():
        if required:
            raise FileNotFoundError(path)
        return None
    return json.loads(path.read_text(encoding="utf-8-sig"))


def html_table(headers, rows):
    head = "".join(f"<th>{escape(str(value))}</th>" for value in headers)
    body = "".join("<tr>" + "".join(f"<td>{escape(str(value))}</td>" for value in row) + "</tr>"
                   for row in rows)
    return f"<div class='scroll'><table><thead><tr>{head}</tr></thead><tbody>{body}</tbody></table></div>"


def count_statuses(items, key="status"):
    counts = Counter()
    for item in items:
        status = item.get(key)
        if isinstance(status, int) and status in STATUS_NAMES:
            counts[status] += 1
    return [counts[index] for index in STATUS_NAMES]


def view_arrays(view, width, height):
    rays = view.get("rays")
    if not isinstance(rays, list) or len(rays) != width * height:
        raise ValueError(f"{view.get('name', '?')}: rays count must be width*height={width*height}")
    status = np.full((height, width), 0, dtype=np.uint8)
    depth = np.full((height, width), np.nan, dtype=np.float64)
    seam = np.zeros((height, width), dtype=bool)
    direction = np.asarray(view["direction"], dtype=np.float64)
    if direction.shape != (3,):
        raise ValueError(f"{view.get('name', '?')}: direction must have 3 values")
    for index, ray in enumerate(rays):
        y, x = divmod(index, width)
        code = ray.get("status")
        if not isinstance(code, int) or code not in STATUS_NAMES:
            raise ValueError(f"{view.get('name', '?')}: invalid status at ray {index}")
        status[y, x] = code
        lo, hi = ray.get("lo"), ray.get("hi")
        if code in (1, 2) and isinstance(lo, (int, float)) and isinstance(hi, (int, float)):
            midpoint = (float(lo) + float(hi)) * 0.5
            depth[y, x] = midpoint
            origin = np.asarray(ray["origin"], dtype=np.float64)
            if origin.shape != (3,):
                raise ValueError(f"{view.get('name', '?')}: ray {index} origin must have 3 values")
            point = (origin + direction * midpoint) / TICKS_PER_CELL
            seam[y, x] = bool(np.any(np.abs(point - SEAM_COORD) <= SEAM_TOLERANCE_TICKS / TICKS_PER_CELL))
    return status, depth, seam


def make_figure(visual, output):
    width, height = visual["width"], visual["height"]
    views = visual.get("views", [])
    if len(views) != 4:
        raise ValueError(f"visual.json must contain 4 views, found {len(views)}")
    figure, axes = plt.subplots(4, 2, figsize=(12, 14), constrained_layout=False)
    figure.subplots_adjust(left=0.08, right=0.95, bottom=0.07, top=0.94, hspace=0.43, wspace=0.25)
    figure.suptitle(f"S5 atlas traversal · GPU visual rays {width}×{height}", fontsize=18, weight="bold")
    colors = ListedColormap(STATUS_COLORS)
    seam_handle = Line2D([0], [0], marker="o", linestyle="none", markerfacecolor="none",
                         markeredgecolor="#ffcf33",
                         label=f"Вблизи границы кирпичей (допуск {SEAM_TOLERANCE_TICKS:g} tick)")
    for row, view in enumerate(views):
        status, depth, seam = view_arrays(view, width, height)
        ax_status, ax_depth = axes[row]
        direction = np.asarray(view["direction"], dtype=np.float64)
        if abs(direction[0]) > 0 and abs(direction[2]) > 0:
            half_u = 14.0 / np.sqrt(2.0)
            extent = (-half_u, half_u, -1.0, 15.0)
            u_centers = np.linspace(extent[0] + (extent[1] - extent[0]) / (2 * width),
                                    extent[1] - (extent[1] - extent[0]) / (2 * width), width)
            view_label = "u=(x−z)/√2, v=y · cell units"
        else:
            extent = (-1.0, 15.0, -1.0, 15.0)
            u_centers = np.linspace(-1.0 + 8.0 / width, 15.0 - 8.0 / width, width)
            view_label = "u=x, v=y · cell units"
        v_centers = np.linspace(-1.0 + 8.0 / height, 15.0 - 8.0 / height, height)
        ax_status.imshow(status, origin="lower", extent=extent, aspect="equal",
                         interpolation="nearest", cmap=colors, vmin=0, vmax=4)
        field_label = FIELD_LABELS.get(view.get("field"), f"field {view.get('field', '?')}")
        direction_label = "под углом" if abs(direction[0]) > 0 and abs(direction[2]) > 0 else "прямо"
        ax_status.set_title(f"{field_label} · {direction_label} · статус луча")
        if np.any(seam):
            yy, xx = np.nonzero(seam)
            ax_status.scatter(u_centers[xx], v_centers[yy], s=5, facecolors="none",
                              edgecolors="#ffcf33", linewidths=0.55)
        ax_status.set_xlabel(view_label, fontsize=8)
        masked = np.ma.masked_invalid(depth)
        drawn = ax_depth.imshow(masked, origin="lower", extent=extent, aspect="equal",
                                interpolation="nearest", cmap=DEPTH_CMAP)
        ax_depth.set_title("Первая глубина Hit/Coincident, ticks")
        figure.colorbar(drawn, ax=ax_depth, shrink=0.76, pad=0.02)
        for axis in (ax_status, ax_depth):
            axis.set_xticks([])
            axis.set_yticks([])
        ax_status.set_ylabel("row-major ray grid", fontsize=9)
    status_handles = [Line2D([0], [0], marker="s", linestyle="none", markersize=9,
                             markerfacecolor=color, markeredgecolor="none", label=STATUS_NAMES[code])
                      for code, color in enumerate(STATUS_COLORS)]
    figure.legend(handles=status_handles + [seam_handle], loc="lower center", ncols=6, frameon=False)
    figure.savefig(output, dpi=150, facecolor="white")
    plt.close(figure)


def gpu_summary_section(label, traversal, roundtrip, negative, verification):
    if traversal is None:
        return f"<section><h2>{escape(label)}</h2><p>GPU traversal JSON пока не предоставлен.</p></section>"
    rows = [
        ("Traversal GPU time за один batch, ms (не FPS)", traversal.get("gpu_ms", "—")),
        ("Cases / failed / parity_failed", f"{len(traversal.get('cases', []))} / {traversal.get('failed', '—')} / {traversal.get('parity_failed', '—')}"),
        ("Trace / decode GPU time, ms", f"{traversal.get('trace_gpu_ms', '—')} / {traversal.get('decode_gpu_ms', '—')}"),
        ("Occupied nodes / seam duplicates / cells", f"{traversal.get('occupied_nodes', '—')} / {traversal.get('seam_duplicates', '—')} / {traversal.get('cells', '—')}"),
        ("Texture loads / subdivision nodes", f"{traversal.get('texture_loads', '—')} / {traversal.get('subdivision_nodes', '—')}"),
        ("Permutation / spacing / trace pass", f"{traversal.get('permutation_pass', '—')} / {traversal.get('spacing_pass', '—')} / {traversal.get('trace_pass', '—')}"),
    ]
    batch = html_table(("Счётчик", "Значение"), rows)
    counts = traversal.get("statuses", [])
    status_table = html_table(("Status", "Число строк"),
                              [(name, counts[index] if index < len(counts) else "—")
                               for index, name in STATUS_NAMES.items()])
    rt = ""
    if roundtrip is not None:
        rt = "<h3>Roundtrip кодов атласа</h3>" + html_table(("Поле", "Значение"), [
            ("Codes", roundtrip.get("codes", "—")), ("Raw equality", roundtrip.get("raw_pass", "—")),
            ("Decode", roundtrip.get("decode_pass", "—")), ("Sentinel rejection", roundtrip.get("sentinel_rejected", "—")),
            ("Bake / decode GPU ms", f"{roundtrip.get('bake_ms', '—')} / {roundtrip.get('decode_ms', '—')}"),
        ])
    neg = ""
    if negative is not None:
        neg = "<h3>Проверки отклонения metadata</h3><pre>" + escape(json.dumps(negative, ensure_ascii=False, indent=2)) + "</pre>"
    certificate = ""
    if verification is not None:
        certificate = "<h3>Offline verification certificate</h3>" + html_table(("Проверка", "Итог"), [
            ("Result", verification.get("result", "—")),
            ("Raw certificate", verification.get("raw_certificate_pass", "—")),
            ("Exact brackets", verification.get("exact_brackets_pass", "—")),
            ("Geometry trace", verification.get("geometry_trace_pass", "—")),
            ("Maximum hit interval, ticks", verification.get("max_hit_width_ticks", "—")),
        ])
    return f"<section><h2>GPU {escape(label)} · счётчики</h2>{batch}<h3>Статусы всех traversal cases</h3>{status_table}{certificate}{rt}{neg}</section>"


def case_comparison(cases_doc, gpu_by_build):
    rows = []
    expected = {case["name"]: case for case in cases_doc.get("cases", [])}
    for build, traversal in gpu_by_build.items():
        if traversal is None:
            continue
        for record in traversal.get("cases", []):
            case = expected.get(record.get("name"), {})
            rows.append((build, record.get("name", "—"),
                         STATUS_NAMES.get(case.get("expected_status"), case.get("expected_status", "—")),
                         STATUS_NAMES.get(record.get("status"), record.get("status", "—")),
                         case.get("expected_reason", "—"), record.get("reason", "—"),
                         case.get("first_lo", "—"), case.get("first_hi", "—"), record.get("lo", "—"),
                         record.get("hi", "—"), record.get("cells", "—"), record.get("pass", "—"),
                         record.get("parity", "—")))
    return rows


def oracle_section(cases_doc, verification):
    oracle_counts = Counter(item.get("kind", "unknown") for item in cases_doc.get("cell_oracles", []))
    cert_counts = Counter(item.get("certificate", "unknown") for item in cases_doc.get("cell_oracles", []))
    case_counts = Counter(STATUS_NAMES.get(item.get("expected_status"), str(item.get("expected_status")))
                          for item in cases_doc.get("cases", []))
    sections = ["<section><h2>Независимый эталон cases.json</h2>"]
    sections.append("<p>cases.json — отдельный рациональный эталон ожидаемых статусов и первой скобки; GPU traversal проверяется по нему.</p>")
    sections.append("<h3>Expected traversal cases</h3>" + html_table(("Status", "Cases"), sorted(case_counts.items())))
    sections.append("<h3>Cell oracle</h3>" + html_table(("Kind", "Число oracle клеток"), sorted(oracle_counts.items())))
    sections.append("<h3>Виды сертификата oracle</h3>" + html_table(("Certificate", "Количество"), sorted(cert_counts.items())))
    if verification is not None:
        sections.append("<h3>Offline raw certificate и trace</h3>" + html_table(("Проверка", "Значение"), [
            ("Result", verification.get("result", "—")),
            ("Raw certificate pass", verification.get("raw_certificate_pass", "—")),
            ("Exact brackets pass", verification.get("exact_brackets_pass", "—")),
            ("Geometry trace pass", verification.get("geometry_trace_pass", "—")),
            ("Max hit width ticks", verification.get("max_hit_width_ticks", "—")),
            ("Occupied nodes", verification.get("occupied_nodes", "—")),
            ("Trace SHA-256", verification.get("trace_sha256", "—")),
        ]))
    sections.append("</section>")
    return "".join(sections)


def render(cases_doc, visual, gpu_by_build, artifacts, summary, output):
    image_path = output / "comparison.png"
    make_figure(visual, image_path)
    image = "data:image/png;base64," + base64.b64encode(image_path.read_bytes()).decode("ascii")
    sections = "".join(gpu_summary_section(build, gpu_by_build[build],
                                            artifacts[build]["roundtrip"], artifacts[build]["negative"],
                                            artifacts[build]["verification"])
                       for build in gpu_by_build)
    comparison = html_table(("Build", "Case", "Expected status", "GPU status", "Expected reason", "GPU reason",
                             "Expected lo", "Expected hi", "GPU lo", "GPU hi", "Cells", "Pass", "Parity"),
                            case_comparison(cases_doc, gpu_by_build))
    ctest = ""
    if summary is not None:
        ctest = "<section><h2>CTest summary</h2><pre>" + escape(json.dumps(summary, ensure_ascii=False, indent=2)) + "</pre></section>"
    hashes = artifacts.get("source_hashes")
    hashes_html = ""
    if hashes is not None:
        hashes_html = "<section><h2>Закреплённые SHA-256 источников</h2>" + html_table(
            ("Путь", "SHA-256"), sorted(hashes.items())) + "</section>"
    notes = ("Проверен ограниченный одноуровневый DDA обход по 26 направлениям с FP64 reference. Произвольная камера, LOD, full-frame rendering и общие G1/G2 остаются открытыми.")
    visual_status = Counter(ray.get("status") for view in visual.get("views", []) for ray in view.get("rays", []))
    visual_table = html_table(("Visual batch", "Значение"), [
        ("Views × rays", f"{len(visual.get('views', []))} × {visual.get('width', 0) * visual.get('height', 0)}"),
        ("Rays total", sum(visual_status.values())),
        ("GPU time for these four reference frames, ms — not FPS", visual.get("gpu_ms", "—")),
        ("Cells visited", visual.get("cells", "—")),
        ("Hit / Coincident", f"{visual_status.get(1, 0)} / {visual_status.get(2, 0)}"),
        ("Miss / Unresolved / Invalid", f"{visual_status.get(0, 0)} / {visual_status.get(3, 0)} / {visual_status.get(4, 0)}"),
        ("Parity failed", visual.get("parity_failed", "—")),
    ])
    pending_items = []
    if "Debug" not in gpu_by_build:
        pending_items.append("Debug traversal JSON пока отсутствует.")
    if any(artifacts.get(build, {}).get("negative") is None for build in gpu_by_build):
        missing = ", ".join(build for build in gpu_by_build if artifacts.get(build, {}).get("negative") is None)
        pending_items.append(f"Нет отдельного negative metadata JSON для сборки: {missing}.")
    if any(artifacts.get(build, {}).get("roundtrip") is None for build in gpu_by_build):
        missing = ", ".join(build for build in gpu_by_build if artifacts.get(build, {}).get("roundtrip") is None)
        pending_items.append(f"Нет roundtrip JSON для сборки: {missing}.")
    if any(artifacts.get(build, {}).get("verification") is None for build in gpu_by_build):
        missing = ", ".join(build for build in gpu_by_build if artifacts.get(build, {}).get("verification") is None)
        pending_items.append(f"Нет offline verification JSON для сборки: {missing}.")
    if summary is None:
        pending_items.append("CTest summary.json пока отсутствует.")
    pending_html = ("<section><h2>Pending · черновик</h2><ul>" +
                    "".join(f"<li>{escape(item)}</li>" for item in pending_items) +
                    "</ul><p>Для отсутствующих проверок не заявляется PASS.</p></section>" if pending_items else "")
    (output / "report.html").write_text(f'''<!doctype html><html lang="ru"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<title>S5 · Проверка обхода кэша</title><style>body{{margin:0;background:#f2f5f8;color:#1c2b3e;font:16px/1.5 system-ui,sans-serif}}main{{max-width:1200px;margin:auto;padding:2rem}}section{{background:#fff;padding:1rem 1.4rem;margin:1rem 0;border-radius:10px}}img{{display:block;width:100%;height:auto}}.scroll{{overflow:auto}}table{{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}}th,td{{padding:.45rem .6rem;border-bottom:1px solid #d4dde6;text-align:right}}td:first-child,th:first-child{{text-align:left}}pre{{white-space:pre-wrap;overflow:auto;background:#f5f7fa;padding:1rem}}</style></head><body><main>
<h1>S5 · Проверка обхода кэша</h1><p>{escape(notes)}</p>
<section><h2>Release GPU visual rays · 4 вида</h2><p>Карта использует только Release visual.json: Hit и Coincident показывают first-depth, Miss, Unresolved и Invalid остаются различимыми в status map. Обводка отмечает hit-точки вблизи brick boundary x/y/z=7 с допуском половины tick.</p>{visual_table}<img src="{image}" alt="GPU статусы лучей и первая глубина для четырёх видов"></section>
{sections}{oracle_section(cases_doc, None)}{hashes_html}
<section><h2>Проверка GPU traversal против cases.json</h2><p>Expected lo/hi и GPU lo/hi показаны раздельно: первый интервал эталона — рациональный, GPU возвращает runtime-значения и число посещённых клеток.</p>{comparison}</section>
<section><h2>Область среза и ограничения</h2><p>{escape(notes)} Traversal GPU timing относится к одному batch и не является FPS. GPU time четырёх visual reference frames — стоимость отдельной диагностической выборки, не полный рендер. Guarded scoped-context setup в negative-сценарии измеряет настройку защищённого контекста; это не время GPU render и не доказательство G2. Roundtrip 65535-кодового атласа и metadata rejection приведены отдельно.</p></section>{pending_html}{ctest}</main></body></html>''', encoding="utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--stage", type=Path, default=STAGE)
    parser.add_argument("--output", type=Path)
    args = parser.parse_args()
    stage = args.stage
    cases_doc = read_json(stage / "cases.json", required=True)
    if cases_doc.get("format") != "s5_atlas_fraction_enumeration_sturm_v1":
        parser.error("Неизвестный формат cases.json")
    gpu_by_build, artifacts = {}, {}
    for build in ("Release", "Debug"):
        directory = stage / build
        visual = read_json(directory / "visual.json")
        traversal = read_json(directory / "traversal.json")
        if traversal is None:
            continue
        gpu_by_build[build] = traversal
        artifacts[build] = {
            "visual": visual,
            "roundtrip": read_json(directory / "roundtrip.json"),
            "negative": read_json(directory / "negative.json"),
            "verification": read_json(directory / "offline_verification.json"),
        }
    if not gpu_by_build:
        parser.error("Нужен как минимум один traversal.json; фиктивные GPU сводки не строятся")
    release_visual = artifacts.get("Release", {}).get("visual")
    if release_visual is None:
        parser.error("Для визуального сравнения требуется Release/visual.json")
    summary = read_json(stage / "summary.json")
    artifacts["source_hashes"] = read_json(stage / "source-sha256.json")
    output = args.output or stage
    output.mkdir(parents=True, exist_ok=True)
    render(cases_doc, release_visual, gpu_by_build,
           {**artifacts, "Release": {**artifacts.get("Release", {}),
                                       "verification": read_json(stage / "Release" / "offline_verification.json")}},
           summary, output)
    print(f"ATLAS_TRAVERSAL_REPORT_PASS path={output / 'report.html'}")


if __name__ == "__main__":
    main()
