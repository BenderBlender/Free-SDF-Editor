"""Полная независимая проверка dump геометрии и отображения кадра S5."""

import argparse
from array import array
from collections import Counter
import csv
import hashlib
from itertools import product
import json
import math
from pathlib import Path
import re
import struct
import sys
from fractions import Fraction as Q

from camera_frame_oracle import (Atlas, BRICK_NODES, BRICK_PITCH, MISSING_JOB, Segment, decode_ray,
                                exact_cell_polynomial, grid_counts, pair_atlas, trace_ray)
from check_camera_dda import VerificationError, expect, fraction64, parse_json, require, words
from check_camera_cell import affine_bounds, enclose, interval, root_before
from make_camera_dda_cases import enclosure, fraction32, make_ray
from make_cell_cases import closed_count, evaluate, sturm


FRAME_MAGIC, VERSION, PACKET_WORDS = 0x354D5246, 1, 96
SCENE_MAGIC, SCENE_HEADER_WORDS = 0x354E4353, 32
JOB_RECORD = struct.Struct("<3i5I")
SUMMARY_RECORD = struct.Struct("<2iI")
# ABI из static_assert в sdf_types.h и brick_program.h.
EDIT_BYTES, BRICK_INSTRUCTION_BYTES = 128, 20
FRAME_WIDTH, FRAME_HEIGHT = 64, 36
DEFAULT_FRAME_SIZE = (FRAME_WIDTH, FRAME_HEIGHT)
OUTPUT_CAP_BYTES = 2 * 1024 * 1024
MATCAP_SIZE = 64
MISS, HIT, COINCIDENT, UNRESOLVED, INVALID = range(5)
DDA, LOOKUP, CELL, SHADE = range(1, 5)
WRITTEN, HAS_CELL, NODES_VALID, TIME_VALID, REGULAR, UNCERTAIN, SINGULAR, SHADE_VALID, REP_VALID = (
    1 << i for i in range(9))
STATUS_NAMES = ("Miss", "Hit", "Coincident", "Unresolved", "Invalid")
COLORS = {MISS: (24, 29, 33, 255), UNRESOLVED: (255, 0, 255, 255), INVALID: (255, 64, 0, 255)}
SHADE_COLORS = {1: (255, 210, 0, 255), 2: (0, 220, 255, 255), 3: (255, 0, 0, 255)}
FIXTURE_FILES = ("atlas.i16", "scene.json", "camera.json", "rays.u32", "frame.u32",
                 "matcap.rgba", "timing.json", "run-status.json", "bake-input.bin", "render.dxil",
                 "render-input.bin", "certified-atlas.i16", "uploaded-atlas.i16")
FIXTURE_ID = "oracle_mechanic_1000_v1"
FIXTURE_RAW_SHA256 = "4b17b1f894e14e81aa7ce64ce3bb729464b2ecc29847148dc1f7a62497e0f4b9"
BASELINE = Path(__file__).resolve().parents[1] / "results/s5-resident-scene/Release"


def parse_size(text):
    match = re.fullmatch(r"0*([1-9][0-9]{0,4})x0*([1-9][0-9]{0,4})", text)
    if match is None:
        raise argparse.ArgumentTypeError("ожидался размер WIDTHxHEIGHT, например 96x54")
    size = tuple(map(int, match.groups()))
    if any(dimension > 65535 for dimension in size):
        raise argparse.ArgumentTypeError("ширина и высота должны лежать в диапазоне 1…65535")
    return size


def checked_pixel_count(size, words_per_pixel=PACKET_WORDS):
    width, height = size
    require(all(type(dimension) is int and 1 <= dimension <= 65535 for dimension in size),
            "size", "ширина и высота должны лежать в диапазоне 1…65535")
    limit = OUTPUT_CAP_BYTES // (4 * words_per_pixel)
    require(width * height <= limit, "size", f"число пикселей превышает предел {limit}")
    return width * height


def check_frame_shape(camera, run, ray_bytes, output_bytes, size, output_name,
                      words_per_pixel=PACKET_WORDS, *, output_cap_bytes=OUTPUT_CAP_BYTES):
    width, height = size
    require(all(type(dimension) is int and 1 <= dimension <= 65535 for dimension in size),
            "size", "ширина и высота должны лежать в диапазоне 1…65535")
    count = width * height
    limit = output_cap_bytes // (4 * words_per_pixel)
    require(count <= limit, "size", f"число пикселей превышает предел {limit}")
    expect(camera["width"], width, "camera.width")
    expect(camera["height"], height, "camera.height")
    expect(run["ray_count"], count, "run.ray_count")
    expect(ray_bytes, count * 8 * 4, "rays.u32.size")
    expect(output_bytes, count * words_per_pixel * 4, f"{output_name}.size")
    return count


def signed(word):
    return word - (1 << 32) if word >> 31 else word


def u32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def read_words_bytes(data, count, path):
    require(len(data) == count * 4, path, f"ожидается {count} слов little-endian u32")
    return struct.unpack(f"<{count}I", data)


def read_event(packet, offset, path):
    expect(packet[offset + 6], 1, path + ".valid")
    hi, lo, denominator = (fraction64(*packet[i:i + 2], path) for i in range(offset, offset + 6, 2))
    require(denominator > 0, path, "знаменатель события должен быть положительным")
    return (hi + lo) / denominator


def raw32_value(word, path):
    value = fraction32(word)
    require(value is not None, path, "неконечное binary32 значение")
    return value


def load_display(camera, scene):
    display = words(camera["display_words"], 13, "camera.display_words")
    expect(display[0], scene["spacing_bits"], "camera.spacing_bits")
    spacing, *basis = [raw32_value(word, "camera.display_words") for word in display]
    eye, right, up, forward = (basis[i:i + 3] for i in range(0, len(basis), 3))
    determinant = sum(right[i] * (up[j] * forward[k] - up[k] * forward[j])
                      for i, j, k in ((0, 1, 2), (1, 2, 0), (2, 0, 1)))
    require(spacing > 0 and determinant != 0, "camera.display_words", "вырожденный вид или масштаб")
    return float(spacing), tuple(map(float, eye)), tuple(tuple(map(float, row)) for row in (right, up, forward))


