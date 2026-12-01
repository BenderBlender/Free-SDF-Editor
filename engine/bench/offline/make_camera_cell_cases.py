"""Эталон адаптера исходного луча к трилинейной ячейке.

Геометрия получена перебором замкнутых AABB. Поле подставляется в луч
как степенной полином, корни изолируются последовательностью Штурма.
"""

import argparse
import hashlib
import json
import math
import random
import struct
from fractions import Fraction as Q
from itertools import combinations, product
from pathlib import Path

from make_camera_dda_cases import ACTIVE, bits32, enclosure, fraction32, fraction_json, make_ray, point, trace
from make_cell_cases import add, evaluate, isolate, multiplicities, multiply, node_values, square_free


OUT = Path(__file__).resolve().parents[1] / "results/s5-camera-cell/cases.json"
OUT_INC = OUT.parents[2] / "camera_cell_cases.inc"
SEED = 0x53354345
UNIT = ((0, 0, 0), (1, 1, 1), 1)
TINY32 = Q(1, 1 << 149)
KINDS = {"Miss": 0, "Hit": 1, "Coincident": 2}
PROVENANCE = {"Bracket": 0, "Entry": 1, "Exit": 2, "InteriorDyadic": 3}


def decode(value):
    return Q(int(value["numerator"]), int(value["denominator"]))


def field_polynomial(nodes, a, b):
    # Перемножаем восемь тензорных весов углов после подстановки
    # прямой A+(B-A)u. Коэффициенты не берутся из реализации адаптера.
    polynomial = ()
    for corner, node in enumerate(nodes):
        term = (Q(node),)
        for axis, (first, last) in enumerate(zip(a, b)):
            slope = last - first
            weight = (first, slope) if (corner >> axis) & 1 else (1 - first, -slope)
            term = multiply(term, weight)
        polynomial = add(polynomial, term)
    return polynomial


def bernstein3(polynomial):
    # Для степени 3: u^j = sum_{k=j}^3 C(k,j)/C(3,j) B_k^3(u).
    return [sum((Q(3 * math.comb(k, j), math.comb(3, j)) * coefficient
                 for j, coefficient in enumerate(polynomial) if j <= k), Q(0)) for k in range(4)]


def zero_face_mask(nodes):
    return sum(1 << (2 * axis + side) for axis, side in product(range(3), range(2))
               if all(node == 0 for corner, node in enumerate(nodes) if ((corner >> axis) & 1) == side))


def certified_zero_controls(a, b, zero_faces):
    def term_zero(axes_from_b):
        point = [b[axis] if axis in axes_from_b else a[axis] for axis in range(3)]
        return any(point[axis] == side and zero_faces & (1 << (2 * axis + side))
                   for axis, side in product(range(3), range(2)))

    return sum(1 << k for k in range(4) if all(map(term_zero, combinations(range(3), k))))


def root_record(lo, hi, multiplicity, start, end):
    if lo != hi:
        provenance = "Bracket"
    elif lo in (0, 1):
        provenance = "Entry" if lo == 0 else "Exit"
    elif not lo.denominator & (lo.denominator - 1):
        provenance = "InteriorDyadic"
    else:
        provenance = "Bracket"
    return {"u_lo": fraction_json(lo), "u_hi": fraction_json(hi),
            "t_lo": fraction_json(start + (end - start) * lo),
            "t_hi": fraction_json(start + (end - start) * hi),
            "multiplicity": multiplicity, "provenance": provenance}


def roots_for(polynomial, start, end):
    if not polynomial:
        return "Coincident", [], root_record(Q(0), Q(0), None, start, end)
    # Линейный square-free фактор дает точную дробь и для недвоичных корней.
    # Для более сложных полиномов используем проверенные интервалы Штурма.
    simple = square_free(polynomial)
    if len(simple) == 2:
        exact = -simple[0] / simple[1]
        intervals = [(exact, exact)] if 0 <= exact <= 1 else []
    else:
        intervals = isolate(polynomial)
    roots = [root_record(lo, hi, count, start, end)
             for (lo, hi), count in zip(intervals, multiplicities(polynomial, intervals))]
    return ("Hit", roots, roots[0]) if roots else ("Miss", [], None)


