"""Проверка транспорта S5 viewport-v1 и сравнение с независимо проверенным FRM5."""

import argparse
from collections import Counter
import hashlib
import json
import math
from pathlib import Path
import struct
import sys

import verify_camera_frame as frame
from check_camera_dda import VerificationError, expect, parse_json, require


MANIFEST = "source-sha256.json"
VIEWPORT = "viewport.u32"
RUN_STATUS = "run-status.json"
REFERENCE_PROOF = "verification.json"
FRAME = "frame.u32"
SHADER = "render.dxil"
OUTPUT_SCHEMA = "viewport-v1"
WORDS_PER_PIXEL = 4
PIXEL_BYTES = WORDS_PER_PIXEL * 4
RAY_BYTES, DISPLAY_BYTES = 32, 13 * 4
INPUT_STAGE_CAP = 4 * 1024 * 1024
RESIDENT_CAP = 64 * 1024 * 1024
TILE_PIXEL_LIMIT, MAX_VIEWPORT_GROUPS, GROUP_THREADS = 65535, 64, 8
SLAB_THREADS, MAX_SLAB_GROUPS = 64, 1024
# Принятый BAKE для oracle_mechanic_1000_v1, сохранённый в frame-batches/ortho.
FIXTURE_BAKE_SHA256 = "2c729ac0995b1284d47b94d3b5788e5f0be48412c4b5cc236b4f06a75f1ebb67"
TILE_REQUEST = "viewport_tile_pixels_requested"
TILE_COUNT = "viewport_tile_count"
READBACK_CHUNKS = "viewport_readback_chunks"
MAX_TILE_PIXELS = "viewport_max_tile_pixels"
TARGET_BYTES = "viewport_target_bytes"
CANONICAL_STREAMED = "render_input_canonical_streamed"
TILE_KEYS = (TILE_REQUEST, TILE_COUNT, READBACK_CHUNKS, MAX_TILE_PIXELS, TARGET_BYTES, CANONICAL_STREAMED)
SLAB_SURVIVORS = "viewport_slab_survivors"
SLAB_EMPTY_TILES = "viewport_slab_empty_tiles"
SLAB_FULL_TILES = "viewport_slab_full_tiles"
SLAB_CLASSIFY_BATCHES = "frame_slab_classify_batches"
SLAB_APPEND_BATCHES = "frame_slab_append_batches"
SLAB_CLASSIFY_TIME = "frame_slab_classify_gpu_ms"
SLAB_APPEND_TIME = "frame_slab_append_gpu_ms"
SLAB_COUNTER_TIME = "frame_slab_counter_gpu_ms"
TRACE_GROUP_THREADS = "frame_trace_group_threads"
SLAB_KEYS = (SLAB_SURVIVORS, SLAB_EMPTY_TILES, SLAB_FULL_TILES, SLAB_CLASSIFY_BATCHES,
             SLAB_APPEND_BATCHES, SLAB_CLASSIFY_TIME, SLAB_APPEND_TIME, SLAB_COUNTER_TIME)
FRAME_STATUS_WORD, FRAME_FLAGS_WORD = 2, 12
FRAME_RGBA_WORD, FRAME_DEPTH_WORD = 66, 67
VIEWPORT_FILES = tuple(VIEWPORT if name == FRAME else name for name in frame.FIXTURE_FILES)
SHARED_INPUTS = (
    "atlas.i16", "certified-atlas.i16", "uploaded-atlas.i16", "bake-input.bin",
    "scene.json", "camera.json", "rays.u32", "render-input.bin", "matcap.rgba",
)
BINDINGS = {
    "captured_raw": "atlas.i16",
    "certified_raw": "certified-atlas.i16",
    "uploaded_raw": "uploaded-atlas.i16",
    "readback_raw": "uploaded-atlas.i16",
    "program": "bake-input.bin",
    "shader_bytecode": SHADER,
}
SLAB_BINDINGS = {
    "slab_classify_bytecode": "slab-classify.dxil",
    "slab_append_bytecode": "slab-append.dxil",
}
RESUME_SHADER = "render-resume.dxil"
RESUME_KEYS = tuple(f"frame_{stage}_{field}" for stage in ("prefix", "resume")
                    for field in ("gpu_ms", "batches", "max_groups"))


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def read_viewport(folder):
    payload = {name: (folder / name).read_bytes() for name in VIEWPORT_FILES}
    timing = parse_json(payload["timing.json"])
    if has_slab_timing(timing):
        payload.update({name: (folder / name).read_bytes() for name in SLAB_BINDINGS.values()})
    else:
        for name in SLAB_BINDINGS.values():
            require(not (folder / name).exists(), "timing." + SLAB_SURVIVORS,
                    f"для {name} нужны счётчики slab")
    if parse_json(payload[RUN_STATUS]).get("trace_path") == "continuation":
        payload[RESUME_SHADER] = (folder / RESUME_SHADER).read_bytes()
    else:
        require(not (folder / RESUME_SHADER).exists(), "viewport.run.trace_path",
                "для второго шейдера требуется режим continuation")
    return payload, {name: sha256(data) for name, data in payload.items()}


def has_slab_timing(timing):
    return isinstance(timing, dict) and any(key in timing for key in SLAB_KEYS)


def make_bindings(hashes):
    bindings = {key: hashes[name] for key, name in BINDINGS.items()}
    bindings.update({key: hashes[name] for key, name in SLAB_BINDINGS.items() if name in hashes})
    if RESUME_SHADER in hashes:
        bindings["resume_bytecode"] = hashes[RESUME_SHADER]
    return bindings


def check_manifest(manifest, hashes):
    expect(manifest["schema"], frame.VERSION, "manifest.schema")
    for name, digest in hashes.items():
        expect(manifest["files"].get(name), digest, f"manifest.files.{name}")
    for key, digest in make_bindings(hashes).items():
        expect(manifest["binding"].get(key), digest, f"manifest.binding.{key}")
    for key, name in {**SLAB_BINDINGS, "resume_bytecode": RESUME_SHADER}.items():
        if name not in hashes:
            require(name not in manifest["files"] and key not in manifest["binding"],
                    f"manifest.files.{name}", "отсутствует сохранённый DXIL")