def ulp_distance(actual, expected):
    def rank(word):
        magnitude = word & 0x7FFFFFFF
        return -magnitude if word >> 31 else magnitude

    return abs(rank(actual) - rank(expected))


def rgba(word):
    return tuple((word >> shift) & 255 for shift in (0, 8, 16, 24))


def matcap_sample(data, normal):
    # Нормаль берётся из CPU reference, а не из проверяемого пакета.
    x, y = (MATCAP_SIZE * u - 0.5 for u in (0.5 * normal[0] + 0.5, 0.5 - 0.5 * normal[1]))
    i, j = math.floor(x), math.floor(y)
    fx, fy = x - i, y - j
    colors = [0.0, 0.0, 0.0]
    for dy, wy in ((0, 1 - fy), (1, fy)):
        v = min(MATCAP_SIZE - 1, max(0, j + dy))
        for dx, wx in ((0, 1 - fx), (1, fx)):
            u = min(MATCAP_SIZE - 1, max(0, i + dx))
            offset = 4 * (u + MATCAP_SIZE * v)
            for channel in range(3):
                colors[channel] += wx * wy * data[offset + channel]
    return tuple(math.floor(min(255, max(0, color)) + 0.5) for color in colors) + (255,)


def gradient(nodes, xyz):
    # Производная по оси есть билинейная интерполяция четырёх разностей
    # соседних узлов; конкретная форма вычисления shader здесь не нужна.
    values = []
    for axis in range(3):
        j, k = (other for other in range(3) if other != axis)
        left, right = xyz[j], xyz[k]
        values.append(sum((nodes[(1 << axis) | (u << j) | (v << k)] - nodes[(u << j) | (v << k)]) *
                          (left if u else 1 - left) * (right if v else 1 - right)
                          for u, v in product(range(2), repeat=2)))
    return tuple(values)


def exact_gradient_ranges(nodes, bounds):
    values = list(zip(*(gradient(nodes, corner) for corner in product(*bounds))))
    # Каждая компонента билинейна; экстремумы на прямоугольнике в углах.
    return tuple((min(axis), max(axis)) for axis in values)


def robust_gradient_component(nodes, bounds, axis):
    # Для диагностического Uncertain оцениваем также natural interval,
    # с консервативным запасом на округления арифметики реализации.
    j, k = (other for other in range(3) if other != axis)
    differences = [nodes[(1 << axis) | mask] - nodes[mask] for mask in (0, 1 << j, 1 << k, (1 << j) | (1 << k))]
    c, a, b, d = differences
    coefficients = c, a - c, b - c, d - a - b + c
    products = [(1, 1), bounds[j], bounds[k], (bounds[j][0] * bounds[k][0], bounds[j][1] * bounds[k][1])]
    terms = [sorted(coefficient * value for value in pair) for coefficient, pair in zip(coefficients, products)]
    lo, hi = (sum(values) for values in zip(*terms))
    # На [0,1] промежуточные суммы ограничены суммой модулей коэффициентов.
    # Этот запас больше ошибки единиц binary64 и guard шагов всех операций.
    margin = Q(sum(map(abs, coefficients)), 1 << 47) + Q(128, 1 << 1074)
    return lo > margin or hi < -margin


def dot(a, b):
    products = [x * y for x, y in zip(a, b)]
    return (products[0] + products[1]) + products[2]


def representative(bounds, lower, display):
    spacing, eye, basis = display
    local = tuple(float(lo) + (float(hi) - float(lo)) * 0.5 for lo, hi in bounds)
    lattice = tuple(base + x for base, x in zip(lower, local))
    depth = dot(tuple(spacing * x - origin for x, origin in zip(lattice, eye)), basis[2])
    return local, lattice, depth


def verify_shading(packet, nodes, local_bounds, lower, display, matcap, errors, path):
    status, stage, reason, flags = packet[2], packet[3], packet[4], packet[12]
    color = rgba(packet[66])
    if status not in (HIT, COINCIDENT):
        expect(flags & (REGULAR | UNCERTAIN | SINGULAR | SHADE_VALID | REP_VALID), 0, path + ".display.flags")
        expect(list(packet[67:74]), [0] * 7, path + ".display.empty")
        expect(color, COLORS[status], path + ".display.color")
        return

    regularity = flags & (REGULAR | UNCERTAIN | SINGULAR)
    ranges = exact_gradient_ranges(nodes, local_bounds)
    if regularity == REGULAR:
        require(any(lo > 0 or hi < 0 for lo, hi in ranges), path + ".display.regularity", "градиент не сертифицирован")
    elif regularity == SINGULAR:
        require(all(value == (0, 0) for value in ranges), path + ".display.regularity", "градиент не тождественно нулевой")
    else:
        expect(regularity, UNCERTAIN, path + ".display.regularity")
        require(len(set(nodes)) > 1 and not any(robust_gradient_component(nodes, local_bounds, axis) for axis in range(3)),
                path + ".display.regularity", "необоснованная неопределённость normal")

    spacing, _, basis = display
    local, lattice, depth = representative(local_bounds, lower, display)
    require(flags & REP_VALID, path + ".display.representative_valid", "отсутствует конечный representative/depth")
    for field, actual, expected in (("depth", packet[67:68], (depth,)), ("representative", packet[71:74], lattice)):
        for actual_word, reference in zip(actual, expected):
            raw32_value(actual_word, path + ".display." + field)
            delta = ulp_distance(actual_word, u32_bits(reference))
            errors[field + "_ulp"] = max(errors[field + "_ulp"], delta)
            require(delta <= 2, path + ".display." + field, f"отклонение {delta} ULP превышает 2")

    if regularity == REGULAR:
        world = tuple(g / spacing for g in gradient(nodes, local))
        view = tuple(dot(world, axis) for axis in basis)
        scale = max(map(abs, view))
        require(scale > 0 and math.isfinite(scale), path + ".display.normal", "некорректный конечный градиент")
        scaled = tuple(v / scale for v in view)
        length = math.hypot(*scaled)
        normal = tuple(v / length for v in scaled)
        expect(stage, CELL, path + ".display.stage")
        require(flags & SHADE_VALID, path + ".display.flags", "нет ShadeValid")
        actual = [float(raw32_value(word, path + ".display.normal")) for word in packet[68:71]]
        delta = max(abs(a - b) for a, b in zip(actual, normal))
        errors["normal_abs"] = max(errors["normal_abs"], delta)
        require(delta <= 2e-5, path + ".display.normal", f"отклонение компоненты {delta:g} превышает 2e-5")
        expected_color = matcap_sample(matcap, normal)
        delta = max(abs(a - b) for a, b in zip(color[:3], expected_color[:3]))
        errors["matcap_rgb_byte"] = max(errors["matcap_rgb_byte"], delta)
        require(delta <= 2, path + ".display.matcap", f"отклонение RGB {delta} превышает 2")
        expect(color[3], 255, path + ".display.alpha")
    else:
        expect(stage, SHADE, path + ".display.stage")
        expect(reason, 1 if regularity == UNCERTAIN else 2, path + ".display.reason")
        expect(flags & SHADE_VALID, 0, path + ".display.flags")
        expect(list(packet[68:71]), [0] * 3, path + ".display.empty_normal")
        expect(color, SHADE_COLORS[reason], path + ".display.diagnostic")


