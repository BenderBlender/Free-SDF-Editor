"""Эталон camera DDA по пересечениям замкнутых AABB, без вызова обходчика."""

import argparse
import hashlib
import json
import math
import random
import struct
from collections import Counter
from fractions import Fraction
from itertools import chain, product
from pathlib import Path


OUT = Path(__file__).resolve().parents[1] / "results/s5-camera-dda"
OUT_INC = OUT.parents[1] / "camera_dda_cases.inc"
SEED = 0x53354444
INT_MIN, INT_MAX = -(1 << 31), (1 << 31) - 1
UINT_MAX = (1 << 32) - 1
NEGATIVE_ZERO = 0x80000000
MIN_SUBNORMAL = 1
MAX_FINITE = 0x7F7FFFFF
NAN, INF = 0x7FC12345, 0x7F800000
ACTIVE, MISS, GRAZING, DONE, INVALID = range(5)
SEGMENT, OUTSIDE, ZERO_SLAB, FINISHED, INVALID_RAY, INVALID_GRID = (0, 1, 2, 3, 10, 11)
FACE, PARAMETER = 0, 1
ENUMERATION_LIMIT = 50_000


def bits32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def fraction32(bits):
    value = struct.unpack("<f", struct.pack("<I", bits))[0]
    return Fraction.from_float(value) if math.isfinite(value) else None


def fraction_json(value):
    return {"numerator": str(value.numerator), "denominator": str(value.denominator)}


def make_ray(origin, direction, near=0, far=16):
    return {"origin": list(map(bits32, origin)), "direction": list(map(bits32, direction)),
            "near_bits": bits32(near), "far_bits": bits32(far)}


def closed_slab(origin, direction, clip, lower, upper):
    """Общее пересечение отрезка и AABB. Точечное пересечение сохраняется."""
    lows, highs = [clip[0]], [clip[1]]
    for o, d, lo, hi in zip(origin, direction, lower, upper):
        if d == 0:
            if o < lo or o > hi:
                return None
        else:
            first, last = sorted(((lo - o) / d, (hi - o) / d))
            lows.append(first)
            highs.append(last)
    start, end = max(lows), min(highs)
    return (start, end) if start <= end else None


def point(origin, direction, time):
    return tuple(o + time * d for o, d in zip(origin, direction))