def case(case_id, tags, ray, nodes, *, grid=UNIT, segment_index=0, tau_power=20,
         must_resolve=True, must_report_provenance=False):
    assert len(nodes) == 8 and all(-32767 <= n <= 32767 for n in nodes)
    assert grid[2] == 1
    geometry, _ = trace(case_id, tags, ray, *grid)
    assert geometry["begin"]["status"] == ACTIVE, case_id
    segment = geometry["segments"][segment_index]
    start, end = decode(segment["t0"]), decode(segment["t1"])
    origin = tuple(map(fraction32, ray["origin"]))
    direction = tuple(map(fraction32, ray["direction"]))
    base = segment["cell_lower"]
    a, b = [tuple(coordinate - cell for coordinate, cell in zip(point(origin, direction, t), base))
            for t in (start, end)]
    assert start < end and a != b and all(0 <= coordinate <= 1 for coordinate in a + b), case_id
    polynomial = field_polynomial(nodes, a, b)
    controls = bernstein3(polynomial)
    for u in (Q(0), Q(1, 3), Q(1, 2), Q(2, 3), Q(1)):
        reconstructed = sum(control * math.comb(3, k) * u**k * (1 - u)**(3 - k)
                            for k, control in enumerate(controls))
        assert reconstructed == 3 * evaluate(polynomial, u), (case_id, u)
    zero_faces = zero_face_mask(nodes)
    zero_controls = certified_zero_controls(a, b, zero_faces)
    assert all(value == 0 for k, value in enumerate(controls) if zero_controls & (1 << k))
    kind, roots, first_root = roots_for(polynomial, start, end)
    if must_report_provenance:
        assert must_resolve and first_root and first_root["provenance"] != "Bracket", case_id
    if "identical_event_enclosures" in tags:
        assert enclosure(start) == enclosure(end), case_id

    expected = {"a": list(map(fraction_json, a)), "b": list(map(fraction_json, b)),
                "controls3": list(map(fraction_json, controls)),
                "power_coefficients": list(map(fraction_json, polynomial)),
                "zero_faces": zero_faces, "certified_zero_controls": zero_controls,
                "kind": kind, "roots": roots, "first_root": first_root}
    return {"id": case_id, "tags": tags, "ray": ray, "grid": geometry["grid"], "segment_index": segment_index,
            "segment": segment, "nodes": list(nodes), "tau_power": tau_power,
            "must_resolve": must_resolve, "must_report_provenance": must_report_provenance, "expected": expected}


def sampled_nodes(function):
    return [function(*(corner >> axis & 1 for axis in range(3))) for corner in range(8)]


def face_cases():
    for axis, side in product(range(3), range(2)):
        tangent, other = (axis + 1) % 3, (axis + 2) % 3
        nodes = [0 if ((corner >> axis) & 1) == side else 1 + ((corner >> tangent) & 1) + 2 * ((corner >> other) & 1)
                 for corner in range(8)]
        for sign in (1, -1):
            origin, direction = [0.25] * 3, [0.125] * 3
            origin[axis], direction[axis] = (-1 if sign > 0 else 2), 3 * sign
            item = case(f"zero_face_{axis}_{side}_{'forward' if sign > 0 else 'reverse'}",
                        ["zero_face", "transverse", "forward" if sign > 0 else "reverse"],
                        make_ray(origin, direction, 0, 1), nodes, must_report_provenance=True)
            expected = item["expected"]
            provenance = "Entry" if (side == 0) == (sign > 0) else "Exit"
            assert expected["zero_faces"] == 1 << (2 * axis + side)
            assert expected["first_root"]["provenance"] == provenance
            yield item

        origin, direction = [0.25] * 3, [0.125] * 3
        origin[axis], direction[axis] = side, -0.0
        origin[tangent], direction[tangent] = -1, 3
        item = case(f"zero_face_{axis}_{side}_along", ["zero_face", "stationary_face", "mixed_certificate"],
                    make_ray(origin, direction, 0, 1), nodes, must_report_provenance=True)
        assert item["expected"]["kind"] == "Coincident" and item["expected"]["certified_zero_controls"] == 15
        yield item


