"""Финализация raw camera-frame dump и standalone отчёта двух reference кадров."""

from __future__ import annotations

import argparse
import base64
from collections import Counter
import hashlib
import html
import json
import os
from pathlib import Path
import struct
import sys

os.environ.setdefault("MPLCONFIGDIR", str(Path(__file__).resolve().parents[3] / ".work" / "matplotlib"))
import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.colors import BoundaryNorm, ListedColormap
import numpy as np

# Поддерживает как прямой запуск файла, так и импорт из корня проекта.
sys.path.insert(0, str(Path(__file__).resolve().parent))
import verify_camera_frame as verifier


STATUS_COLORS = {
    "Miss": (24, 29, 33, 255), "Hit": (75, 190, 110, 255),
    "Coincident": (50, 160, 220, 255), "Unresolved": (255, 0, 255, 255),
    "Invalid": (255, 64, 0, 255),
}


def read_json(path: Path):
    return verifier.parse_json(path.read_bytes())


def sha256(path: Path) -> str:
    digest = hashlib.sha256()
    with path.open("rb") as source:
        for chunk in iter(lambda: source.read(1024 * 1024), b""):
            digest.update(chunk)
    return digest.hexdigest()


def finalize(run_dir: Path, size=verifier.DEFAULT_FRAME_SIZE):
    verifier.checked_pixel_count(size)
    status_path = run_dir / "run-status.json"
    if not status_path.is_file():
        raise ValueError(f"нет обязательного {status_path.name}")
    status = read_json(status_path)
    required_status = {
        "schema": verifier.VERSION, "complete": True,
        "raw_upload_equal": True, "native_exit_code": 0,
    }
    for key, expected in required_status.items():
        if status.get(key) != expected:
            raise ValueError(f"run-status.json: {key}={status.get(key)!r}, ожидается {expected!r}")
    if type(status.get("sourcechecks_count")) is not int or status["sourcechecks_count"] <= 0:
        raise ValueError("run-status.json: sourcechecks_count должен быть положительным целым")
    if status.get("sourcechecks_failed") != 0:
        raise ValueError("run-status.json: sourcechecks_failed должен быть 0")

    names = tuple(verifier.FIXTURE_FILES)
    missing = [name for name in names if not (run_dir / name).is_file()]
    if missing:
        raise ValueError("неполная выгрузка; отсутствуют: " + ", ".join(missing))
    verifier.check_frame_shape(read_json(run_dir / "camera.json"), status,
                               (run_dir / "rays.u32").stat().st_size,
                               (run_dir / "frame.u32").stat().st_size, size, "frame.u32")
    captured = (run_dir / "atlas.i16").read_bytes()
    certified = (run_dir / "certified-atlas.i16").read_bytes()
    uploaded = (run_dir / "uploaded-atlas.i16").read_bytes()
    if captured != certified:
        raise ValueError("atlas.i16 отличается от certified-atlas.i16; manifest не создан")
    if certified != uploaded:
        raise ValueError("certified-atlas.i16 отличается от uploaded-atlas.i16; manifest не создан")

    files = {name: sha256(run_dir / name) for name in names}
    raw_hash = files["atlas.i16"]
    manifest = {
        "schema": verifier.VERSION,
        "files": files,
        "binding": {
            "captured_raw": raw_hash,
            "certified_raw": files["certified-atlas.i16"],
            "uploaded_raw": files["uploaded-atlas.i16"],
            "readback_raw": files["uploaded-atlas.i16"],
            "program": files["bake-input.bin"],
            "shader_bytecode": files["render.dxil"],
        },
    }
    if not (run_dir / "render.dxil").read_bytes().startswith(b"DXBC"):
        raise ValueError("render.dxil не начинается с DXBC")
    out = run_dir / "source-sha256.json"
    temp = out.with_suffix(out.suffix + ".tmp")
    temp.write_text(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    temp.replace(out)
    print(f"CAMERA_FRAME_MANIFEST_WRITTEN {out}")


def frame_arrays(run_dir: Path, size=verifier.DEFAULT_FRAME_SIZE):
    camera = read_json(run_dir / "camera.json")
    scene = read_json(run_dir / "scene.json")
    width, height = size
    data = (run_dir / "frame.u32").read_bytes()
    pixels = verifier.check_frame_shape(camera, read_json(run_dir / "run-status.json"),
                                        (run_dir / "rays.u32").stat().st_size,
                                        len(data), size, "frame.u32")
    words = verifier.read_words_bytes(data, pixels * verifier.PACKET_WORDS, "frame.u32")
    packets = np.asarray(words, dtype=np.uint32).reshape(height, width, verifier.PACKET_WORDS)
    color = np.empty((height, width, 4), dtype=np.uint8)
    packed = packets[:, :, 66]
    for channel, shift in enumerate((0, 8, 16, 24)):
        color[:, :, channel] = (packed >> shift) & 255
    status = packets[:, :, 2].astype(np.uint8)
    depth = packets[:, :, 67].view(np.float32)
    flags = packets[:, :, 12]
    depth = np.where(flags & verifier.REP_VALID != 0, depth, np.nan)
    normal = packets[:, :, 68:71].copy().view(np.float32).reshape(height, width, 3)
    normal_rgb = np.clip((normal + 1) * 0.5, 0, 1)
    normal_rgb = np.where((flags & verifier.SHADE_VALID)[:, :, None] != 0, normal_rgb, 0.5)
    cell = packets[:, :, 14:17].view(np.int32)
    has_cell = (flags & verifier.HAS_CELL) != 0
    lo = np.asarray(scene["lower"], dtype=np.float32)
    hi = np.asarray(scene["upper"], dtype=np.float32)
    denom = np.maximum(hi - lo, 1)
    cell_rgb = np.clip((cell - lo) / denom, 0, 1)
    cell_rgb = np.where(has_cell[:, :, None], cell_rgb, 0.5)
    return camera, scene, packets, color, status, depth, normal_rgb, cell_rgb


def write_visual(run_dir: Path, out_png: Path, size=verifier.DEFAULT_FRAME_SIZE):
    camera, scene, packets, color, status, depth, normal, cell = frame_arrays(run_dir, size)
    plt.rcParams["font.family"] = "DejaVu Sans"
    status_ids = [verifier.MISS, verifier.HIT, verifier.COINCIDENT, verifier.UNRESOLVED, verifier.INVALID]
    cmap = ListedColormap([np.asarray(STATUS_COLORS[name]) / 255 for name in verifier.STATUS_NAMES])
    norm = BoundaryNorm(np.arange(-0.5, len(status_ids) + 0.5), cmap.N)
    fig, axes = plt.subplots(1, 5, figsize=(15, 3.7), constrained_layout=True)
    fig.suptitle(f"Проверенный reference frame · {camera['name']} · {camera['width']}×{camera['height']}")
    axes[0].imshow(color); axes[0].set_title("Цвет")
    image = axes[1].imshow(depth, cmap="viridis")
    axes[1].set_title("Глубина вида"); fig.colorbar(image, ax=axes[1], fraction=0.045, pad=0.03)
    status_image = axes[2].imshow(status, cmap=cmap, norm=norm, interpolation="nearest"); axes[2].set_title("Статус")
    status_bar = fig.colorbar(status_image, ax=axes[2], ticks=range(len(verifier.STATUS_NAMES)), fraction=0.045, pad=0.03)
    status_bar.ax.set_yticklabels(verifier.STATUS_NAMES)
    axes[3].imshow(normal); axes[3].set_title("Нормаль вида (RGB = XYZ)")
    axes[4].imshow(cell); axes[4].set_title("Нижний угол ячейки (RGB = XYZ)")
    for ax in axes:
        ax.set_xticks([])
        if ax is not axes[2]: ax.set_yticks([])
    fig.savefig(out_png, dpi=180, facecolor="white")
    plt.close(fig)


def timing_table(run_dir: Path):
    timing = read_json(run_dir / "timing.json")
    def rows(value, prefix=""):
        result = []
        if isinstance(value, dict):
            for key, child in value.items(): result += rows(child, f"{prefix}{key}.")
        elif isinstance(value, list):
            for i, child in enumerate(value): result += rows(child, f"{prefix}{i}.")
        else:
            result.append((prefix[:-1], json.dumps(value, ensure_ascii=False)))
        return result
    return rows(timing)


def report_one(run_dir: Path, label: str, output_dir: Path, size=verifier.DEFAULT_FRAME_SIZE):
    # Используется сам independent Fraction verifier; сбой исключает PASS-страницу.
    result = verifier.verify_dump(run_dir, size)
    camera, scene, packets, color, status_values, depth, normal, cell = frame_arrays(run_dir, size)
    expected_label = camera["name"].lower()
    if label not in expected_label:
        raise ValueError(f"{run_dir}: camera.name={camera['name']!r} не соответствует --{label}")
    png_path = output_dir / f"{label}-camera-frame.png"
    write_visual(run_dir, png_path, size)
    counts = Counter(verifier.STATUS_NAMES[int(code)] for code in status_values.flat)
    pixels = result["pixels"]
    width, height = size
    status_rows = "".join(f"<tr><th>{html.escape(name)}</th><td>{counts[name]}</td><td>{counts[name] / pixels:.2%}</td></tr>"
                          for name in verifier.STATUS_NAMES)
    timing_rows = "".join(f"<tr><th>{html.escape(key)}</th><td>{html.escape(value)}</td></tr>"
                          for key, value in timing_table(run_dir)) or '<tr><td colspan="2">Нет timing полей</td></tr>'
    stages = "".join(f"<tr><td>{html.escape(key)}</td><td>{value}</td></tr>"
                     for key, value in sorted(result["status_stage_reason"].items()))
    raw_hash = result["source_sha256"]["atlas.i16"]
    manifest_hash = sha256(run_dir / "source-sha256.json")
    return f"""<section>
<h2>{html.escape(label.title())}: {html.escape(camera['name'])}</h2>
<p>Независимая проверка: <strong>{pixels} / {pixels} pixel packets прошли Fraction verifier</strong>. Это первый reference frame, а не FPS и не production/G1 оценка.</p>
<figure><img src="data:image/png;base64,{base64.b64encode(png_path.read_bytes()).decode('ascii')}" alt="Цвет, глубина, статус, нормаль вида и нижний угол ячейки для {html.escape(label)} кадра"><figcaption>Глубина показана только при RepresentativeValid. Нормаль отображена как (XYZ+1)/2; RGB ячейки — координаты нижнего угла, нормированные по scene lattice bounds; пиксели без данных серые.</figcaption></figure>
<h3>Статусы всех пикселей</h3><table><thead><tr><th>Статус</th><th>Пиксели</th><th>Доля кадра</th></tr></thead><tbody>{status_rows}</tbody></table>
<p>Unresolved: <strong>{counts['Unresolved']}</strong>; Invalid: <strong>{counts['Invalid']}</strong>. Ни один из этих статусов не скрыт.</p>
<h3>Результаты и ошибки отображения</h3><pre>{html.escape(json.dumps(result['max_display_errors'], ensure_ascii=False, indent=2))}</pre>
<h3>Статус / stage / reason</h3><table><thead><tr><th>Класс</th><th>Пиксели</th></tr></thead><tbody>{stages}</tbody></table>
<h3>Измерения этого полного run</h3><table><thead><tr><th>Поле timing.json</th><th>Фактическое значение</th></tr></thead><tbody>{timing_rows}</tbody></table>
<h3>Источник и scope</h3><p>fixture: <code>{html.escape(str(scene.get('fixture_id', '')))}</code>; atlas SHA-256: <code>{raw_hash}</code>; manifest SHA-256: <code>{manifest_hash}</code>; source checks: {read_json(run_dir / 'run-status.json')['sourcechecks_count']}, failed: {read_json(run_dir / 'run-status.json')['sourcechecks_failed']}.</p>
<p>{width}×{height} и h=1 демонстрируют только проверенный reference путь. Это не screen G1, не полный CSG proof и не обещание производительности. Тайминги даны отдельно по полям исходного run.</p>
</section>"""


def build_report(ortho: Path, perspective: Path, output_dir: Path, size=verifier.DEFAULT_FRAME_SIZE):
    verifier.checked_pixel_count(size)
    output_dir.mkdir(parents=True, exist_ok=True)
    sections = report_one(ortho, "ortho", output_dir, size) + report_one(perspective, "perspective", output_dir, size)
    document = f"""<!doctype html><html lang="ru"><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1"><title>S5 Camera Frame — verified reference dumps</title>
<style>body{{font:16px/1.5 system-ui,sans-serif;max-width:1180px;margin:32px auto;padding:0 20px;color:#20252a}}h1,h2{{line-height:1.2}}section{{border-top:2px solid #adb8c0;margin-top:38px;padding-top:18px}}figure{{margin:20px 0}}figure img{{display:block;width:100%;height:auto;border:1px solid #cbd3d9}}figcaption{{color:#53616b;font-size:.9em}}table{{border-collapse:collapse;width:100%;margin:12px 0 24px}}th,td{{border:1px solid #cbd3d9;padding:7px 10px;text-align:left}}th{{background:#edf1f4}}code,pre{{overflow-wrap:anywhere}}pre{{background:#f4f6f7;padding:12px}}</style>
<body><h1>S5: первый проверенный camera frame</h1><p>Два самостоятельных actual dump: ортографическая и перспективная камеры. Каждый run прошёл independent all-pixel Fraction verifier и подтвердил raw upload equality по манифесту/run status.</p>{sections}</body></html>"""
    (output_dir / "report.html").write_text(document, encoding="utf-8")
    print(f"CAMERA_FRAME_REPORT_WRITTEN {output_dir / 'report.html'}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--size", type=verifier.parse_size, default=verifier.DEFAULT_FRAME_SIZE, metavar="WIDTHxHEIGHT")
    parser.add_argument("--ortho", type=Path)
    parser.add_argument("--perspective", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--finalize", type=Path, help="создать source-sha256.json по полному actual run")
    args = parser.parse_args()
    try:
        if args.finalize:
            if args.ortho or args.perspective or args.out: parser.error("--finalize используется отдельно")
            finalize(args.finalize, args.size)
        else:
            if not (args.ortho and args.perspective and args.out): parser.error("нужны --ortho, --perspective и --out")
            build_report(args.ortho, args.perspective, args.out, args.size)
    except (OSError, ValueError, KeyError, TypeError, struct.error) as error:
        print(f"CAMERA_FRAME_REPORT_FAIL {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