def check_shader(blob, shader=SHADER, threads=None):
    require(len(blob) >= 32 and blob[:4] == b"DXBC", f"{shader}.header", "ожидался контейнер DXBC")
    size, part_count = struct.unpack_from("<2I", blob, 24)
    expect(size, len(blob), f"{shader}.size")
    table_end = 32 + 4 * part_count
    require(0 < part_count and table_end <= size, f"{shader}.parts", "некорректная таблица секций")
    has_dxil = False
    psv_range = None
    for offset, in struct.iter_unpack("<I", blob[32:table_end]):
        require(table_end <= offset <= size - 8, f"{shader}.part", "смещение секции вне контейнера")
        part, part_size = struct.unpack_from("<4sI", blob, offset)
        require(offset + 8 + part_size <= size, f"{shader}.part", "секция выходит за контейнер")
        has_dxil |= part == b"DXIL" and part_size > 0
        if threads is not None and part == b"PSV0":
            require(psv_range is None, f"{shader}.PSV0", "повтор секции")
            psv_range = offset + 8, offset + 8 + part_size
    require(has_dxil, f"{shader}.parts", "отсутствует секция DXIL")


    if threads is not None:
        require(psv_range is not None, f"{shader}.PSV0", "отсутствует секция")
        first, last = psv_range
        location = f"{shader}.PSV0"
        require(last - first >= 4, location, "отсутствует длина PSVRuntimeInfo")
        runtime_size, = struct.unpack_from("<I", blob, first)
        # DXC DxilPipelineStateValidation.h: PSVRuntimeInfo2 дополняет запись v1.
        require(48 <= runtime_size <= last - first - 4, location, "нужна полная запись PSVRuntimeInfo2 или новее")
        expect(blob[first + 4 + 24], 5, location + ".shader_stage")  # PSVShaderKind::Compute
        expect(struct.unpack_from("<3I", blob, first + 4 + 36), (threads, 1, 1), location + ".numthreads")


def ceil_div(count, step):
    return (count + step - 1) // step


def check_time(timing, key):
    value = timing.get(key)
    require(type(value) in (float, int) and math.isfinite(value) and value >= 0,
            "timing." + key, "ожидается конечное неотрицательное время")
    return value


def slab_tile_layouts(max_pixels, tile_count, tail_pixels, empty, full):
    regular_tiles = tile_count - bool(tail_pixels)
    tail_kinds = ("empty", "full", "mixed") if tail_pixels else (None,)
    for tail in tail_kinds:
        regular_empty = empty - (tail == "empty")
        regular_full = full - (tail == "full")
        regular_mixed = regular_tiles - regular_empty - regular_full
        if min(regular_empty, regular_full, regular_mixed) < 0:
            continue
        filled = [(regular_full, max_pixels)] if regular_full else []
        mixed = [(regular_mixed, max_pixels - 1)] if regular_mixed else []
        if tail == "full":
            filled.append((1, tail_pixels))
        elif tail == "mixed":
            mixed.append((1, tail_pixels - 1))
        if all(size > 0 for _, size in mixed):
            yield filled, mixed