def focused_cases():
    yield from face_cases()
    x = sampled_nodes(lambda x, y, z: x)
    right = sampled_nodes(lambda x, y, z: 1 - x)
    plane = sampled_nodes(lambda x, y, z: 2 * x - 1)
    yield case("provenance_one_sixth", ["interior_dyadic", "nonbinary_global_root"],
               make_ray((0, 0.25, 0.25), (3, 0, 0), 0, 1), plane, must_report_provenance=True)

    axis_ray = make_ray((0, 0.25, 0.25), (1, -0.0, 0), 0, 2)
    approach = make_ray((-1, 0.25, 0.25), (1, 0, 0), 0, 3)
    for side in (-1, 1):
        label = "below" if side < 0 else "above"
        yield case(f"near_{label}_face", ["near_face"], {**approach, "near_bits": bits32(1) + side}, x,
                   must_resolve=side < 0, must_report_provenance=side < 0)
        yield case(f"far_{label}_face", ["far_face"], {**axis_ray, "far_bits": bits32(1) + side}, right,
                   must_resolve=side > 0, must_report_provenance=side > 0)
    yield case("near_min_subnormal_inside", ["tiny", "near_face"], {**axis_ray, "near_bits": 1}, x,
               must_resolve=False)
    yield case("negative_zero_near", ["raw_negative_zero", "near_face"], {**axis_ray, "near_bits": 0x80000000}, x,
               must_report_provenance=True)

    for case_id, origin, direction, nodes in (
        ("tiny_motion_from_face", (0, 0.25, 0.25), (TINY32, 0, -0.0), x),
        ("tiny_motion_back_to_face", (TINY32, 0.25, 0.25), (-TINY32, 0, 0), x),
        ("tiny_motion_from_upper_face", (1, 0.25, 0.25), (-TINY32, 0, 0), right),
        ("tiny_motion_positive_miss", (TINY32, 0.25, 0.25), (TINY32, 0, 0), x),
        ("tiny_first_root", (0, TINY32, 0.25), (1, 0, 0), sampled_nodes(lambda x, y, z: x - y)),
    ):
        yield case(case_id, ["tiny", "raw_binary32"], make_ray(origin, direction, 0, 1), nodes, must_resolve=False)

    overlap_grid = ((0, 0, 0), (3, 3, 1), 1)
    overlap_ray = make_ray((-TINY32, -2 * TINY32, 0.25), (1, 1, -0.0), 0, 2)
    for label, nodes, resolve in (
        ("entry", x, True), ("exit", sampled_nodes(lambda x, y, z: 1 - y), False),
        ("two_boundary_roots", sampled_nodes(lambda x, y, z: x * (1 - y)), True),
        ("interior_root", sampled_nodes(lambda x, y, z: x + y - 1), False),
        ("strict_miss", [1] * 8, True),
    ):
        yield case(f"unequal_overlap_{label}", ["identical_event_enclosures", "tiny"], overlap_ray, nodes,
                   grid=overlap_grid, segment_index=1, must_resolve=resolve,
                   must_report_provenance=resolve and label != "strict_miss")

    diagonal = make_ray((0, 0, 0), (3, 3, 3), 0, 1)
    for label, nodes, resolve in (
        ("all_zero", [0] * 8, True), ("all_positive", [1, 2, 3, 4, 5, 6, 7, 32767], True),
        ("all_negative", [-32767, -7, -6, -5, -4, -3, -2, -1], True),
        ("mixed_controls_no_root", node_values([2, -7, 7]), True),
        ("three_roots", node_values([-3, 22, -48, 32]), True),
        ("tangent_dyadic", node_values([1, -4, 4]), False),
        ("tangent_nondyadic", node_values([1, -6, 9]), False),
        ("tangent_before_simple", node_values([-3, 28, -80, 64]), False),
    ):
        yield case(label, ["corner_tie", "analytic_field"], diagonal, nodes, must_resolve=resolve)

    yield case("asymmetric_reverse_roots", ["corner_tie", "reverse", "analytic_field"],
               make_ray((1, 1, 1), (-3, -3, -3), 0, 1), node_values([-5, 38, -88, 64]), must_resolve=False)
    yield case("clipped_negative_cell", ["negative_grid", "clipped_both"],
               make_ray((-2.75, -3.75, -4.75), (1, 0.5, 0.25), 0.125, 0.625), plane,
               grid=((-3, -4, -5), (-2, -3, -4), 1), tau_power=24)
    yield case("edge_tie_with_two_zero_faces", ["edge_tie", "mixed_certificate"],
               make_ray((-1, -1, 0.25), (3, 3, 0.125), 0, 1), sampled_nodes(lambda x, y, z: x * y),
               must_report_provenance=True)


