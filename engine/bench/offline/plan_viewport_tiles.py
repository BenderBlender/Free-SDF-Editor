"""План потоковой передачи лучей S5 и сверка по реальным кадрам. Запуск GPU выполняет отдельный стенд."""
import argparse
import hashlib
import json
import struct
from pathlib import Path

INPUT_CAP = 4 * 1024 * 1024
READBACK_CAP = 2 * 1024 * 1024
TARGET_CAP = 64 * 1024 * 1024
RAY_BYTES = 32
VIEWPORT_BYTES = 16
DISPLAY_BYTES = 13 * 4
THREADS = 8


def plan(width, height, metadata_bytes, preferred=None):
    if not (1 <= width <= 65535 and 1 <= height <= 65535):
        raise ValueError("Недопустимые размеры кадра")
    if metadata_bytes < 128 or metadata_bytes % 4:
        raise ValueError("Недопустимый размер метаданных сцены")
    capacity = min(65535, (INPUT_CAP - metadata_bytes - DISPLAY_BYTES) // RAY_BYTES,
                   READBACK_CAP // VIEWPORT_BYTES)
    # Положительный остаток отправляется последней неполной группой.
    if preferred is None:
        preferred = capacity // THREADS * THREADS
    if not 1 <= preferred <= capacity:
        raise ValueError("Плитка не помещается в буферы передачи")
    total = width * height
    return ((start, min(preferred, total - start)) for start in range(0, total, preferred))


def load_capture(folder):
    camera = json.loads((folder / "camera.json").read_text(encoding="utf-8"))
    scene = json.loads((folder / "scene.json").read_text(encoding="utf-8"))
    status = json.loads((folder / "run-status.json").read_text(encoding="utf-8"))
    proof = json.loads((folder / "viewport-verification.json").read_text(encoding="utf-8"))
    if not proof["viewport_verified"] or not status["complete"] or status["mode"] != "viewport":
        raise ValueError("Нужен проверенный полный дамп viewport")
    rays = (folder / "rays.u32").read_bytes()
    display = struct.pack("<13I", *camera["display_words"])
    packed = (folder / "render-input.bin").read_bytes()
    scene_bytes = scene["scene_bytes"]
    if packed != packed[:scene_bytes] + rays + display:
        raise ValueError("Потеряна привязка таблицы лучей к инпуту")
    pixels = (folder / "viewport.u32").read_bytes()
    total = camera["width"] * camera["height"]
    if len(rays) != total * RAY_BYTES or len(pixels) != total * VIEWPORT_BYTES:
        raise ValueError("Неполный кадр")
    for name, data in (("viewport.u32", pixels), ("rays.u32", rays), ("render-input.bin", packed),
                       ("camera.json", (folder / "camera.json").read_bytes()), ("scene.json", (folder / "scene.json").read_bytes()),
                       ("run-status.json", (folder / "run-status.json").read_bytes())):
        if hashlib.sha256(data).hexdigest() != proof["source_sha256"][name]:
            raise ValueError(f"Исходные байты изменились после проверки: {name}")
    return camera, scene_bytes, rays, pixels


def check_capture(capture, preferred):
    camera, scene_bytes, rays, pixels = capture
    total = camera["width"] * camera["height"]
    count = 0
    ray_hash = hashlib.sha256()
    output_hash = hashlib.sha256()
    for first, size in plan(camera["width"], camera["height"], scene_bytes, preferred):
        if first != count:
            raise ValueError("Обнаружен разрыв или перекрытие")
        tile_rays = rays[first * RAY_BYTES:(first + size) * RAY_BYTES]
        tile_pixels = pixels[first * VIEWPORT_BYTES:(first + size) * VIEWPORT_BYTES]
        if any(marker != first + local + 1 for local, (_, _, _, marker)
               in enumerate(struct.iter_unpack("<4I", tile_pixels))):
            raise ValueError("Нарушена глобальная адресация пикселя")
        ray_hash.update(tile_rays)
        output_hash.update(tile_pixels)
        count += size
    if count != total or ray_hash.digest() != hashlib.sha256(rays).digest() or output_hash.digest() != hashlib.sha256(pixels).digest():
        raise ValueError("Таблица лучей или пиксели не восстановлены")
    return {"pixels": total, "partition": preferred, "ray_sha256": ray_hash.hexdigest(),
            "pixel_sha256": output_hash.hexdigest(), "scene_bytes": scene_bytes}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("capture", type=Path)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    if args.out.resolve().parent == args.capture.resolve():
        parser.error("План нужно сохранять отдельно от исходного дампа")
    capture = load_capture(args.capture)
    checks = [check_capture(capture, n) for n in (1, 7, 8, 63, 64, 65, 257, None)]
    dimensions = {}
    for width, height in ((2560, 1440), (3840, 2160)):
        tiles = list(plan(width, height, checks[0]["scene_bytes"]))
        largest = max(size for _, size in tiles)
        dimensions[f"{width}x{height}"] = {"tiles": len(tiles), "max_tile_rays": largest,
            "last": list(tiles[-1]), "total_rays": sum(size for _, size in tiles),
            "max_staging_input_bytes": checks[0]["scene_bytes"] + largest * RAY_BYTES + DISPLAY_BYTES,
            "max_staging_readback_bytes": largest * VIEWPORT_BYTES,
            "gpu_target_bytes": width * height * VIEWPORT_BYTES,
            "fits_gpu_target": width * height * VIEWPORT_BYTES <= TARGET_CAP}
    result = {"scope": "CPU layout only; timings require a single guarded hardware run", "checks": checks, "planned": dimensions}
    args.out.write_text(json.dumps(result, indent=2), encoding="utf-8")
    print(f"CAMERA_TILE_PLAN_OK captures={checks[0]['pixels']} partitions={len(checks)}")


if __name__ == "__main__":
    main()