def midpoint_owner(position, lower, counts, pitch):
    return tuple(min((coordinate - lo) // pitch, count - 1)
                 for coordinate, lo, count in zip(position, lower, counts))


def projected_candidates(origin, direction, domain, lower, counts, pitch):
    # Замкнутая ячейка [i,i+1] может пересечь проекцию [a,b], только если
    # i+1 >= a и i <= b. Включаем также соседей, касающихся только в точке.
    endpoints = [point(origin, direction, time) for time in domain]
    ranges = []
    for a, b, lo, count in zip(*endpoints, lower, counts):
        left, right = sorted(((a - lo) / pitch, (b - lo) / pitch))
        first = max(0, math.ceil(left) - 1)
        last = min(count - 1, math.floor(right))
        ranges.append(range(first, last + 1))
    return ranges


def endpoint_witness(ray, origin, direction, clip, time, lower, upper):
    position = point(origin, direction, time)
    mask = 0
    candidates = [(PARAMETER, 0, ray[key], 0)
                  for key, value in zip(("near_bits", "far_bits"), clip) if value == time]
    for axis, (coordinate, lo, hi) in enumerate(zip(position, lower, upper)):
        assert lo <= coordinate <= hi
        for side, face in enumerate((lo, hi)):
            if coordinate == face:
                mask |= 1 << (2 * axis + side)
                if direction[axis] != 0 and (face - origin[axis]) / direction[axis] == time:
                    candidates.append((FACE, face & UINT_MAX, ray["origin"][axis], ray["direction"][axis]))
    assert candidates, "У конца отрезка должен быть точный свидетель"
    return mask, candidates[0]


def enclosure(value):
    rounded = float(value)
    difference = Fraction.from_float(rounded) - value
    lo = math.nextafter(rounded, -math.inf) if difference > 0 else rounded
    hi = math.nextafter(rounded, math.inf) if difference < 0 else rounded
    assert Fraction.from_float(lo) <= value <= Fraction.from_float(hi)
    return lo, hi


def finish(case, status, reason):
    terminal_status, terminal_reason = (DONE, FINISHED) if status == ACTIVE else (status, reason)
    case["begin"] = {"status": status, "reason": reason}
    case["terminal"] = {"status": terminal_status, "reason": terminal_reason, "identity": True}
    return case


def trace(case_id, tags, ray, lower, upper, pitch):
    grid = {"lower": lower, "upper": upper, "pitch": pitch}
    case = {"id": case_id, "tags": tags, "ray": ray, "grid": grid, "segment_bound": None, "segments": []}
    stats = Counter()
    origin = tuple(map(fraction32, ray["origin"]))
    direction = tuple(map(fraction32, ray["direction"]))
    clip = fraction32(ray["near_bits"]), fraction32(ray["far_bits"])
    if None in (*origin, *direction, *clip) or not any(direction) or not 0 <= clip[0] <= clip[1]:
        return finish(case, INVALID, INVALID_RAY), stats

    extents = [hi - lo for lo, hi in zip(lower, upper)]
    if pitch not in (1, 7) or any(extent <= 0 or extent % pitch for extent in extents):
        return finish(case, INVALID, INVALID_GRID), stats
    counts = [extent // pitch for extent in extents]
    bound = sum(counts) - 2
    if bound > UINT_MAX:
        return finish(case, INVALID, INVALID_GRID), stats
    case["segment_bound"] = bound
    domain = closed_slab(origin, direction, clip, lower, upper)
    if domain is None:
        return finish(case, MISS, OUTSIDE), stats
    if domain[0] == domain[1]:
        return finish(case, GRAZING, ZERO_SLAB), stats

    if math.prod(counts) > ENUMERATION_LIMIT:
        assert "int32_extreme" in tags
        indices = projected_candidates(origin, direction, domain, lower, counts, pitch)
        case["enumeration"] = "projected_closed_aabbs"
    else:
        indices = [range(count) for count in counts]
        case["enumeration"] = "all_closed_aabbs"
    stats["closed_aabbs_tested"] = math.prod(map(len, indices))
    assert 0 < stats["closed_aabbs_tested"] <= ENUMERATION_LIMIT

    intervals = []
    for index in product(*indices):
        cell_lower = tuple(lo + i * pitch for lo, i in zip(lower, index))
        cell_upper = tuple(lo + pitch for lo in cell_lower)
        interval = closed_slab(origin, direction, clip, cell_lower, cell_upper)
        if interval is None:
            continue
        t0, t1 = interval
        if t0 == t1:
            stats["point_contacts_discarded"] += 1
            continue
        midpoint = point(origin, direction, (t0 + t1) / 2)
        if midpoint_owner(midpoint, lower, counts, pitch) != index:
            stats["non_owner_intervals_discarded"] += 1
            continue
        first_mask, first_witness = endpoint_witness(ray, origin, direction, clip, t0, cell_lower, cell_upper)
        last_mask, last_witness = endpoint_witness(ray, origin, direction, clip, t1, cell_lower, cell_upper)
        segment = {"index": index, "cell_lower": cell_lower, "entry_faces": first_mask, "exit_faces": last_mask,
                   "t0": fraction_json(t0), "t1": fraction_json(t1),
                   "entry_event": first_witness, "exit_event": last_witness}
        intervals.append((t0, t1, segment))

    intervals.sort(key=lambda item: item[:2])
    assert intervals and len(intervals) <= bound
    expected_start, domain_end = domain
    for t0, t1, segment in intervals:
        assert t0 == expected_start and t0 < t1 <= domain_end, (case_id, t0, t1, expected_start)
        expected_start = t1
        left, right = enclosure(t0), enclosure(t1)
        if left[1] >= right[0]:
            stats["distinct_endpoints_with_overlapping_enclosures"] += 1
        if left == right:
            stats["distinct_endpoints_with_identical_enclosures"] += 1
        case["segments"].append(segment)
    assert expected_start == domain_end, case_id
    return finish(case, ACTIVE, SEGMENT), stats


def focused_inputs():
    common = ((0, 0, 0), (3, 3, 3), 1)
    negative = ((-4, -4, -4), (3, 3, 3), 1)
    parent_grid = ((-7, -7, -7), (14, 14, 14), 7)

    for axis in range(3):
        for sign in (1, -1):
            origin, direction = [0.25, 1.25, 2.25], [0.0, -0.0, 0.0]
            origin[axis], direction[axis] = (-1 if sign == 1 else 4), sign
            yield f"axis_{axis}_{sign:+d}", ["six_faces", "axis_aligned", "negative_zero"], make_ray(origin, direction), common

    ordinary = [
        ("inside_clip", ["near_far_inside"], (0.125, 0.125, 0.125), (3, 1, 2), 0.125, 0.875, common),
        ("same_cell_clip", ["near_far_inside"], (0.25, 0.5, 0.5), (1, 0, 0), 0.125, 0.5, common),
        ("exact_near_far_positive", ["near_far_on_faces"], (0, 1.25, 1.5), (1, 0, 0), 1, 2, common),
        ("exact_near_far_reverse", ["near_far_on_faces", "reverse"], (0, 1.25, 1.5), (-1, 0, 0), 1, 2, negative),
        ("negative_crossing", ["negative_grid"], (-4.75, -3.25, -1.5), (1, 0.5, 0.25), 0, 9, negative),
        ("internal_stationary_face", ["stationary_face"], (-1, 1, 1.25), (1, -0.0, 0), 0, 5, common),
        ("internal_stationary_edge", ["stationary_edge", "reverse"], (4, 1, 2), (-1, 0, -0.0), 0, 5, common),
        ("outer_max_stationary_edge", ["stationary_edge", "stationary_outer_max"], (-1, 3, 3), (1, 0, -0.0), 0, 5, common),
        ("outer_min_stationary_face", ["stationary_face"], (-1, 0, 1.5), (1, 0, 0), 0, 5, common),
        ("mixed_stationary_edge", ["stationary_edge", "stationary_outer_max", "negative_grid"], (2, 3, -2), (-1, 0, 0), 0, 8, negative),
        ("edge_tie", ["exact_edge_tie", "point_contact"], (0, -1, 0.5), (3, 6, 0), 0, 1, common),
        ("corner_tie", ["exact_corner_tie", "point_contact"], (0, -1, -2), (3, 6, 9), 0, 1, common),
        ("corner_tie_reverse", ["exact_corner_tie", "reverse"], (4, 2, 4), (-2, 2, -2), 0, 4, ((0, 0, 0), (6, 6, 6), 1)),
        ("grazing_corner", ["grazing"], (-1, 1, 0), (1, -1, 0), 0, 3, common),
        ("grazing_near_far", ["grazing"], (0, 0.25, 0.25), (1, 0, 0), 1, 1, common),
        ("grazing_far_at_entry", ["grazing"], (-1, 0.25, 0.25), (1, 0, 0), 0, 1, common),
        ("grazing_near_at_exit", ["grazing", "reverse"], (1, 0.25, 0.25), (-1, 0, 0), 1, 3, common),
        ("miss_parallel", ["miss", "negative_zero"], (-1, 4, 0.25), (1, -0.0, 0), 0, 5, common),
        ("miss_away", ["miss"], (-1, 0.25, 0.25), (-1, 0, 0), 0, 5, common),
        ("miss_disjoint_slabs", ["miss"], (-1, 4, 0.25), (1, -0.125, 0), 0, 16, common),
        ("miss_far_before_entry", ["miss"], (-2, 0.25, 0.25), (1, 0, 0), 0, 1, common),
        ("brick_parent", ["pitch7", "nested_brick_cell"], (-8, 0, 0), (2, 0.125, -0.0), 0, 12, parent_grid),
        ("brick_child", ["nested_brick_cell"], (-8, 0, 0), (2, 0.125, -0.0), 0, 12, ((0, 0, 0), (7, 7, 7), 1)),
        ("brick_reverse_offset", ["pitch7", "reverse", "negative_grid"], (9, -2, 3), (-1, 0, -0.0), 0, 28,
         ((-13, -9, -4), (8, 12, 10), 7)),
    ]
    for case_id, tags, origin, direction, near, far, grid in ordinary:
        yield case_id, tags, make_ray(origin, direction, near, far), grid

    tiny = fraction32(MIN_SUBNORMAL)
    for case_id, origin, direction, near, far, grid in (
        ("tiny_positive", (-tiny, 0.25, 0.25), (tiny, -0.0, 0), 0, fraction32(MAX_FINITE), common),
        ("tiny_negative", (tiny, 0.25, 0.25), (-tiny, 0, 0), 0, 3, negative),
        ("tiny_along_face", (1, 0.25, 0.25), (-tiny, 0, 0), -0.0, 3, common),
        ("tiny_normal", (-Fraction(1, 1 << 126), 0.25, 0.25), (Fraction(1, 1 << 126), 0, 0), 0, 2, common),
        ("tiny_near_far", (-tiny, 0.25, 0.25), (1, 0, 0), tiny, 2 * tiny, common),
    ):
        yield case_id, ["tiny_nonzero", "raw_binary32"], make_ray(origin, direction, near, far), grid

    for case_id, origin, direction, grid in (
        ("equal_double_brackets_forward", (-tiny, -2 * tiny, 0.25), (1, 1, 0), common),
        ("equal_double_brackets_reverse", (tiny, 2 * tiny, -0.25), (-1, -1, -0.0), negative),
        ("large_components_cancel", (-2**100, -2**99, 0.25), (2**100, 2**99, 0), common),
    ):
        yield case_id, ["unequal_overlapping_enclosures"], make_ray(origin, direction, 0, 2), grid

    # Отрезки короткие, хотя диапазон индексов включает почти все uint32.
    extreme = ((INT_MIN, 0, 0), (INT_MAX, 1, 1), 1)
    for case_id, origin, direction, near, far in (
        ("int32_min_enter", (INT_MIN, 0.5, 0.5), (1, 0, 0), 0, 3.5),
        ("int32_min_reverse", (INT_MIN, 0.5, 0.5), (-1, 0, 0), 0, 0.5),
        ("int32_max_enter", (INT_MAX + 1, 0.5, 0.5), (-1, 0, 0), 0, 4.5),
        ("int32_max_exit", (INT_MAX + 1, 0.5, 0.5), (1, 0, 0), 0, 3),
        ("int32_max_exit_inside", (2**31 - 128, 0.5, 0.5), (1, 0, 0), 124, 128),
        ("int32_middle_forward", (-2, 0.5, 0.5), (1, 0, 0), 0.5, 4.5),
        ("int32_middle_reverse", (2, 0.5, 0.5), (-1, 0, 0), 0.5, 4.5),
        ("int32_max_stationary_outside", (INT_MAX + 1, 0, 0.5), (0, 1, 0), 0, 1),
        ("int32_min_stationary", (INT_MIN, 0, 0.5), (-0.0, 1, 0), 0, 1),
        ("int32_middle_stationary", (0, 0, 0.5), (0, 1, 0), 0, 1),
    ):
        yield case_id, ["int32_extreme"], make_ray(origin, direction, near, far), extreme
    yield "large_pitch7", ["int32_extreme", "pitch7"], make_ray((INT_MAX + 1, 3, 3), (-1, 0, 0), 0, 23), (
        (INT_MIN, 0, 0), (INT_MAX - UINT_MAX % 7, 7, 7), 7)

    valid_ray = make_ray((0.25, 0.25, 0.25), (1, 0, 0))
    invalid_raw = [
        ("nan_origin", "origin", 2, NAN), ("neg_inf_origin", "origin", 1, INF | NEGATIVE_ZERO),
        ("nan_direction", "direction", 0, NAN), ("inf_direction", "direction", 1, INF),
        ("nan_near", "near_bits", None, NAN), ("inf_near", "near_bits", None, INF),
        ("nan_far", "far_bits", None, NAN), ("inf_far", "far_bits", None, INF),
        ("negative_near", "near_bits", None, bits32(-1.0)),
        ("negative_subnormal_near", "near_bits", None, NEGATIVE_ZERO | MIN_SUBNORMAL),
    ]
    for case_id, key, axis, value in invalid_raw:
        ray = {**valid_ray, key: value if axis is None else list(valid_ray[key])}
        if axis is not None:
            ray[key][axis] = value
        yield case_id, ["invalid_ray", "raw_binary32"], ray, common
    yield "far_before_near", ["invalid_ray"], {**valid_ray, "near_bits": bits32(17)}, common
    yield "zero_direction", ["invalid_ray", "negative_zero"], {**valid_ray, "direction": [0, NEGATIVE_ZERO, 0]}, common
    for case_id, grid in (
        ("zero_pitch", ((0, 0, 0), (3, 3, 3), 0)),
        ("unsupported_pitch", ((0, 0, 0), (4, 4, 4), 2)),
        ("empty_axis", ((0, 2, 0), (3, 2, 3), 1)),
        ("inverted_axis", ((0, 0, 4), (3, 3, 3), 1)),
        ("pitch7_remainder", ((-7, -7, -7), (7, 8, 7), 7)),
        ("bound_overflow_by_one", ((INT_MIN, 0, 0), (INT_MAX, 2, 1), 1)),
        ("bound_overflow_three_axes", ((INT_MIN, INT_MIN, INT_MIN), (INT_MAX, INT_MAX, INT_MAX), 1)),
    ):
        yield case_id, ["invalid_grid"], valid_ray, grid


def random_inputs():
    rng = random.Random(SEED)
    for index in range(128):
        pitch = 1 if index % 2 == 0 else 7
        lower = tuple(rng.randrange(-10, 6) for _ in range(3))
        upper = tuple(lo + pitch * rng.randrange(1, 6) for lo in lower)
        origin = [rng.randrange(4 * lo - 4 * pitch, 4 * hi + 4 * pitch + 1) / 4
                  for lo, hi in zip(lower, upper)]
        direction = [rng.randrange(-16, 17) / 4 for _ in range(3)]
        # Половина лучей стартует внутри, чтобы получить длинные траектории
        # и конкурентные пересечения осей в дополнение к внешним промахам.
        if index % 4 < 2:
            origin = [rng.randrange(4 * lo, 4 * hi) / 4 for lo, hi in zip(lower, upper)]
        if index % 5 == 0:
            direction[index % 3] = -0.0
        near = rng.randrange(0, 5) / 4
        far = near + rng.randrange(1, 81) / 4
        yield f"seeded_{index:03}", ["seeded"], make_ray(origin, direction, near, far), (lower, upper, pitch)


def json_bytes(value):
    return (json.dumps(value, indent=2) + "\n").encode("utf-8")


def inc_bytes(cases, max_segments):
    def unsigned(value):
        return f"0x{value:08x}u"

    def signed(value):
        return "(-2147483647 - 1)" if value == INT_MIN else str(value)

    def vec(values, fmt):
        return "{" + ", ".join(map(fmt, values)) + "}"

    def row(*fields):
        return "    {" + ", ".join(fields) + "},"

    segments, rays = [], []
    offset = 0
    for case in cases:
        ray, grid = case["ray"], case["grid"]
        begin, terminal = case["begin"], case["terminal"]
        count = len(case["segments"])
        bound = UINT_MAX if case["segment_bound"] is None else case["segment_bound"]
        rays.append(row(
            json.dumps(case["id"]), vec((*ray["origin"], *ray["direction"], ray["near_bits"], ray["far_bits"]), unsigned),
            vec(grid["lower"], signed), vec(grid["upper"], signed), f"{grid['pitch']}u",
            f"{begin['status']}u", f"{begin['reason']}u", f"{terminal['status']}u", f"{terminal['reason']}u",
            unsigned(bound), f"{offset}u", f"{count}u"))
        offset += count
        for segment in case["segments"]:
            segments.append(row(
                vec(segment["index"], unsigned), vec(segment["cell_lower"], signed),
                f"{segment['entry_faces']}u", f"{segment['exit_faces']}u",
                vec(segment["entry_event"], unsigned), vec(segment["exit_event"], unsigned)))

    lines = ["// Сгенерировано make_camera_dda_cases.py. Точные дроби находятся в cases.json.",
             f"constexpr uint camera_dda_trace_capacity = {max_segments}u;", "",
             "constexpr CameraDdaExpectedSegment camera_dda_expected_segments[] = {",
             *segments, "};", "", "constexpr CameraDdaCase camera_dda_cases[] = {", *rays, "};", ""]
    return "\n".join(lines).encode("utf-8")


def generate():
    cases, totals = [], Counter()
    tags, begin, terminal, pitches = Counter(), Counter(), Counter(), Counter()
    entry_masks, exit_masks, enumeration = set(), set(), Counter()
    for case_id, case_tags, ray, grid in chain(focused_inputs(), random_inputs()):
        case, stats = trace(case_id, case_tags, ray, *grid)
        cases.append(case)
        tags.update(case_tags)
        begin[(case["begin"]["status"], case["begin"]["reason"])] += 1
        terminal[(case["terminal"]["status"], case["terminal"]["reason"])] += 1
        pitches[grid[2]] += 1
        if "enumeration" in case:
            enumeration[case["enumeration"]] += 1
        totals.update(stats)
        for segment in case["segments"]:
            entry_masks.add(segment["entry_faces"])
            exit_masks.add(segment["exit_faces"])
    assert len({case["id"] for case in cases}) == len(cases)
    assert set(begin) == {(ACTIVE, SEGMENT), (MISS, OUTSIDE), (GRAZING, ZERO_SLAB),
                          (INVALID, INVALID_RAY), (INVALID, INVALID_GRID)}
    assert {1 << bit for bit in range(6)} <= entry_masks & exit_masks
    for key in ("point_contacts_discarded", "non_owner_intervals_discarded",
                "distinct_endpoints_with_identical_enclosures"):
        assert totals[key] > 0, key

    by_id = {case["id"]: case for case in cases}
    parent = by_id["brick_parent"]["segments"][1]
    child = by_id["brick_child"]["segments"]
    assert parent["cell_lower"] == (0, 0, 0) and len(child) == 7
    assert parent["t0"] == child[0]["t0"] and parent["t1"] == child[-1]["t1"]
    assert by_id["int32_max_enter"]["segment_bound"] == UINT_MAX
    assert by_id["int32_max_enter"]["segments"][0]["index"][0] == UINT_MAX - 1

    corpus = json_bytes({"schema": 1, "seed": SEED, "cases": cases})
    coverage = {"schema": 1, "seed": SEED, "cases_sha256": hashlib.sha256(corpus).hexdigest(),
                "cases": len(cases), "segments": sum(len(case["segments"]) for case in cases),
                "max_segments_per_case": max(len(case["segments"]) for case in cases),
                "begin_status_reason": {f"{status}/{reason}": count for (status, reason), count in sorted(begin.items())},
                "terminal_status_reason": {f"{status}/{reason}": count for (status, reason), count in sorted(terminal.items())},
                "pitches": dict(sorted(pitches.items())), "entry_masks": sorted(entry_masks),
                "exit_masks": sorted(exit_masks), "enumeration": dict(sorted(enumeration.items())),
                "tags": dict(sorted(tags.items())), **dict(sorted(totals.items()))}
    include = inc_bytes(cases, coverage["max_segments_per_case"])
    coverage["include_sha256"] = hashlib.sha256(include).hexdigest()
    return {OUT / "cases.json": corpus, OUT / "coverage.json": json_bytes(coverage), OUT_INC: include}, coverage


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="сравнить результаты побайтово без записи")
    args = parser.parse_args()
    files, coverage = generate()
    if args.check:
        stale = [str(path) for path, data in files.items() if not path.is_file() or path.read_bytes() != data]
        if stale:
            parser.exit(1, "Устаревшие результаты: " + ", ".join(stale) + "\n")
    else:
        OUT.mkdir(parents=True, exist_ok=True)
        for path, data in files.items():
            path.write_bytes(data)
    print(f"Camera DDA Fraction {'CHECK' if args.check else 'GENERATE'} PASS: "
          f"{coverage['cases']} cases, {coverage['segments']} segments, sha256={coverage['cases_sha256']}")


if __name__ == "__main__":
    main()