def seeded_cases():
    rng = random.Random(SEED)
    for i in range(32):
        lower = tuple(rng.randrange(-32, 32) for _ in range(3))
        upper = tuple(x + 1 for x in lower)
        origin = tuple(x + rng.randrange(1, 32) / 32 for x in lower)
        direction = [rng.randrange(-48, 49) / 16 for _ in range(3)]
        direction[i % 3] = rng.choice((-3, -1, 1, 3))
        nodes = [rng.randrange(-32767, 32768) for _ in range(8)]
        yield case(f"seeded_{i:02d}", ["seeded"], make_ray(origin, direction, 0, 0.25 + i / 16), nodes,
                   grid=(lower, upper, 1), tau_power=(12, 20, 24)[i % 3], must_resolve=False)


def bits64(value):
    return struct.unpack("<Q", struct.pack("<d", value))[0]


def multiplication_cases():
    sub = math.ldexp(1.0, -1074)
    normal = math.ldexp(1.0, -1022)
    max_sub = math.nextafter(normal, 0.0)
    low_normal = math.nextafter(normal, math.inf)
    threshold = math.ldexp(1.0, -485)
    largest = float.fromhex("0x1.fffffffffffffp+1023")
    cases = [
        ("zero_positive", 0.0, sub, ["identity"]), ("zero_negative", -0.0, -normal, ["identity"]),
        ("zero_rhs_negative", -largest, -0.0, ["identity"]),
        ("plus_one_subnormal", 1.0, sub, ["identity"]), ("minus_one_subnormal", -1.0, sub, ["identity"]),
        ("minus_one_rhs", -low_normal, -1.0, ["identity"]), ("plus_one_rhs", largest, 1.0, ["identity"]),
        ("half_min_subnormal", sub, 0.5, ["underflow_to_zero"]),
        ("negative_half_min_subnormal", -sub, 0.5, ["underflow_to_zero"]),
        ("underflow_two_normal", normal, normal, ["underflow_to_zero"]),
        ("underflow_opposite_normal", normal, -normal, ["underflow_to_zero"]),
        ("subnormal_times_subnormal", sub, -sub, ["underflow_to_zero"]),
        ("round_to_min_subnormal", sub, 0.75, ["inexact_subnormal"]),
        ("round_to_negative_min_subnormal", sub, -0.75, ["inexact_subnormal"]),
        ("subnormal_exact_below_guard", normal, 0.5, ["subnormal_product"]),
        ("subnormal_inexact_below_guard", low_normal, -0.5, ["inexact_subnormal"]),
        ("subnormal_carry_to_normal", max_sub, math.nextafter(1.0, math.inf), ["normal_subnormal_boundary"]),
        ("subnormal_times_largest", sub, largest, ["ordinary_normal"]),
        ("lsb_threshold_equal", math.nextafter(threshold, math.inf), threshold, ["lsb_threshold"]),
        ("lsb_threshold_below", math.nextafter(threshold, math.inf), threshold / 2, ["lsb_threshold"]),
        ("normal_rounded_residual", math.nextafter(0.5, 1.0), math.nextafter(0.5, 1.0), ["ordinary_normal"]),
        ("normal_exact", 0.125, -32767.0, ["ordinary_normal"]),
        ("largest_times_half", largest, -0.5, ["ordinary_normal"]),
    ]
    for name, a, b, tags in cases:
        assert math.isfinite(a * b) and ("underflow_to_zero" not in tags or (a != 0 and b != 0 and a * b == 0))
        yield {"id": name, "tags": tags, "a_bits": f"0x{bits64(a):016x}", "b_bits": f"0x{bits64(b):016x}",
               "product": fraction_json(Q.from_float(a) * Q.from_float(b)), "identity_exact": "identity" in tags}