def certified_atlas(scene, raw):
    """Проверить snapshot целиком, включая брики, которых не коснётся кадр."""
    expect(scene["schema"], VERSION, "scene.schema")
    lower, upper = scene["lower"], scene["upper"]
    first, extents = scene["first_brick"], scene["grid_extent"]
    expect(len(first), 3, "scene.first_brick")
    require(all(type(item) is int for item in first), "scene.first_brick", "ожидаются целые координаты")
    counts = grid_counts(lower, upper, BRICK_PITCH)
    expect(extents, list(counts), "scene.grid_extent")
    expect(lower, [BRICK_PITCH * i for i in first], "scene.lower")
    atlas = Atlas(lower, upper, scene["atlas_extent"], scene["lookup"], scene["jobs"], raw, scene["summaries"])
    require(all(x % BRICK_NODES == 0 for x in atlas.extent), "scene.atlas_extent", "неполный physical slot")
    jobs, slots, lattice = set(), set(), {}
    nx, ny, nz = counts
    for iz, iy, ix in product(range(nz), range(ny), range(nx)):
        key = ix, iy, iz
        job_id = atlas.lookup[ix + nx * (iy + ny * iz)]
        if job_id == MISSING_JOB:
            continue
        base = tuple(lo + BRICK_PITCH * i for lo, i in zip(lower, key))
        brick = atlas.brick(Segment(key, base, (Q(0), Q(1))))
        job = atlas.jobs[brick.job]
        slot = tuple(x // BRICK_NODES for x in job["atlas_base"])
        require(brick.job not in jobs and slot not in slots, "scene.ownership", f"повторный job или slot {brick.job}")
        for name in ("program_offset", "program_count"):
            value = job[name]
            require(type(value) is int and 0 <= value <= MISSING_JOB, "scene.jobs." + name, "ожидается uint32")
        jobs.add(brick.job)
        slots.add(slot)
        lattice[key] = brick.values
    expect(len(jobs), len(atlas.jobs), "scene.jobs.references")

    # Ровно 13 направлений соседства, нули смещения оставляют общую ось.
    # Ребро и угол также проверяются, в том числе если между ними есть дыры.
    directions = [delta for delta in product((-1, 0, 1), repeat=3) if delta > (0, 0, 0)]
    shared = 0
    for key, base_values in lattice.items():
        for delta in directions:
            neighbor = tuple(i + shift for i, shift in zip(key, delta))
            adjacent = lattice.get(neighbor)
            if adjacent is None:
                continue
            coordinates = [range(BRICK_NODES) if shift == 0 else (7 if shift == 1 else 0,) for shift in delta]
            for xyz in product(*coordinates):
                adjacent_xyz = tuple(i - BRICK_PITCH * shift for i, shift in zip(xyz, delta))
                a = xyz[0] + 8 * xyz[1] + 64 * xyz[2]
                b = adjacent_xyz[0] + 8 * adjacent_xyz[1] + 64 * adjacent_xyz[2]
                expect(base_values[a], adjacent[b], f"scene.shared_node[{key},{neighbor},{xyz}]")
                shared += 1

    width, height, depth = atlas.extent
    unused = 0
    for sz, sy, sx in product(range(depth // 8), range(height // 8), range(width // 8)):
        if (sx, sy, sz) in slots:
            continue
        for z, y in product(range(8), repeat=2):
            start = 8 * sx + width * (8 * sy + y + height * (8 * sz + z))
            require(all(value == -32768 for value in atlas.raw_values[start:start + 8]), "scene.unused", "нет sentinel")
        unused += 512
    return atlas, {"jobs": len(jobs), "shared_node_pairs": shared, "unused_nodes": unused}


def locate_cell(packet, trace, path):
    flags = packet[12]
    if not flags & HAS_CELL:
        expect(flags & NODES_VALID, 0, path + ".nodes_flag")
        expect(list(packet[14:17] + packet[49:66] + packet[74:82]), [0] * 28, path + ".empty_cell")
        return None, None, None
    lower = tuple(map(signed, packet[14:17]))
    entry, exit_ = read_event(packet, 49, path + ".entry"), read_event(packet, 56, path + ".exit")
    cell_index = next((i for i, visit in enumerate(trace.cells)
                       if visit.job == packet[7] and visit.segment.lower == lower), None)
    require(cell_index is not None, path + ".prefix.cell", "ячейка вне точного префикса")
    cell = trace.cells[cell_index]
    expect((entry, exit_), cell.segment.interval, path + ".cell.events")
    if flags & NODES_VALID:
        expect(tuple(map(signed, packet[74:82])), cell.nodes, path + ".cell.nodes")
    else:
        expect(list(packet[74:82]), [0] * 8, path + ".cell.empty_nodes")
    brick_index = next(i for i, visit in enumerate(trace.bricks) if visit.job == cell.job)
    return cell_index, brick_index, cell


def verify_region(packet, raw_ray, cell, polynomial, tau, path):
    status, stage = packet[2:4]
    reason = packet[5] if stage == SHADE else packet[4]
    start, end = cell.segment.interval
    local = interval(packet, 17, path + ".local_u")
    lo, hi = local
    require(0 <= lo <= hi <= 1, path + ".local_u", "локальный интервал вне [0,1]")
    if status == HIT:
        require(polynomial, path + ".first_root", "нулевой полином объявлен Hit")
        sequence = sturm(polynomial)
        require(not root_before(sequence, lo) and closed_count(sequence, lo, hi) > 0,
                path + ".first_root", "интервал пропустил первый корень")
        require(hi - lo <= Q(1, 1 << tau), path + ".local_u", "интервал шире допуска tau")
        require(reason in (1, 2), path + ".cell.reason", "неизвестная причина попадания")
        if reason == 1:
            require(evaluate(polynomial, lo) * evaluate(polynomial, hi) < 0,
                    path + ".cell.crossing", "нет строгой смены знака")
    elif status == COINCIDENT:
        require(not polynomial, path + ".coincident", "полином не нулевой")
        expect(reason, 0, path + ".cell.reason")
        expect(local, (Q(0), Q(1)), path + ".coincident.local_u")
        local = (Q(0), Q(0))
    elif polynomial:
        require(not root_before(sturm(polynomial), lo), path + ".first_root", "отказ после необработанного корня")
    else:
        expect(lo, Q(0), path + ".first_root")

    provenance = packet[63]
    if status == COINCIDENT or status == HIT and reason == 2:
        root_u = local[0]
        expect(local[1], root_u, path + ".provenance.u_point")
        expect(provenance, 1 if root_u == 0 else 2 if root_u == 1 else 3, path + ".provenance.kind")
        expect(fraction64(*packet[64:66], path + ".provenance.u"), root_u, path + ".provenance.u")
    else:
        expect(list(packet[63:66]), [0] * 3, path + ".provenance.empty")

    time = affine_bounds(start, end, local)
    enclose(interval(packet, 21, path + ".time"), *time, path + ".time")
    ray = decode_ray(raw_ray)
    bounds = []
    for axis, (origin, direction, base) in enumerate(zip(ray.origin, ray.direction, cell.segment.lower)):
        world = tuple(origin + direction * t for t in time)
        local_position = interval(packet, 25 + 4 * axis, path + ".local_position")
        require(0 <= local_position[0] <= local_position[1] <= 1, path + ".local_position", "enclosure вне unit cell")
        enclose(local_position, *(p - base for p in world), path + ".local_position")
        enclose(interval(packet, 37 + 4 * axis, path + ".lattice_position"), *world, path + ".lattice_position")
        bounds.append(local_position)
    return bounds


def verify_ray_packet(packet, raw_ray, atlas, ray_index, tau, display, matcap, errors):
    path = f"pixel[{ray_index}]"
    expect(tuple(packet[:2]), (FRAME_MAGIC, VERSION), path + ".header")
    expect(packet[6], ray_index, path + ".ray_index")
    expect(list(packet[82:]), [0] * 14, path + ".reserved")
    flags = packet[12]
    require(flags & WRITTEN and flags < 1 << 9, path + ".flags", "неинициализированный пакет или reserved bit")
    status, stage, reason, detail = packet[2:6]
    require(status in range(5) and stage in range(1, 5), path + ".status_stage", "неизвестный status/stage")
    require(packet[13] in (0, 1), path + ".enclosure_valid", "ожидается bool")
    require(packet[10] <= packet[9] * 1024 and packet[11] <= 48, path + ".search", "выход за пределы счётчиков")
    trace = trace_ray(raw_ray, atlas)
    cell_index, brick_index, cell = locate_cell(packet, trace, path)
    local_bounds = None
    if status in (HIT, COINCIDENT) or status == UNRESOLVED and stage == CELL:
        require(cell is not None and flags & NODES_VALID, path + ".prefix", "потеряна ячейка или узлы")
        expect(packet[8], brick_index + 1, path + ".prefix.bricks")
        prepared_failed = status == UNRESOLVED and reason in (120, 121, 122)
        expect(packet[9], cell_index + int(not prepared_failed), path + ".prefix.cells")
        if status in (HIT, COINCIDENT):
            expect(STATUS_NAMES[status], trace.status, path + ".status")
            expect(cell_index, len(trace.cells) - 1, path + ".prefix.first_root_cell")
            require(stage in (CELL, SHADE) and packet[13], path + ".prefix.status", "нет геометрии разрешённого ответа")
            if stage == CELL:
                expect(detail, 0, path + ".detail")
            polynomial = trace.polynomial
        else:
            require(reason in (20, 21, 22, 23, 120, 121, 122, 123), path + ".cell.reason", "неизвестная причина отказа")
            polynomial = exact_cell_polynomial(decode_ray(raw_ray), cell.segment, cell.nodes)
            if reason not in (120, 121):
                expect(detail, 0, path + ".detail")
        if packet[13]:
            require(flags & TIME_VALID, path + ".time.flag", "нет globalTimeValid")
            local_bounds = verify_region(packet, raw_ray, cell, polynomial, tau, path)
        else:
            require(prepared_failed or reason == 123, path + ".enclosure_valid", "потеряна область поиска")
            expect(list(packet[25:49]), [0] * 24, path + ".empty_position")
            expect(list(packet[63:66]), [0] * 3, path + ".provenance.empty")
            lo, hi = interval(packet, 17, path + ".local_u")
            require(0 <= lo <= hi <= 1, path + ".local_u", "область отказа вне [0,1]")
            if polynomial:
                require(not root_before(sturm(polynomial), lo), path + ".first_root", "корень предшествует отказу")
            else:
                expect(lo, Q(0), path + ".first_root")
            if flags & TIME_VALID:
                enclose(interval(packet, 21, path + ".time"), *affine_bounds(*cell.segment.interval, (lo, hi)), path + ".time")
            else:
                expect(list(packet[21:25]), [0] * 4, path + ".empty_time")
    else:
        expect(STATUS_NAMES[status], trace.status, path + ".status")
        expected = {"Outside": (DDA, 1), "Finished": (DDA, 3), "Grazing": (DDA, 2), "Missing": (LOOKUP, 1),
                    "Metadata": (LOOKUP, 2), "SnapshotBinding": (LOOKUP, 3), "RawCode": (LOOKUP, 4), "Ray": (DDA, 10)}
        expect((stage, reason), expected[trace.reason], path + ".stage_reason")
        expect(detail, 0, path + ".detail")
        expect(packet[8], len(trace.bricks), path + ".prefix.bricks")
        expect(packet[9], len(trace.cells), path + ".prefix.cells")
        expect(packet[13], 0, path + ".enclosure_valid")
        expect(list(packet[17:21] + packet[25:49] + packet[63:66]), [0] * 31, path + ".empty_region")
        if cell is not None:
            require(status == MISS, path + ".prefix.cell", "отказ до child содержит ячейку")
            expect(cell_index, len(trace.cells) - 1, path + ".prefix.last_cell")
            require(flags & NODES_VALID, path + ".prefix.nodes", "утеряны debug-узлы")
        else:
            expect(packet[7], MISSING_JOB, path + ".empty_job")
        if flags & TIME_VALID:
            require(trace.refusal_region is not None and status == UNRESOLVED, path + ".time.flag", "лишний time interval")
            enclose(interval(packet, 21, path + ".time"), *trace.refusal_region, path + ".time")
        else:
            expect(list(packet[21:25]), [0] * 4, path + ".empty_time")
    verify_shading(packet, cell.nodes if cell else (), local_bounds, cell.segment.lower if cell else (),
                   display, matcap, errors, path)
    return STATUS_NAMES[status], stage, reason


def verify_render_input(raw, scene, rays, display_words):
    path = "render-input.bin"
    header_size = SCENE_HEADER_WORDS * 4
    require(len(raw) >= header_size, path, "неполный заголовок")
    header = struct.unpack_from(f"<{SCENE_HEADER_WORDS}I", raw)
    expect(header[:2], (SCENE_MAGIC, VERSION), path + ".header")
    expect(header[23:], (0,) * 9, path + ".reserved")
    jobs, lookup, summaries = (scene[key] for key in ("jobs", "lookup", "summaries"))
    expect(len(summaries), len(jobs), path + ".summary_count")
    expect(header[3:5], (len(jobs), len(lookup)), path + ".counts")
    jobs_offset = header_size
    lookup_offset = jobs_offset + len(jobs) * JOB_RECORD.size
    summaries_offset = lookup_offset + len(lookup) * 4
    scene_size = summaries_offset + len(summaries) * SUMMARY_RECORD.size
    expect(header[2], scene_size, path + ".sceneBytes")
    expect(header[5:8], (jobs_offset, lookup_offset, summaries_offset), path + ".table_offsets")
    for index, key, is_signed in ((8, "first_brick", True), (11, "grid_extent", False),
                                  (14, "lower", True), (17, "upper", True), (20, "atlas_extent", False)):
        vector = header[index:index + 3]
        expect(list(map(signed, vector)) if is_signed else list(vector), scene[key], path + "." + key)

    display = words(display_words, 13, "camera.display_words")
    display_offset = scene_size + len(rays)
    expect(len(raw), display_offset + len(display) * 4, path + ".length")
    for index, job in enumerate(jobs):
        actual = JOB_RECORD.unpack_from(raw, jobs_offset + index * JOB_RECORD.size)
        expected = (*job["lattice_base"], job["program_offset"], *job["atlas_base"], job["program_count"])
        expect(actual, expected, f"{path}.jobs[{index}]")
    actual_lookup = struct.unpack_from(f"<{len(lookup)}I", raw, lookup_offset)
    for index, (actual, expected) in enumerate(zip(actual_lookup, lookup)):
        expect(actual, expected, f"{path}.lookup[{index}]")
    for index, summary in enumerate(summaries):
        actual = SUMMARY_RECORD.unpack_from(raw, summaries_offset + index * SUMMARY_RECORD.size)
        for value, key in zip(actual, ("minimum", "maximum", "sign")):
            expect(value, summary[key], f"{path}.summaries[{index}].{key}")
    require(raw[scene_size:display_offset] == rays, path + ".rays", "сырые лучи отличаются от rays.u32")
    expect(struct.unpack_from("<13I", raw, display_offset), tuple(display), path + ".display_words")


def verify_atlas_binding(captured, certified, readback):
    require(captured == certified, "certified-atlas.i16", "сертифицированный снимок отличается от atlas.i16")
    require(certified == readback, "uploaded-atlas.i16", "GPU readback отличается от certified-atlas.i16")


def load_dump(folder, size=DEFAULT_FRAME_SIZE):
    checked_pixel_count(size)
    manifest = parse_json((folder / "source-sha256.json").read_bytes())
    expect(manifest["schema"], VERSION, "manifest.schema")
    payload = {}
    hashes = {}
    for name in FIXTURE_FILES:
        data = (folder / name).read_bytes()
        digest = hashlib.sha256(data).hexdigest()
        expect(manifest["files"][name], digest, f"manifest.files.{name}")
        payload[name], hashes[name] = data, digest
    binding = manifest["binding"]
    verify_atlas_binding(payload["atlas.i16"], payload["certified-atlas.i16"], payload["uploaded-atlas.i16"])
    expect(binding["captured_raw"], hashes["atlas.i16"], "manifest.binding.captured_raw")
    expect(binding["certified_raw"], hashes["certified-atlas.i16"], "manifest.binding.certified_raw")
    for key in ("uploaded_raw", "readback_raw"):
        expect(binding[key], hashes["uploaded-atlas.i16"], f"manifest.binding.{key}")
    expect(binding["program"], hashes["bake-input.bin"], "manifest.binding.program")
    expect(binding["shader_bytecode"], hashes["render.dxil"], "manifest.binding.shader_bytecode")
    expect(payload["render.dxil"][:4], b"DXBC", "render.dxil.magic")

    run = parse_json(payload["run-status.json"])
    expect(run["schema"], VERSION, "run.schema")
    expect(run["complete"], True, "run.complete")
    expect(run["raw_upload_equal"], True, "run.raw_upload_equal")
    check_frame_shape(parse_json(payload["camera.json"]), run, len(payload["rays.u32"]),
                      len(payload["frame.u32"]), size, "frame.u32")
    expect(run["native_exit_code"], 0, "run.native_exit_code")
    require(type(run["sourcechecks_count"]) is int and run["sourcechecks_count"] > 0,
            "run.sourcechecks_count", "нет исходных проверок BAKE")
    expect(run["sourcechecks_failed"], 0, "run.sourcechecks_failed")
    return payload, hashes


def verify_source_identity(scene, raw_sha, bake_bytes):
    expect(scene["fixture_id"], FIXTURE_ID, "scene.fixture_id")
    expect(raw_sha, FIXTURE_RAW_SHA256, "atlas.i16.accepted_baseline")
    meta = parse_json((BASELINE / "atlas.json").read_bytes())
    for spec, baseline in (("first_brick", "first_brick"), ("grid_extent", "world_grid"), ("atlas_extent", "extent")):
        expect(scene[spec], meta[baseline], f"scene.{spec}.accepted_baseline")
    expect(scene["spacing_bits"], u32_bits(meta["spacing"]), "scene.spacing_bits.accepted_baseline")
    with (BASELINE / "programs.csv").open(encoding="utf-8", newline="") as source:
        rows = list(csv.DictReader(source))
    expect(len(rows), 1456, "baseline.program_count")
    expect(len(scene["jobs"]), len(rows), "scene.jobs.count")
    # BAKE pack: 1000 Edit*128, затем BrickInstruction*20, AtlasBakeJob*32 и samples.
    program_offset = 1000 * EDIT_BYTES
    job_table = program_offset + sum(int(row["instructions"]) for row in rows) * BRICK_INSTRUCTION_BYTES
    require(job_table + JOB_RECORD.size * len(rows) <= len(bake_bytes), "bake-input.bin", "неполная таблица job")
    gx, gy, _ = meta["slot_grid"]
    for index, (row, job) in enumerate(zip(rows, scene["jobs"])):
        path = f"scene.jobs[{index}]"
        expect(int(row["job"]), index, "baseline.job_index")
        count = int(row["instructions"])
        lower = [int(row[f"b{axis}"]) * BRICK_PITCH for axis in "xyz"]
        atlas_base = [int(row[f"s{axis}"]) * BRICK_NODES for axis in "xyz"]
        slot = (37 * index + 17) % len(rows)
        expect(atlas_base, [BRICK_NODES * coord for coord in (slot % gx, slot // gx % gy, slot // (gx * gy))],
               path + ".accepted_permutation")
        for field, value in (("lattice_base", lower), ("atlas_base", atlas_base),
                             ("program_offset", program_offset), ("program_count", count)):
            expect(job[field], value, path + "." + field)
        baked_job = JOB_RECORD.unpack_from(bake_bytes, job_table + JOB_RECORD.size * index)
        expect(baked_job, (*lower, program_offset, *atlas_base, count), f"bake-input.bin.jobs[{index}]")
        program_offset += count * BRICK_INSTRUCTION_BYTES


def verify_dump(folder, size=DEFAULT_FRAME_SIZE):
    payload, hashes = load_dump(folder, size)
    scene, camera = (parse_json(payload[key]) for key in ("scene.json", "camera.json"))
    expect(camera["schema"], VERSION, "camera.schema")
    width, height = size
    tau = camera["tau_power"]
    require(type(tau) is int and 12 <= tau <= 24, "camera.tau_power", "tau_power вне [12,24]")
    require(type(camera["name"]) is str and bool(camera["name"]) and type(camera["construction"]) is dict,
            "camera.construction", "нет параметров исходной камеры")
    display = load_display(camera, scene)
    verify_source_identity(scene, hashes["atlas.i16"], payload["bake-input.bin"])
    atlas, certificate = certified_atlas(scene, payload["certified-atlas.i16"])
    rays = read_words_bytes(payload["rays.u32"], width * height * 8, "rays.u32")
    verify_render_input(payload["render-input.bin"], scene, payload["rays.u32"], camera["display_words"])
    output = read_words_bytes(payload["frame.u32"], width * height * PACKET_WORDS, "frame.u32")
    matcap = payload["matcap.rgba"]
    expect(len(matcap), MATCAP_SIZE**2 * 4, "matcap.rgba")
    require(isinstance(parse_json(payload["timing.json"]), dict), "timing.json", "ожидается JSON object")
    errors = Counter()
    outcomes, stages = Counter(), Counter()
    for index in range(width * height):
        packet = output[index * PACKET_WORDS:(index + 1) * PACKET_WORDS]
        raw_ray = rays[index * 8:(index + 1) * 8]
        status, stage, reason = verify_ray_packet(packet, raw_ray, atlas, index, tau, display, matcap, errors)
        outcomes[status] += 1
        stages[f"{status}/{stage}/{reason}"] += 1
    return {"camera": camera["name"], "width": width, "height": height, "pixels": width * height,
            "source_sha256": hashes, "certificate": certificate,
            "statuses": {key: outcomes[key] for key in STATUS_NAMES}, "status_stage_reason": dict(sorted(stages.items())),
            "max_display_errors": {key: errors[key] for key in ("representative_ulp", "depth_ulp", "normal_abs", "matcap_rgb_byte")}}


def upload_selftest(scene, camera, ray, atlas_bytes):
    # Один прямой wire fixture: 128-byte header, job32, lookup4 и summary12.
    ray_words = [*ray["origin"], *ray["direction"], ray["near_bits"], ray["far_bits"]]
    rays = struct.pack("<8I", *ray_words)
    words = (SCENE_MAGIC, 1, 176, 1, 1, 128, 160, 164,
             0, 0, 0, 1, 1, 1, 0, 0, 0, 7, 7, 7, 8, 8, 8, *((0,) * 9))
    raw = (struct.pack("<32I", *words) + bytes(36) + struct.pack("<2iI", -1, 13, 0)
           + rays + struct.pack("<13I", *camera["display_words"]))
    verify_render_input(raw, scene, rays, camera["display_words"])
    verify_atlas_binding(atlas_bytes, atlas_bytes, atlas_bytes)

    def corrupted(offset):
        changed = bytearray(raw)
        changed[offset] ^= 1
        return bytes(changed)

    mutations = (
        ("uploaded_scene_length", ".sceneBytes", corrupted(8)),
        ("uploaded_metadata_bounds", ".lower", corrupted(56)),
        ("uploaded_header_reserved", ".reserved", corrupted(92)),
        ("uploaded_job", ".jobs[0]", corrupted(128)),
        ("uploaded_lookup", ".lookup[0]", corrupted(160)),
        ("uploaded_summary", ".summaries[0]", corrupted(164)),
        ("uploaded_ray", ".rays", corrupted(176)),
        ("uploaded_display_tail", ".display_words", corrupted(len(raw) - 1)),
        ("uploaded_extra_tail_byte", ".length", raw + b"\0"),
    )
    rejected = []
    for name, diagnostic, altered in mutations:
        try:
            verify_render_input(altered, scene, rays, camera["display_words"])
        except VerificationError as error:
            require(diagnostic in str(error), "selftest." + name, f"иной отказ: {error}")
            rejected.append(name)
        else:
            raise VerificationError("selftest." + name + ": испорченный вход принят")

    altered = bytes([atlas_bytes[0] ^ 1]) + atlas_bytes[1:]
    for name, path, certified, readback in (
        ("certified_atlas_difference", "certified-atlas.i16", altered, atlas_bytes),
        ("uploaded_atlas_difference", "uploaded-atlas.i16", atlas_bytes, altered),
    ):
        try:
            verify_atlas_binding(atlas_bytes, certified, readback)
        except VerificationError as error:
            require(path in str(error), "selftest." + name, f"иной отказ: {error}")
            rejected.append(name)
        else:
            raise VerificationError("selftest." + name + ": несовпавший атлас принят")
    return rejected


def selftest():
    # Один проверяемый packet, не dump законченного кадра и не результат GPU.
    values = array("h", (2 * x - 1 for z, y, x in product(range(8), repeat=3)))
    if sys.byteorder != "little":
        values.byteswap()
    scene = {"schema": 1, "lower": [0, 0, 0], "upper": [7, 7, 7], "first_brick": [0, 0, 0],
             "grid_extent": [1, 1, 1], "atlas_extent": [8, 8, 8], "lookup": [0], "spacing_bits": u32_bits(1),
             "jobs": [{"lattice_base": [0, 0, 0], "atlas_base": [0, 0, 0], "program_offset": 0, "program_count": 0}],
             "summaries": [{"minimum": -1, "maximum": 13, "sign": 0}]}
    camera = {"display_words": list(map(u32_bits, (1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1)))}
    display = load_display(camera, scene)
    atlas, certificate = certified_atlas(scene, values.tobytes())
    expect(certificate, {"jobs": 1, "shared_node_pairs": 0, "unused_nodes": 0}, "selftest.scene")
    raw_ray = make_ray((0, .25, .25), (3, 0, 0), 0, 1)
    upload_rejected = upload_selftest(scene, camera, raw_ray, values.tobytes())
    matcap = bytes(channel for y, x in product(range(64), repeat=2) for channel in (x, y, (x + y) // 2, 255))
    expect(matcap_sample(matcap, (1, 0, 0)), (63, 32, 47, 255), "selftest.matcap.clamp")
    expect(matcap_sample(matcap, (0, 1, 0)), (32, 0, 16, 255), "selftest.matcap.v_orientation")
    packet = [0] * PACKET_WORDS
    packet[:14] = [FRAME_MAGIC, VERSION, HIT, CELL, 2, 0, 0, 0, 1, 1, 2, 1,
                   WRITTEN | HAS_CELL | NODES_VALID | TIME_VALID | REGULAR | SHADE_VALID | REP_VALID, 1]

    def set_doubles(offset, *numbers):
        for i, number in enumerate(numbers):
            packet[offset + 2 * i:offset + 2 * i + 2] = struct.unpack("<II", struct.pack("<d", number))

    set_doubles(17, .5, .5)
    set_doubles(21, *enclosure(Q(1, 6)))
    set_doubles(25, .5, .5, .25, .25, .25, .25)
    set_doubles(37, .5, .5, .25, .25, .25, .25)
    set_doubles(49, 0, 0, 1)
    set_doubles(56, 1, 0, 3)
    packet[55] = packet[62] = 1
    packet[63] = 3
    set_doubles(64, .5)
    packet[66] = sum(value << (8 * i) for i, value in enumerate(matcap_sample(matcap, (1, 0, 0))))
    packet[67:74] = list(map(u32_bits, (.25, 1, 0, 0, .5, .25, .25)))
    packet[74:82] = [0xFFFFFFFF, 1] * 4

    def verify_synthetic(candidate):
        return verify_ray_packet(candidate, raw_ray, atlas, 0, 20, display, matcap, Counter())

    expect(verify_synthetic(packet), ("Hit", CELL, 2), "selftest.packet")
    outside = make_ray((-2, .25, .25), (-1, 0, 0), 0, 2)
    miss = [0] * PACKET_WORDS
    miss[:13] = [FRAME_MAGIC, VERSION, MISS, DDA, 1, 0, 0, MISSING_JOB, 0, 0, 0, 0, WRITTEN]
    miss[66] = 0xFF211D18
    expect(verify_ray_packet(miss, outside, atlas, 0, 20, display, matcap, Counter()), ("Miss", DDA, 1), "selftest.miss")
    missing_atlas = pair_atlas((0, MISSING_JOB), lambda x, y, z: x - 7)
    backward = make_ray((15, .25, .25), (-1, 0, 0), 0, 20)
    missing = [0] * PACKET_WORDS
    missing[:13] = [FRAME_MAGIC, VERSION, UNRESOLVED, LOOKUP, 1, 0, 0, MISSING_JOB, 1, 0, 0, 0, WRITTEN | TIME_VALID]
    missing[21:25] = list(struct.unpack("<4I", struct.pack("<dd", 1, 8)))
    missing[66] = 0xFFFF00FF
    expect(verify_ray_packet(missing, backward, missing_atlas, 0, 20, display, matcap, Counter()),
           ("Unresolved", LOOKUP, 1), "selftest.missing")
    mutations = [
        ("unwritten", "flags", 12, packet[12] ^ WRITTEN), ("incorrect_index", "ray_index", 6, 1),
        ("stale_reserved", "reserved", 95, 1), ("skipped_prefix", "prefix.cells", 9, 2),
        ("corrupted_raw_node", ".nodes", 74, 0), ("changed_symbolic_exit", "cell.events", 56, 1),
        ("wrong_first_root", "first_root", (18, 20), 0x3FE80000),
        ("rounded_time_point", ".time", 23, packet[23] - 1),
        ("provenance_dyadic", "provenance.u", 64, 1),
        ("root_without_enclosure", "prefix.status", 13, 0),
        ("depth_is_t", ".depth", 67, u32_bits(1 / 6)), ("wrong_representative", ".representative", 71, u32_bits(.51)),
        ("wrong_normal", ".normal", 68, u32_bits(-1)), ("wrong_matcap", ".matcap", 66, 0xFF000000),
        ("false_singularity", ".regularity", 12, packet[12] ^ (REGULAR | SINGULAR)),
        ("false_uncertainty", ".regularity", 12, packet[12] ^ (REGULAR | UNCERTAIN)),
    ]
    rejected = []
    for name, diagnostic, offset, value in mutations:
        changed = list(packet)
        for index in offset if isinstance(offset, tuple) else (offset,):
            changed[index] = value
        try:
            verify_synthetic(changed)
        except VerificationError as error:
            require(diagnostic in str(error), "selftest." + name, f"иной отказ: {error}")
            rejected.append(name)
        else:
            raise VerificationError("selftest." + name + ": испорченный пакет принят")
    try:
        read_words_bytes(b"\0" * 383, PACKET_WORDS, "selftest.short_packet")
    except VerificationError:
        rejected.append("truncated_packet")
    else:
        raise VerificationError("selftest: короткий пакет принят")

    # Повреждаем узел шва, сохраняя min/max обоих бриков.
    scene.update(upper=[14, 7, 7], grid_extent=[2, 1, 1], atlas_extent=[16, 8, 8], lookup=[0, 1])
    scene["jobs"].append({"lattice_base": [7, 0, 0], "atlas_base": [8, 0, 0], "program_offset": 0, "program_count": 0})
    scene["summaries"] = [{"minimum": 0, "maximum": 7, "sign": 0}] * 2
    packed = bytearray().join(struct.pack("<h", y) for z, y, x in product(range(8), range(8), range(16)))
    _, certificate = certified_atlas(scene, packed)
    expect(certificate["shared_node_pairs"], 64, "selftest.shared_node_pairs")
    struct.pack_into("<h", packed, 2 * (16 + 8), 2)
    try:
        certified_atlas(scene, packed)
    except VerificationError as error:
        require("shared_node" in str(error), "selftest.seam", str(error))
        rejected.append("corrupted_seam")
    else:
        raise VerificationError("selftest: повреждённый шов принят")
    return rejected + upload_rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--size", type=parse_size, default=DEFAULT_FRAME_SIZE, metavar="WIDTHxHEIGHT")
    parser.add_argument("--run", type=Path, help="папка полной выгрузки camera frame")
    parser.add_argument("--out", type=Path, help="JSON со сводкой проверки")
    parser.add_argument("--selftest", action="store_true", help="офлайн-проверки отдельных пакетов и сертификата")
    args = parser.parse_args()
    if not (args.run or args.selftest):
        parser.error("требуется --run или --selftest")
    if args.out and args.run and args.out.resolve() in {args.run.resolve() / name for name in (*FIXTURE_FILES, "source-sha256.json")}:
        parser.error("--out должен отличаться от файлов выгрузки")
    report = {"schema": VERSION, "frame_verified": False}
    try:
        if args.selftest:
            report["selftest"] = selftest()
        if args.run:
            report.update(verify_dump(args.run, args.size))
            report["frame_verified"] = True
    except (OSError, ValueError, ArithmeticError, LookupError, TypeError, StopIteration) as error:
        report["error"] = str(error) or type(error).__name__

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if "error" in report:
        print(f"CAMERA_FRAME_OFFLINE_FAIL {report['error']}", file=sys.stderr)
        return 1
    if args.run:
        print(f"CAMERA_FRAME_OFFLINE_PASS camera={report['camera']} pixels={report['pixels']} statuses={report['statuses']}")
    if args.selftest:
        print(f"CAMERA_FRAME_SELFTEST_PASS mutations_rejected={len(report['selftest'])}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