def slab_dispatch_bounds(filled, mixed, remaining, groups, threads):
    batch_pixels = groups * threads
    mixed_count = sum(count for count, _ in mixed)
    minimum = mixed_count + sum(count * ceil_div(size, batch_pixels) for count, size in filled)
    missing = remaining - sum(count * min(batch_pixels, size) for count, size in mixed)
    if missing > 0:
        # Сначала добавляются полные порции, затем остатки в порядке убывания ёмкости.
        extra_full = sum(count * max(0, size // batch_pixels - 1) for count, size in mixed)
        used = min(extra_full, ceil_div(missing, batch_pixels))
        minimum += used
        missing -= used * batch_pixels
        partial = sorted(((size % batch_pixels, count) for count, size in mixed
                          if size > batch_pixels and size % batch_pixels), reverse=True)
        for capacity, count in partial:
            if missing <= 0:
                break
            used = min(count, ceil_div(missing, capacity))
            minimum += used
            missing -= used * capacity

    # Первая группа может содержать один луч. Каждая следующая требует ещё threads лучей.
    max_mixed_groups = min(sum(count * ceil_div(size, threads) for count, size in mixed),
                           mixed_count + (remaining - mixed_count) // threads)
    maximum = max_mixed_groups + sum(count * ceil_div(size, threads) for count, size in filled)
    # Если наибольшая порция содержит несколько групп, они образуют один dispatch.
    return minimum, maximum - (groups - 1)


def check_slab_transport(timing, pixels, max_pixels, tile_count, tail_pixels):
    threads = timing.get(TRACE_GROUP_THREADS, GROUP_THREADS)
    require(type(threads) is int and threads in (GROUP_THREADS, 32),
            "timing." + TRACE_GROUP_THREADS, "ожидается 8 или 32 потока в группе trace")
    survivors, empty, full = (timing.get(key) for key in (SLAB_SURVIVORS, SLAB_EMPTY_TILES, SLAB_FULL_TILES))
    for key, value, limit in ((SLAB_SURVIVORS, survivors, pixels), (SLAB_EMPTY_TILES, empty, tile_count),
                              (SLAB_FULL_TILES, full, tile_count)):
        require(type(value) is int and 0 <= value <= limit, "timing." + key, "счётчик выходит за размер viewport")
    require(empty + full <= tile_count, "timing." + SLAB_FULL_TILES,
            "сумма пустых и полных плиток превышает число плиток")
    for key in (SLAB_CLASSIFY_BATCHES, SLAB_APPEND_BATCHES):
        expect(timing.get(key), tile_count, "timing." + key)
    slab_groups = ceil_div(max_pixels, SLAB_THREADS)
    require(slab_groups <= MAX_SLAB_GROUPS, "transport.slab_groups", "превышен предел групп классификации и append")

    candidates = []
    for filled, mixed in slab_tile_layouts(max_pixels, tile_count, tail_pixels, empty, full):
        remaining = survivors - sum(count * size for count, size in filled)
        mixed_count = sum(count for count, _ in mixed)
        if mixed_count <= remaining <= sum(count * size for count, size in mixed):
            most_survivors = max([size for _, size in filled]
                                 + [min(size, remaining - mixed_count + 1) for _, size in mixed], default=0)
            candidates.append((filled, mixed, remaining, most_survivors))
    require(candidates, "timing." + SLAB_SURVIVORS, "число выживших лучей несовместимо с плитками")

    groups, batches = timing.get("frame_max_dispatched_groups"), timing.get("frame_dispatch_batches")
    continuation = any(key in timing for key in RESUME_KEYS)
    stage_counts = (("frame_prefix_max_groups", "frame_prefix_batches"),
                    ("frame_resume_max_groups", "frame_resume_batches")) if continuation else (
                        ("frame_max_dispatched_groups", "frame_dispatch_batches"),)
    largest = max(high for _, _, _, high in candidates)
    limit = min(MAX_VIEWPORT_GROUPS, ceil_div(largest, threads))
    for groups_key, batches_key in stage_counts:
        stage_groups, stage_batches = timing.get(groups_key), timing.get(batches_key)
        if not survivors:
            expect(stage_groups, 0, "timing." + groups_key)
            expect(stage_batches, 0, "timing." + batches_key)
            continue
        require(type(stage_groups) is int and 1 <= stage_groups <= limit, "timing." + groups_key,
                "предел групп trace несовместим с выжившими лучами")
        limits = [slab_dispatch_bounds(filled, mixed, remaining, stage_groups, threads)
                  for filled, mixed, remaining, high in candidates if ceil_div(high, threads) >= stage_groups]
        require(type(stage_batches) is int and any(lo <= stage_batches <= hi for lo, hi in limits),
                "timing." + batches_key, "счётчик trace несовместим с выжившими лучами и плитками")
    if continuation:
        expect(groups, max(timing[key] for key, _ in stage_counts), "timing.frame_max_dispatched_groups")
        expect(batches, sum(timing[key] for _, key in stage_counts), "timing.frame_dispatch_batches")

    classify_ms, append_ms, counter_ms = (check_time(timing, key) for key in
                                         (SLAB_CLASSIFY_TIME, SLAB_APPEND_TIME, SLAB_COUNTER_TIME))
    dispatch_ms = timing["frame_dispatch_gpu_ms"]
    max_batch_ms = timing["frame_max_batch_gpu_ms"]
    trace_ms = dispatch_ms - (classify_ms + append_ms)
    # Суммы производитель накапливает в разном порядке в double.
    tolerance = max(1e-9, dispatch_ms * 1e-10)
    if continuation:
        stage_ms = sum(check_time(timing, key) for key in ("frame_prefix_gpu_ms", "frame_resume_gpu_ms"))
        require(abs(stage_ms - trace_ms) <= tolerance, "timing.frame_dispatch_gpu_ms",
                "сумма classify, append, prefix и resume должна совпадать с общим временем compute")
    require(trace_ms >= -tolerance and (survivors or abs(trace_ms) <= tolerance),
            "timing.frame_dispatch_gpu_ms", "суммарное время не соответствует проходам compute")
    require(max_batch_ms <= trace_ms + tolerance and trace_ms <= batches * max_batch_ms + tolerance
            and (survivors or max_batch_ms == 0), "timing.frame_max_batch_gpu_ms",
            "время максимальной порции не соответствует времени trace")
    readback_ms = timing["frame_readback_gpu_ms"]
    require(counter_ms <= readback_ms + max(1e-9, readback_ms * 1e-10), "timing." + SLAB_COUNTER_TIME,
            "время чтения счётчика превышает суммарное время readback")
    return {"survivors": survivors, "empty_tiles": empty, "full_tiles": full,
            "max_classify_append_groups": slab_groups, "classify_batches": tile_count, "append_batches": tile_count,
            "classify_gpu_ms": classify_ms, "append_gpu_ms": append_ms, "counter_gpu_ms": counter_ms,
            "trace_group_threads": threads, "trace_gpu_ms": max(0.0, trace_ms)}


def check_transport(timing, pixels, metadata_bytes, canonical_bytes, tiled):
    slab = has_slab_timing(timing)
    require(slab or TRACE_GROUP_THREADS not in timing, "timing." + TRACE_GROUP_THREADS,
            "для настройки размера группы нужны счётчики slab")
    require(tiled or not slab, "timing." + TILE_REQUEST, "для slab обязательны плитки")
    target_bytes = pixels * PIXEL_BYTES
    if tiled:
        requested = timing.get(TILE_REQUEST)
        require(type(requested) is int and 1 <= requested <= TILE_PIXEL_LIMIT,
                "timing." + TILE_REQUEST, "недопустимый размер плитки")
        max_pixels = min(requested, pixels)
        full_tiles, tail_pixels = divmod(pixels, max_pixels)
        tile_count = full_tiles + bool(tail_pixels)
        for key, value in ((TILE_COUNT, tile_count), (MAX_TILE_PIXELS, max_pixels),
                           (TARGET_BYTES, target_bytes), (CANONICAL_STREAMED, canonical_bytes > INPUT_STAGE_CAP)):
            expect(timing.get(key), value, "timing." + key)
    else:
        max_pixels, tile_count, tail_pixels = pixels, 0, 0

    staged_input_bytes = metadata_bytes + max_pixels * RAY_BYTES + DISPLAY_BYTES
    staged_output_bytes = max_pixels * PIXEL_BYTES
    require(staged_input_bytes <= INPUT_STAGE_CAP, "transport.input_stage_bytes", "предел staging 4 MiB")
    require(staged_output_bytes <= frame.OUTPUT_CAP_BYTES, "transport.output_stage_bytes", "предел staging 2 MiB")
    out = {"tiled": tiled, "pixels": pixels, "scene_bytes": metadata_bytes, "rays_bytes": pixels * RAY_BYTES,
           "display_bytes": DISPLAY_BYTES, "canonical_input_bytes": canonical_bytes, "target_bytes": target_bytes,
           "input_stage_bytes": staged_input_bytes, "output_stage_bytes": staged_output_bytes}
    if not tiled:
        return out

    # Ранние малые tiled-дампы предшествуют записи счётчика копирований.
    beyond_staging = canonical_bytes > INPUT_STAGE_CAP or target_bytes > frame.OUTPUT_CAP_BYTES
    chunks = timing.get(READBACK_CHUNKS)
    if slab or beyond_staging or READBACK_CHUNKS in timing:
        expect(chunks, ceil_div(target_bytes, staged_output_bytes), "timing." + READBACK_CHUNKS)
    for key in ("frame_upload_gpu_ms", "frame_dispatch_gpu_ms", "frame_max_batch_gpu_ms",
                "frame_readback_gpu_ms", "frame_readback_cpu_ms", "frame_submit_wall_ms"):
        check_time(timing, key)
    groups = timing.get("frame_max_dispatched_groups")
    batches = timing.get("frame_dispatch_batches")
    if slab:
        out["slab"] = check_slab_transport(timing, pixels, max_pixels, tile_count, tail_pixels)
    else:
        group_limit = min(MAX_VIEWPORT_GROUPS, ceil_div(max_pixels, GROUP_THREADS))
        if beyond_staging or "frame_max_dispatched_groups" in timing:
            require(type(groups) is int and 1 <= groups <= group_limit,
                    "timing.frame_max_dispatched_groups", "предел групп превышен")
        batch_pixels = (groups or group_limit) * GROUP_THREADS
        minimum_batches = full_tiles * ceil_div(max_pixels, batch_pixels) + ceil_div(tail_pixels, batch_pixels)
        maximum_batches = full_tiles * ceil_div(max_pixels, GROUP_THREADS) + ceil_div(tail_pixels, GROUP_THREADS)
        require(type(batches) is int and minimum_batches <= batches <= maximum_batches,
                "timing.frame_dispatch_batches", "счётчик отправок несовместим с разбиением на плитки")
    return {**out, "tile_pixels_requested": requested, "tile_count": tile_count, "max_tile_pixels": max_pixels,
            "tail_tile_pixels": tail_pixels or max_pixels,
            "readback_chunk_bytes": staged_output_bytes if chunks is not None else None,
            "readback_chunks": chunks, "max_dispatched_groups": groups, "dispatch_batches": batches,
            "canonical_streamed": timing[CANONICAL_STREAMED]}


def check_viewport_payload(payload, size):
    run = parse_json(payload[RUN_STATUS])
    for key, expected in (
        ("schema", frame.VERSION), ("phase", "complete"), ("mode", "viewport"),
        ("output_schema", OUTPUT_SCHEMA), ("complete", True), ("native_exit_code", 0),
        ("raw_upload_equal", True), ("sourcechecks_failed", 0),
    ):
        expect(run[key], expected, f"viewport.run.{key}")
    count = run["sourcechecks_count"]
    require(type(count) is int and count > 0, "viewport.run.sourcechecks_count", "нет проверок BAKE")
    camera = parse_json(payload["camera.json"])
    timing = parse_json(payload["timing.json"])
    require(isinstance(timing, dict), "viewport.timing", "ожидался объект JSON")
    path = run.get("trace_path", "standard")
    require(path in ("standard", "continuation"), "viewport.run.trace_path", "неизвестный режим трассировки")
    continuation = path == "continuation"
    expect(any(key in timing for key in RESUME_KEYS), continuation, "viewport.run.trace_path")
    if continuation:
        require(has_slab_timing(timing) and RESUME_SHADER in payload, "viewport.run.trace_path",
                "требуются очередь slab и шейдер возобновления")
    tiled = any(key in timing for key in TILE_KEYS)
    out_cap = RESIDENT_CAP if tiled else frame.OUTPUT_CAP_BYTES
    pixels = frame.check_frame_shape(camera, run, len(payload["rays.u32"]), len(payload[VIEWPORT]),
                                     size, VIEWPORT, WORDS_PER_PIXEL, output_cap_bytes=out_cap)
    expect(timing.get("raw_upload_equal"), True, "timing.raw_upload_equal")
    expect(timing.get("source_checks"), count, "timing.source_checks")
    selected = len(payload["atlas.i16"]) // 2
    expect(timing.get("selected_checks"), selected, "timing.selected_checks")
    double_checks, probes = timing.get("double_checks"), timing.get("probe_checks")
    require(type(double_checks) is int and double_checks > 0 and selected + double_checks == count,
            "timing.double_checks", "не сходится покрытие проверок BAKE")
    require(type(probes) is int and probes > 0, "timing.probe_checks", "нет проверок контрольных точек")
    frame.verify_atlas_binding(payload["atlas.i16"], payload["certified-atlas.i16"],
                               payload["uploaded-atlas.i16"])
    scene = parse_json(payload["scene.json"])
    frame.load_display(camera, scene)
    raw = payload["render-input.bin"]
    frame.verify_render_input(raw, scene, payload["rays.u32"], camera["display_words"])
    metadata_bytes = len(raw) - len(payload["rays.u32"]) - DISPLAY_BYTES
    expect(scene["scene_bytes"], metadata_bytes, "scene.scene_bytes")
    expect(len(payload["matcap.rgba"]), frame.MATCAP_SIZE**2 * 4, "matcap.rgba.size")
    transport = check_transport(timing, pixels, metadata_bytes, len(raw), tiled)
    check_shader(payload[SHADER], threads=transport.get("slab", {}).get("trace_group_threads"))
    if "slab" in transport:
        for name in SLAB_BINDINGS.values():
            check_shader(payload[name], name)
    if continuation:
        check_shader(payload[RESUME_SHADER], RESUME_SHADER, threads=transport["slab"]["trace_group_threads"])
        transfer_ms = check_time(timing, "frame_transfer_gpu_ms")
        require(math.isclose(transfer_ms, timing["frame_upload_gpu_ms"] + timing["frame_readback_gpu_ms"],
                             abs_tol=1e-9), "timing.frame_transfer_gpu_ms", "не сходится время передач")
    transport.update(atlas_bytes=len(payload["atlas.i16"]), bake_input_bytes=len(payload["bake-input.bin"]),
                     matcap_bytes=len(payload["matcap.rgba"]), shader_bytes=len(payload[SHADER]))
    return camera, scene, transport


def check_compact_pixels(data, matcap):
    palette_limits = tuple((min(matcap[channel::4]), max(matcap[channel::4])) for channel in range(3))
    display_flags = frame.REGULAR | frame.UNCERTAIN | frame.SINGULAR | frame.SHADE_VALID | frame.REP_VALID
    regularity_mask = frame.REGULAR | frame.UNCERTAIN | frame.SINGULAR
    statuses = Counter()
    for ray, (rgba, depth_bits, status_flags, marker) in enumerate(struct.iter_unpack("<4I", data)):
        path = f"viewport.pixel[{ray}]"
        expect(marker, ray + 1, path + ".marker")
        status, flags = status_flags >> 16, status_flags & 0xFFFF
        require(status < len(frame.STATUS_NAMES), path + ".status", "неизвестный статус")
        require(flags & frame.WRITTEN, path + ".written", "отсутствует флаг Written")
        expect(flags & 0xFE00, 0, path + ".reserved_flags")
        color = frame.rgba(rgba)
        expect(color[3], 255, path + ".alpha")
        if flags & frame.REP_VALID:
            require((depth_bits & 0x7F800000) != 0x7F800000, path + ".depth", "неконечная глубина")
        else:
            expect(depth_bits, 0, path + ".depth")
        if status in frame.COLORS:
            expect(flags & display_flags, 0, path + ".display_flags")
            expect(color, frame.COLORS[status], path + ".rgba")
        else:
            regularity = flags & regularity_mask
            require(regularity in (0, frame.REGULAR, frame.UNCERTAIN, frame.SINGULAR),
                    path + ".regularity", "несовместимые флаги градиента")
            if flags & frame.SHADE_VALID:
                require(flags & frame.REP_VALID and regularity == frame.REGULAR,
                        path + ".shade", "ShadeValid требует RepresentativeValid и Regular")
                require(all(lo <= value <= hi for value, (lo, hi) in zip(color, palette_limits)),
                        path + ".rgba", "цвет выходит за диапазон matcap")
            else:
                diagnostic_color = ((0, 220, 255, 255) if regularity == frame.SINGULAR else
                                    (255, 210, 0, 255) if regularity == frame.UNCERTAIN else (255, 0, 0, 255))
                expected_color = diagnostic_color if flags & frame.REP_VALID else (255, 0, 0, 255)
                expect(color, expected_color, path + ".rgba")
        statuses[frame.STATUS_NAMES[status]] += 1
    return {name: statuses[name] for name in frame.STATUS_NAMES}


def write_json(path, value):
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_text(json.dumps(value, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    temporary.replace(path)


def finalize(folder, size=frame.DEFAULT_FRAME_SIZE):
    require(size[0] * size[1] <= RESIDENT_CAP // PIXEL_BYTES,
            "size", "кадр превышает предел резидентного viewport")
    payload, hashes = read_viewport(folder)
    camera, scene, transport = check_viewport_payload(payload, size)
    expect(hashes["bake-input.bin"], FIXTURE_BAKE_SHA256, "bake-input.bin.accepted_baseline")
    frame.verify_source_identity(scene, hashes["atlas.i16"], payload["bake-input.bin"])
    _, certificate = frame.certified_atlas(scene, payload["certified-atlas.i16"])
    statuses = check_compact_pixels(payload[VIEWPORT], payload["matcap.rgba"])
    manifest = {"schema": frame.VERSION, "files": hashes, "binding": make_bindings(hashes)}
    path = folder / MANIFEST
    if path.exists():
        check_manifest(parse_json(path.read_bytes()), hashes)
    else:
        write_json(path, manifest)
    return path, {
        "transport_verified": True, "geometry_verified": False, "mode": "viewport",
        "output_schema": OUTPUT_SCHEMA, "camera": camera["name"], "width": size[0], "height": size[1],
        "pixels": transport["pixels"], "statuses": statuses, "certificate": certificate,
        "transport": transport, "source_sha256": hashes,
    }


def check_reference_proof(proof, hashes, size=frame.DEFAULT_FRAME_SIZE):
    expect(proof["schema"], frame.VERSION, "reference.verification.schema")
    expect(proof["frame_verified"], True, "reference.verification.frame_verified")
    expect(proof["source_sha256"], hashes, "reference.verification.source_sha256")
    expect(proof["pixels"], frame.checked_pixel_count(size), "reference.verification.pixels")
    if "width" in proof or "height" in proof:
        expect(proof.get("width"), size[0], "reference.verification.width")
        expect(proof.get("height"), size[1], "reference.verification.height")


def read_verified_reference(folder, size=frame.DEFAULT_FRAME_SIZE):
    payload, hashes = frame.load_dump(folder, size)
    run = parse_json(payload[RUN_STATUS])
    mode = run.get("mode", "reference")
    require(mode in ("preview", "reference"), "reference.run.mode", "ожидался preview или reference")
    expect(run.get("output_schema", "frm5"), "frm5", "reference.run.output_schema")
    expect(run["phase"], "complete", "reference.run.phase")
    proof_path = folder / REFERENCE_PROOF
    if proof_path.exists():
        check_reference_proof(parse_json(proof_path.read_bytes()), hashes, size)

    # Старый отчёт не заменяет свежую проверку геометрии и шейдинга FRM5.
    verified = frame.verify_dump(folder, size)
    expect(verified["source_sha256"], hashes, "reference.replay.source_sha256")
    return payload, verified, mode


def compare_inputs(viewport_payload, reference_payload):
    for name in SHARED_INPUTS:
        require(viewport_payload[name] == reference_payload[name], f"inputs.{name}",
                "байты viewport отличаются от проверенного FRM5")


def compare_pixels(viewport_bytes, frame_bytes, size=frame.DEFAULT_FRAME_SIZE):
    pixels = frame.checked_pixel_count(size)
    compact = frame.read_words_bytes(viewport_bytes, pixels * WORDS_PER_PIXEL, VIEWPORT)
    full = frame.read_words_bytes(frame_bytes, pixels * frame.PACKET_WORDS, FRAME)
    statuses = Counter()
    for ray in range(pixels):
        compact_base = ray * WORDS_PER_PIXEL
        base = ray * frame.PACKET_WORDS
        rgba, depth, status_flags, marker = compact[compact_base:compact_base + WORDS_PER_PIXEL]
        status, flags = full[base + FRAME_STATUS_WORD], full[base + FRAME_FLAGS_WORD]
        path = f"viewport.pixel[{ray}]"
        expect(marker, ray + 1, path + ".marker")
        require(status_flags & frame.WRITTEN, path + ".written", "отсутствует флаг Written")
        expect(status_flags, (status << 16) | flags, path + ".status_flags")
        expect(rgba, full[base + FRAME_RGBA_WORD], path + ".rgba")
        expect(depth, full[base + FRAME_DEPTH_WORD], path + ".depth_bits")
        statuses[frame.STATUS_NAMES[status]] += 1
    return {name: statuses[name] for name in frame.STATUS_NAMES}


def verify_viewport(folder, reference, size=frame.DEFAULT_FRAME_SIZE):
    pixels = frame.checked_pixel_count(size)
    viewport_payload, hashes = read_viewport(folder)
    check_manifest(parse_json((folder / MANIFEST).read_bytes()), hashes)
    _, _, transport = check_viewport_payload(viewport_payload, size)
    reference_payload, checked, reference_mode = read_verified_reference(reference, size)
    compare_inputs(viewport_payload, reference_payload)
    statuses = compare_pixels(viewport_payload[VIEWPORT], reference_payload[FRAME], size)
    expect(statuses, checked["statuses"], "viewport.statuses")
    return {
        "mode": "viewport", "output_schema": OUTPUT_SCHEMA, "camera": checked["camera"],
        "width": size[0], "height": size[1], "pixels": pixels, "output_words_per_pixel": WORDS_PER_PIXEL,
        "output_bytes": len(viewport_payload[VIEWPORT]), "statuses": statuses,
        "source_sha256": hashes, "input_files_compared": list(SHARED_INPUTS),
        **({"transport": transport} if "slab" in transport else {}),
        "reference": {"directory": str(reference.resolve()), "mode": reference_mode,
                      "frame_verified": True, "source_sha256": checked["source_sha256"]},
    }


def selftest():
    pixels = frame.checked_pixel_count(frame.DEFAULT_FRAME_SIZE)
    full = [0] * (pixels * frame.PACKET_WORDS)
    compact = [0] * (pixels * WORDS_PER_PIXEL)
    for ray in range(pixels):
        status = ray % len(frame.STATUS_NAMES)
        base = ray * frame.PACKET_WORDS
        full[base + FRAME_STATUS_WORD], full[base + FRAME_FLAGS_WORD] = status, frame.WRITTEN
        full[base + FRAME_RGBA_WORD], full[base + FRAME_DEPTH_WORD] = 0xFF112233 + ray, 0x3FA00000 + ray
        offset = ray * WORDS_PER_PIXEL
        compact[offset:offset + WORDS_PER_PIXEL] = [
            full[base + FRAME_RGBA_WORD], full[base + FRAME_DEPTH_WORD],
            (status << 16) | frame.WRITTEN, ray + 1,
        ]
    full_bytes = struct.pack(f"<{len(full)}I", *full)
    compact_bytes = struct.pack(f"<{len(compact)}I", *compact)
    expect(sum(compare_pixels(compact_bytes, full_bytes).values()), pixels, "selftest.matches")

    payload = {name: name.encode("ascii") for name in VIEWPORT_FILES}
    hashes = {name: sha256(data) for name, data in payload.items()}
    manifest = {"schema": frame.VERSION, "files": hashes, "binding": make_bindings(hashes)}
    check_manifest(manifest, hashes)
    modified = {**payload, "render-input.bin": b"altered"}
    modified_hashes = {**hashes, "render-input.bin": sha256(modified["render-input.bin"])}
    check_manifest({**manifest, "files": modified_hashes}, modified_hashes)
    proof = {"schema": frame.VERSION, "frame_verified": True, "source_sha256": hashes, "pixels": pixels}
    rejected = []

    def must_reject(name, location, action):
        try:
            action()
        except VerificationError as error:
            require(str(error).startswith(location + ":"), f"selftest.{name}", str(error))
            rejected.append(name)
        else:
            raise VerificationError(f"selftest.{name}: мутация прошла проверку")

    must_reject("altered_input_manifest", "manifest.files.render-input.bin",
                lambda: check_manifest(manifest, modified_hashes))
    must_reject("altered_input_rebound", "inputs.render-input.bin",
                lambda: compare_inputs(modified, payload))
    must_reject("stale_reference_proof", "reference.verification.source_sha256",
                lambda: check_reference_proof(proof, modified_hashes))
    for field, name, xor in ((3, "marker", 3), (2, "written", frame.WRITTEN),
                             (2, "status_flags", 1 << 16), (0, "rgba", 1), (1, "depth_bits", 1)):
        changed = bytearray(compact_bytes)
        target = (17 * WORDS_PER_PIXEL + field) * 4
        old, = struct.unpack_from("<I", changed, target)
        struct.pack_into("<I", changed, target, old ^ xor)
        must_reject("altered_" + name, f"viewport.pixel[17].{name}",
                    lambda: compare_pixels(changed, full_bytes))

    native_pixels, metadata_bytes, tile = 512 * 288, 70016, 4093
    target = native_pixels * PIXEL_BYTES
    canonical = metadata_bytes + native_pixels * RAY_BYTES + DISPLAY_BYTES
    timing = {
        TILE_REQUEST: tile, TILE_COUNT: 37, READBACK_CHUNKS: 37, MAX_TILE_PIXELS: tile,
        TARGET_BYTES: target, CANONICAL_STREAMED: True, "frame_max_dispatched_groups": 64,
        "frame_dispatch_batches": 289, "frame_upload_gpu_ms": 0.5, "frame_dispatch_gpu_ms": 100.0,
        "frame_max_batch_gpu_ms": 2.0, "frame_readback_gpu_ms": 0.2, "frame_readback_cpu_ms": 0.3,
        "frame_submit_wall_ms": 600.0,
    }
    geometry = check_transport(timing, native_pixels, metadata_bytes, canonical, tiled=True)
    expect(geometry["tail_tile_pixels"], 108, "selftest.tail")
    expect(geometry["readback_chunks"], 37, "selftest.readback_chunks")
    for field, bad in ((TILE_COUNT, 36), (READBACK_CHUNKS, 1), (TARGET_BYTES, target - 16),
                       (CANONICAL_STREAMED, False), ("frame_dispatch_batches", 1),
                       ("frame_max_dispatched_groups", 65)):
        mutated = {**timing, field: bad}
        must_reject("altered_" + field, "timing." + field,
                    lambda: check_transport(mutated, native_pixels, metadata_bytes, canonical, tiled=True))
    missing = {key: value for key, value in timing.items() if key != READBACK_CHUNKS}
    must_reject("missing_large_readback_chunks", "timing." + READBACK_CHUNKS,
                lambda: check_transport(missing, native_pixels, metadata_bytes, canonical, tiled=True))

    slab = {**timing, SLAB_SURVIVORS: 4110, SLAB_EMPTY_TILES: 35, SLAB_FULL_TILES: 1,
            SLAB_CLASSIFY_BATCHES: 37, SLAB_APPEND_BATCHES: 37, SLAB_CLASSIFY_TIME: 2.0,
            SLAB_APPEND_TIME: 1.0, SLAB_COUNTER_TIME: 0.1, "frame_dispatch_batches": 9,
            "frame_dispatch_gpu_ms": 21.0}
    checked = check_transport(slab, native_pixels, metadata_bytes, canonical, tiled=True)["slab"]
    expect(checked["trace_gpu_ms"], 18.0, "selftest.slab_trace_gpu_ms")
    expect(checked["max_classify_append_groups"], 64, "selftest.slab_groups")
    expect(checked["trace_group_threads"], 8, "selftest.slab_default_trace_threads")
    for key, bad in ((SLAB_SURVIVORS, 8190), (SLAB_SURVIVORS, True), (SLAB_EMPTY_TILES, 38),
                     (SLAB_FULL_TILES, 3), (SLAB_CLASSIFY_BATCHES, 36), (SLAB_APPEND_BATCHES, 38),
                     (SLAB_CLASSIFY_TIME, -1), (SLAB_APPEND_TIME, None), (SLAB_COUNTER_TIME, 0.3),
                     ("frame_max_dispatched_groups", 0), ("frame_max_dispatched_groups", 65),
                     ("frame_dispatch_batches", 8), ("frame_dispatch_batches", 454),
                     ("frame_dispatch_gpu_ms", 2.0), ("frame_max_batch_gpu_ms", 1.5)):
        must_reject("slab_" + key + "_" + str(bad), "timing." + key,
                    lambda: check_transport({**slab, key: bad}, native_pixels, metadata_bytes, canonical, tiled=True))
    missing_survivors = {key: value for key, value in slab.items() if key != SLAB_SURVIVORS}
    must_reject("slab_missing_marker", "timing." + SLAB_SURVIVORS,
                lambda: check_transport(missing_survivors, native_pixels, metadata_bytes, canonical, tiled=True))
    must_reject("slab_without_tiles", "timing." + TILE_REQUEST,
                lambda: check_transport(slab, native_pixels, metadata_bytes, canonical, tiled=False))
    must_reject("threads_without_slab", "timing." + TRACE_GROUP_THREADS,
                lambda: check_transport({**timing, TRACE_GROUP_THREADS: 32},
                                        native_pixels, metadata_bytes, canonical, tiled=True))
    for value in (16, 0, 32.0, True):
        must_reject("bad_trace_threads_" + str(value), "timing." + TRACE_GROUP_THREADS,
                    lambda: check_transport({**slab, TRACE_GROUP_THREADS: value},
                                            native_pixels, metadata_bytes, canonical, tiled=True))

    empty_slab = {**slab, SLAB_SURVIVORS: 0, SLAB_EMPTY_TILES: 37, SLAB_FULL_TILES: 0,
                  "frame_dispatch_batches": 0, "frame_max_dispatched_groups": 0,
                  "frame_max_batch_gpu_ms": 0.0, "frame_dispatch_gpu_ms": 3.0}
    checked = check_transport(empty_slab, native_pixels, metadata_bytes, canonical, tiled=True)["slab"]
    expect(checked["trace_gpu_ms"], 0.0, "selftest.slab_no_trace")
    checked = check_transport({**empty_slab, TRACE_GROUP_THREADS: 32},
                              native_pixels, metadata_bytes, canonical, tiled=True)["slab"]
    expect(checked["trace_group_threads"], 32, "selftest.slab_empty_32")
    for key, bad in (("frame_dispatch_batches", 1), ("frame_max_dispatched_groups", 1),
                     ("frame_dispatch_gpu_ms", 4.0), ("frame_max_batch_gpu_ms", 0.1)):
        must_reject("slab_empty_" + key, "timing." + key,
                    lambda: check_transport({**empty_slab, key: bad}, native_pixels, metadata_bytes, canonical, tiled=True))

    # Хвост из одного луча может быть полным или пустым.
    tiny = {**slab, TILE_COUNT: 3, READBACK_CHUNKS: 3, TILE_REQUEST: 8, MAX_TILE_PIXELS: 8,
            TARGET_BYTES: 17 * PIXEL_BYTES, CANONICAL_STREAMED: False, SLAB_SURVIVORS: 1,
            SLAB_EMPTY_TILES: 2, SLAB_FULL_TILES: 1, SLAB_CLASSIFY_BATCHES: 3, SLAB_APPEND_BATCHES: 3,
            "frame_dispatch_batches": 1, "frame_max_dispatched_groups": 1, "frame_dispatch_gpu_ms": 5.0}
    tiny_input = metadata_bytes + 17 * RAY_BYTES + DISPLAY_BYTES
    expect(check_transport(tiny, 17, metadata_bytes, tiny_input, tiled=True)["tail_tile_pixels"], 1,
           "selftest.slab_tail")
    must_reject("slab_impossible_full_tail", "timing." + SLAB_SURVIVORS,
                lambda: check_transport({**tiny, SLAB_SURVIVORS: 2}, 17, metadata_bytes, tiny_input, tiled=True))

    paired = {**tiny, TRACE_GROUP_THREADS: 32, "frame_prefix_batches": 1, "frame_resume_batches": 1,
              "frame_prefix_max_groups": 1, "frame_resume_max_groups": 1, "frame_dispatch_batches": 2,
              "frame_prefix_gpu_ms": 0.5, "frame_resume_gpu_ms": 1.5, "frame_max_batch_gpu_ms": 1.5}
    check_transport(paired, 17, metadata_bytes, tiny_input, tiled=True)
    for key, bad in (("frame_prefix_batches", 0), ("frame_resume_batches", 0),
                     ("frame_prefix_max_groups", 0), ("frame_resume_max_groups", 2),
                     ("frame_dispatch_batches", 1), ("frame_dispatch_gpu_ms", 4.9)):
        must_reject("continuation_" + key, "timing." + key,
                    lambda: check_transport({**paired, key: bad}, 17, metadata_bytes, tiny_input, tiled=True))

    wide_slab = {**slab, TILE_COUNT: 1, READBACK_CHUNKS: 1, TILE_REQUEST: TILE_PIXEL_LIMIT,
                 MAX_TILE_PIXELS: TILE_PIXEL_LIMIT, TARGET_BYTES: TILE_PIXEL_LIMIT * PIXEL_BYTES,
                 CANONICAL_STREAMED: False, SLAB_SURVIVORS: TILE_PIXEL_LIMIT, SLAB_EMPTY_TILES: 0,
                 SLAB_FULL_TILES: 1, SLAB_CLASSIFY_BATCHES: 1, SLAB_APPEND_BATCHES: 1,
                 "frame_dispatch_batches": 131}
    wide_input = metadata_bytes + TILE_PIXEL_LIMIT * RAY_BYTES + DISPLAY_BYTES
    checked = check_transport(wide_slab, TILE_PIXEL_LIMIT, metadata_bytes, wide_input, tiled=True)["slab"]
    expect(checked["max_classify_append_groups"], MAX_SLAB_GROUPS, "selftest.slab_wide_groups")
    must_reject("slab_wide_trace_cap", "timing.frame_dispatch_batches",
                lambda: check_transport({**wide_slab, "frame_dispatch_batches": 127}, TILE_PIXEL_LIMIT,
                                        metadata_bytes, wide_input, tiled=True))
    for groups, batches in ((16, 131), (64, 35)):
        trace32 = {**wide_slab, TRACE_GROUP_THREADS: 32, "frame_max_dispatched_groups": groups,
                   "frame_dispatch_batches": batches}
        checked = check_transport(trace32, TILE_PIXEL_LIMIT, metadata_bytes, wide_input, tiled=True)["slab"]
        expect(checked["trace_group_threads"], 32, f"selftest.slab_32x{groups}")
        expect(checked["max_classify_append_groups"], MAX_SLAB_GROUPS, f"selftest.slab_32x{groups}_independent_cap")
        minimum = ceil_div(TILE_PIXEL_LIMIT, groups * 32)
        must_reject(f"slab_32x{groups}_trace_cap", "timing.frame_dispatch_batches",
                    lambda: check_transport({**trace32, "frame_dispatch_batches": minimum - 1}, TILE_PIXEL_LIMIT,
                                            metadata_bytes, wide_input, tiled=True))

    shader = struct.pack("<4s20x3I4sIB", b"DXBC", 45, 1, 36, b"DXIL", 1, 0)
    for threads in (8, 32):
        psv = struct.pack("<I24xB11x3I", 48, 5, threads, 1, 1)
        psv_part = struct.pack("<4sI", b"PSV0", len(psv)) + psv
        shader_with_psv = struct.pack("<4s20x4I4sI4x", b"DXBC", 52 + len(psv_part), 2, 40, 52, b"DXIL", 4)
        shader_with_psv += psv_part
        check_shader(shader_with_psv, threads=threads)
        must_reject(f"slab_shader_mismatched_{threads}", SHADER + ".PSV0.numthreads",
                    lambda: check_shader(shader_with_psv, threads=32 if threads == 8 else 8))
    must_reject("slab_shader_missing_psv", SHADER + ".PSV0", lambda: check_shader(shader, threads=32))
    slab_hashes = {**hashes, **{name: sha256(shader) for name in SLAB_BINDINGS.values()}}
    slab_manifest = {**manifest, "files": slab_hashes, "binding": make_bindings(slab_hashes)}
    check_manifest(slab_manifest, slab_hashes)
    for key, name in SLAB_BINDINGS.items():
        check_shader(shader, name)
        missing_binding = {name: digest for name, digest in slab_manifest["binding"].items() if name != key}
        must_reject("slab_unbound_" + key, "manifest.binding." + key,
                    lambda: check_manifest({**slab_manifest, "binding": missing_binding}, slab_hashes))
        must_reject("slab_changed_" + key, "manifest.files." + name,
                    lambda: check_manifest(slab_manifest, {**slab_hashes, name: sha256(shader + b"\x01")}))
        must_reject("slab_bad_" + key, name + ".size", lambda: check_shader(shader[:-1], name))
    must_reject("slab_shader_files_removed", "manifest.files.slab-classify.dxil",
                lambda: check_manifest(slab_manifest, hashes))

    miss_color = 0xFF211D18
    miss = (miss_color, 0, frame.WRITTEN, 1)
    matcap = b"\x10\x20\x30\xff" * 2
    expect(check_compact_pixels(struct.pack("<4I", *miss), matcap)["Miss"], 1, "selftest.transport_pixel")
    for field, bad, diagnostic in ((0, miss_color ^ 1, "rgba"), (0, miss_color & 0x00FFFFFF, "alpha"),
                                   (1, 0x7FC00000, "depth"), (2, (5 << 16) | frame.WRITTEN, "status"),
                                   (2, frame.WRITTEN | 0x200, "reserved_flags"), (3, 0, "marker")):
        mutated = list(miss)
        mutated[field] = bad
        must_reject("transport_pixel_" + diagnostic, "viewport.pixel[0]." + diagnostic,
                    lambda: check_compact_pixels(struct.pack("<4I", *mutated), matcap))
    return rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    action = parser.add_mutually_exclusive_group(required=True)
    action.add_argument("--run", type=Path, help="каталог фактического viewport-дампа")
    action.add_argument("--finalize", type=Path, help="сформировать манифест viewport без проверки геометрии")
    action.add_argument("--selftest", action="store_true")
    parser.add_argument("--reference", type=Path, help="каталог полного дампа preview или reference")
    parser.add_argument("--size", type=frame.parse_size, default=frame.DEFAULT_FRAME_SIZE, metavar="WIDTHxHEIGHT")
    parser.add_argument("--out", type=Path, help="отдельный JSON-отчёт")
    args = parser.parse_args()
    if (args.reference is None) != (args.run is None):
        parser.error("--run и --reference должны передаваться вместе")
    if args.run and args.out is None:
        args.out = args.run / "viewport-verification.json"
    folder = args.run or args.finalize
    if args.out and folder:
        protected = {(folder / name).resolve() for name in (*VIEWPORT_FILES, *SLAB_BINDINGS.values(),
                                                            RESUME_SHADER, MANIFEST)}
        if args.reference:
            protected.update((args.reference / name).resolve()
                             for name in (*frame.FIXTURE_FILES, MANIFEST, REFERENCE_PROOF))
        if args.out.resolve() in protected or args.out.with_suffix(args.out.suffix + ".tmp").resolve() in protected:
            parser.error("--out не должен перезаписывать данные проверяемого дампа")

    report = {"schema": frame.VERSION, "viewport_verified": False}
    try:
        if args.finalize:
            manifest, transport = finalize(args.finalize, args.size)
            report.update(transport)
        elif args.selftest:
            report["selftest"] = selftest()
        else:
            report.update(verify_viewport(args.run, args.reference, args.size))
            report["viewport_verified"] = True
    except (OSError, ValueError, ArithmeticError, LookupError, TypeError, StopIteration) as error:
        report["error"] = str(error) or type(error).__name__
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        write_json(args.out, report)
    if "error" in report:
        print(f"CAMERA_VIEWPORT_OFFLINE_FAIL {report['error']}", file=sys.stderr)
        return 1
    if args.finalize:
        print(f"CAMERA_VIEWPORT_MANIFEST_WRITTEN {manifest}")
        print(f"CAMERA_VIEWPORT_TRANSPORT_PASS camera={report['camera']} pixels={report['pixels']} "
              f"statuses={report['statuses']}")
        print("CAMERA_VIEWPORT_GEOMETRY_UNCHECKED")
    elif args.selftest:
        print(f"CAMERA_VIEWPORT_SELFTEST_PASS mutations_rejected={len(report['selftest'])}")
    else:
        print(f"CAMERA_VIEWPORT_OFFLINE_PASS camera={report['camera']} pixels={report['pixels']} "
              f"reference_mode={report['reference']['mode']} statuses={report['statuses']}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