def generate():
    cases = [*focused_cases(), *seeded_cases()]
    assert len(cases) == len({item["id"] for item in cases})
    by_id = {item["id"]: item for item in cases}
    provenance = by_id["provenance_one_sixth"]
    assert decode(provenance["segment"]["t1"]) == Q(1, 3)
    assert decode(provenance["expected"]["first_root"]["u_lo"]) == Q(1, 2)
    assert decode(provenance["expected"]["first_root"]["t_lo"]) == Q(1, 6)
    assert fraction32(bits32(Q(1, 6))) != Q(1, 6)
    mixed = by_id["mixed_controls_no_root"]["expected"]
    assert mixed["kind"] == "Miss" and any(decode(value) < 0 for value in mixed["controls3"])
    assert [root["multiplicity"] for root in by_id["tangent_before_simple"]["expected"]["roots"]] == [2, 1]
    assert len(by_id["unequal_overlap_two_boundary_roots"]["expected"]["roots"]) == 2
    return {"schema": 1, "seed": SEED, "cases": cases, "multiplication_cases": list(multiplication_cases())}


def inc_bytes(corpus):
    def vector(items, formatter=str):
        return "{" + ", ".join(map(formatter, items)) + "}"

    def row(*fields):
        return "    {" + ", ".join(fields) + "},"

    lines = ["// Сгенерировано make_camera_cell_cases.py. Точные дроби находятся в cases.json.",
             "constexpr CameraCellCase camera_cell_cases[] = {"]
    for item in corpus["cases"]:
        ray, grid, expected = item["ray"], item["grid"], item["expected"]
        raw_ray = (*ray["origin"], *ray["direction"], ray["near_bits"], ray["far_bits"])
        first = expected["first_root"]
        provenance = PROVENANCE[first["provenance"]] if first is not None else 0
        flags = (item["tau_power"], item["must_resolve"], item["must_report_provenance"], KINDS[expected["kind"]],
                 expected["zero_faces"], expected["certified_zero_controls"], provenance)
        lines.append(row(json.dumps(item["id"]), vector(raw_ray, lambda bits: f"0x{bits:08x}u"),
                         vector(grid["lower"]), vector(grid["upper"]), f"{grid['pitch']}u", f"{item['segment_index']}u",
                         vector(item["nodes"]), *(f"{int(value)}u" for value in flags)))
    lines.extend(["};", "", "constexpr CameraCellMulCase camera_cell_mul_cases[] = {"])
    for item in corpus["multiplication_cases"]:
        lines.append(row(json.dumps(item["id"]), f"{item['a_bits']}ull", f"{item['b_bits']}ull",
                         f"{int(item['identity_exact'])}u"))
    lines.extend(["};", ""])
    return "\n".join(lines).encode("utf-8")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="сравнить сохранённый корпус без перезаписи")
    args = parser.parse_args()
    corpus = generate()
    contents = (json.dumps(corpus, indent=2) + "\n").encode("utf-8")
    outputs = {OUT: contents, OUT_INC: inc_bytes(corpus)}
    if args.check:
        stale = [str(path) for path, data in outputs.items() if not path.is_file() or path.read_bytes() != data]
        if stale:
            parser.exit(1, "Устаревшие результаты: " + ", ".join(stale) + "\n")
    else:
        OUT.parent.mkdir(parents=True, exist_ok=True)
        for path, data in outputs.items():
            path.write_bytes(data)
    print(f"Camera cell Fraction {'CHECK' if args.check else 'GENERATE'} PASS: {len(corpus['cases'])} rays, "
          f"{len(corpus['multiplication_cases'])} products, sha256={hashlib.sha256(contents).hexdigest()}")


if __name__ == "__main__":
    main()
