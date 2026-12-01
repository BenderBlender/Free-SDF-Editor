"""Независимый Fraction/slab/Sturm эталон ограниченного обхода атласа."""

from __future__ import annotations

import argparse
from fractions import Fraction as Q
import itertools
import json
from pathlib import Path
import sys

sys.dont_write_bytecode = True
import make_cell_cases as cell


ROOT = Path(__file__).resolve().parents[3]
SIDE = 15
TICKS = 256
HIGH = 14 * TICKS
BOXES = tuple(itertools.product(range(14), repeat=3))
DIRECTIONS = tuple(d for d in itertools.product((-1, 0, 1), repeat=3) if any(d))


def index(x, y, z):
    return x + 15 * (y + 15 * z)


def cell_id(k):
    return k[0] + 14 * (k[1] + 14 * k[2])


def brick_id(k):
    return k[0] // 7 + 2 * (k[1] // 7 + 2 * (k[2] // 7))


def make_fields():
    functions = [
        ("axis_plane", lambda x, y, z: 256 * (x - 7)),
        ("oblique_plane", lambda x, y, z: 128 * (2*x + 3*y + 5*z - 63)),
        ("sphere_like", lambda x, y, z: 64 * ((x-7)**2 + (y-7)**2 + (z-7)**2 - 25)),
        ("cubic", lambda x, y, z: 4 * (2*x-5) * (2*y-13) * (2*z-21)),
        ("constant_positive", lambda x, y, z: 1),
        ("constant_negative", lambda x, y, z: -1),
        ("patches", lambda x, y, z: 1),
    ]
    fields = [{"name": name, "nodes": [fn(x, y, z) for z in range(15)
                                        for y in range(15) for x in range(15)]}
              for name, fn in functions]
    patches = [(2, [-3, 22, -48, 32]), (4, [1, -4, 4]), (6, [1, -6, 9]), (8, [0])]
    occupied = set()
    for base, coefficients in patches:
        for corner, value in enumerate(cell.node_values(coefficients)):
            xyz = tuple(base + ((corner >> axis) & 1) for axis in range(3))
            address = index(*xyz)
            assert address not in occupied
            occupied.add(address)
            fields[6]["nodes"][address] = value
    for field in fields:
        assert len(field["nodes"]) == 3375
        assert all(-32767 <= value <= 32767 for value in field["nodes"])
    return fields


def make_descriptors():
    descriptors = [{"name": f"field_{i}", "source_field": i, "missing_mask": 0} for i in range(7)]
    descriptors += [
        {"name": "plane_missing_before", "source_field": 0, "missing_mask": 1 << 6},
        {"name": "plane_missing_after", "source_field": 0, "missing_mask": 1 << 7},
        {"name": "positive_missing_x_low", "source_field": 4, "missing_mask": 0x55},
        {"name": "positive_missing_x_high", "source_field": 4, "missing_mask": 0xaa},
        {"name": "positive_missing_all", "source_field": 4, "missing_mask": 0xff},
    ]
    assert len(descriptors) <= 32
    return descriptors


def ray(name, field, origin, direction, *, tau=20, must=True, reason=0, policy="ordinary", reverse_of=None):
    return {"name": name, "field_index": field, "origin_ticks": list(origin), "direction": list(direction),
            "tau_power": tau, "must_resolve": must, "required_hit_reason": reason,
            "policy": policy, "reverse_of": reverse_of}


def make_rays():
    rays = []
    for field in range(4):
        for offset in (0, 1, 127, 128, 255):
            center = 7*TICKS + offset
            for n, direction in enumerate(DIRECTIONS):
                name = f"field{field}_offset{offset}_dir{n:02d}"
                origin = [center - 8*TICKS*d for d in direction]
                reverse_origin = [center + 8*TICKS*d for d in direction]
                rays.append(ray(name, field, origin, direction))
                rays.append(ray(name + "_reverse", field, reverse_origin, [-d for d in direction], reverse_of=name))
    for field in (4, 5):
        for offset in (0, 128):
            for n, direction in enumerate(DIRECTIONS):
                center = 7*TICKS + offset
                rays.append(ray(f"constant{field}_offset{offset}_dir{n:02d}", field,
                                [center - 8*TICKS*d for d in direction], direction))

    targeted = [
        ray("face_stationary", 1, [7*TICKS, -TICKS, 7*TICKS], [0, 1, 0]),
        ray("outer_face_stationary", 1, [14*TICKS, -TICKS, 7*TICKS], [0, 1, 0]),
        ray("outer_edge_stationary", 1, [14*TICKS, 14*TICKS, -TICKS], [0, 0, 1]),
        ray("corner_three_axis_tie", 0, [-TICKS]*3, [1, 1, 1], reason=2),
        ray("edge_two_axis_tie", 0, [-TICKS, -TICKS, 9*TICKS], [1, 1, 0], reason=2),
        ray("three_axis_distinct_events", 1, [-TICKS, 127, 255], [1, 1, 1]),
        ray("inside_negative_field", 0, [4*TICKS]*3, [1, 0, 0], reason=2),
        ray("start_on_zero_positive", 0, [7*TICKS, 5*TICKS, 5*TICKS], [1, 1, 1], reason=2),
        ray("start_on_zero_negative", 0, [7*TICKS, 5*TICKS, 5*TICKS], [-1, 0, 0], reason=2),
        ray("outside_parallel_miss", 0, [-1, 100, 100], [0, 1, 0]),
        ray("outside_away_miss", 0, [-TICKS, 7*TICKS, 7*TICKS], [-1, 0, 0]),
        ray("grazing_domain_corner", 0, [-TICKS, TICKS, 0], [1, -1, 0], must=False),
        ray("grazing_outward_origin", 0, [0, 0, 0], [-1, -1, -1], must=False),
        ray("missing_before_root", 7, [-TICKS, 9*TICKS, 9*TICKS], [1, 0, 0], must=False),
        ray("closed_right_root_next_missing", 8, [-TICKS, 9*TICKS, 9*TICKS], [1, 0, 0], reason=2),
        ray("missing_before_reverse_root", 8, [15*TICKS, 9*TICKS, 9*TICKS], [-1, 0, 0], must=False),
        ray("owner_face_missing_lower_ignored", 9, [7*TICKS, -TICKS, 7*TICKS], [0, 1, 0]),
        ray("owner_face_missing_upper_detected", 10, [7*TICKS, -TICKS, 7*TICKS], [0, 1, 0], must=False),
        ray("owner_outer_face_missing_lower_ignored", 9, [14*TICKS, -TICKS, 7*TICKS], [0, 1, 0]),
        ray("constant_missing_before_any_surface", 11, [-TICKS, 5*TICKS, 5*TICKS], [1, 0, 0], must=False),
        ray("patch_three_roots", 6, [2*TICKS]*3, [1, 1, 1]),
        ray("patch_three_roots_reverse", 6, [3*TICKS]*3, [-1, -1, -1]),
        ray("patch_tangent_half", 6, [4*TICKS]*3, [1, 1, 1]),
        ray("patch_tangent_half_reverse", 6, [5*TICKS]*3, [-1, -1, -1]),
        ray("patch_tangent_third", 6, [6*TICKS]*3, [1, 1, 1], must=False, policy="nondyadic_tangent"),
        ray("patch_tangent_third_reverse", 6, [7*TICKS]*3, [-1, -1, -1], must=False, policy="nondyadic_tangent"),
        ray("patch_zero_segment", 6, [8*TICKS]*3, [1, 1, 1]),
        ray("patch_zero_segment_reverse", 6, [9*TICKS]*3, [-1, -1, -1]),
        ray("invalid_origin_high", 0, [4097, 0, 0], [1, 0, 0]),
        ray("invalid_origin_low", 0, [-4097, 0, 0], [1, 0, 0]),
        ray("invalid_direction_zero", 0, [0, 0, 0], [0, 0, 0]),
        ray("invalid_direction_component", 0, [0, 0, 0], [2, 0, 0]),
        ray("invalid_tau_low", 0, [0, 0, 0], [1, 0, 0], tau=11),
        ray("invalid_tau_high", 0, [0, 0, 0], [1, 0, 0], tau=25),
    ]
    rays.extend(targeted)
    assert len({item["name"] for item in rays}) == len(rays)
    return rays


def valid_ray(item):
    return (all(-4096 <= value <= 4096 for value in item["origin_ticks"])
            and all(value in (-1, 0, 1) for value in item["direction"])
            and any(item["direction"]) and 12 <= item["tau_power"] <= 24)


def slab(origin, direction, lower, upper, entry=Q(0), exit=Q(8192)):
    lo, hi = entry, exit
    for o, d, low, high in zip(origin, direction, lower, upper):
        if d == 0:
            if not low <= o <= high:
                return None
        else:
            a, b = Q(low - o, d), Q(high - o, d)
            lo, hi = max(lo, min(a, b)), min(hi, max(a, b))
            if lo > hi:
                return None
    return lo, hi


def enumerate_geometry(item):
    if not valid_ray(item):
        return {"kind": "invalid", "segments": [], "entry": Q(0), "exit": Q(0)}
    origin, direction = item["origin_ticks"], item["direction"]
    domain = slab(origin, direction, (0, 0, 0), (HIGH, HIGH, HIGH))
    if domain is None:
        return {"kind": "outside", "segments": [], "entry": Q(0), "exit": Q(0)}
    entry, exit = domain
    if entry == exit:
        return {"kind": "grazing", "segments": [], "entry": entry, "exit": exit}
    segments = []
    # Полный независимый перебор коробок: никаких tMax/next-boundary шагов.
    for k in BOXES:
        lower = tuple(v*TICKS for v in k)
        upper = tuple(v+TICKS for v in lower)
        interval = slab(origin, direction, lower, upper, entry, exit)
        if interval is None or interval[0] == interval[1]:
            continue
        lo, hi = interval
        middle = (lo + hi) / 2
        coordinates = [Q(o) + d*middle for o, d in zip(origin, direction)]
        owner = tuple(min(int(value // TICKS), 13) for value in coordinates)
        if owner != k:
            continue
        assert lo.denominator == hi.denominator == 1
        segments.append({"cell": k, "cell_id": cell_id(k), "brick_id": brick_id(k), "t0": lo, "t1": hi})
    segments.sort(key=lambda value: value["t0"])
    assert 1 <= len(segments) <= 40
    assert segments[0]["t0"] == entry and segments[-1]["t1"] == exit
    for previous, following in zip(segments, segments[1:]):
        assert previous["t1"] == following["t0"]
    return {"kind": "segments", "segments": segments, "entry": entry, "exit": exit}


class Oracle:
    def __init__(self, fields, descriptors):
        self.fields = fields
        self.descriptors = descriptors
        self.geometry = []
        self.geometry_cache = {}
        self.cell_oracles = []
        self.cell_cache = {}
        self.flat_segments = []

    def geometry_for(self, item):
        key = (tuple(item["origin_ticks"]), tuple(item["direction"]), item["tau_power"])
        if key not in self.geometry_cache:
            result = enumerate_geometry(item)
            result["segment_offset"] = len(self.flat_segments)
            self.flat_segments.extend(result["segments"])
            self.geometry_cache[key] = len(self.geometry)
            self.geometry.append(result)
        return self.geometry_cache[key]

    def local_oracle(self, field, item, segment):
        k, lo, hi = segment["cell"], segment["t0"], segment["t1"]
        points = [[(Q(o) + d*t)/TICKS - coordinate
                   for o, d, coordinate in zip(item["origin_ticks"], item["direction"], k)] for t in (lo, hi)]
        assert all(0 <= value <= 1 and (value*TICKS).denominator == 1 for point in points for value in point)
        key = (field, k, tuple(points[0]), tuple(points[1]))
        if key in self.cell_cache:
            return self.cell_cache[key]
        grid = self.fields[field]["nodes"]
        nodes = [grid[index(*(k[a] + ((corner >> a) & 1) for a in range(3)))] for corner in range(8)]
        result = {"field": field, "cell": list(k), "nodes": nodes,
                  "a_fraction": [cell.rational(value) for value in points[0]],
                  "b_fraction": [cell.rational(value) for value in points[1]], "roots": []}
        if all(value > 0 for value in nodes) or all(value < 0 for value in nodes):
            # Прямая выпуклая комбинация corner codes доказывает отсутствие нуля во всей ячейке.
            result.update(kind="miss", certificate="strict_corner_sign", coefficients_ascending=None)
        else:
            a_bits, b_bits = [[cell.f32_bits(float(value)) for value in point] for point in points]
            polynomial = cell.cell_polynomial(nodes, a_bits, b_bits)
            result["coefficients_ascending"] = [cell.rational(value) for value in polynomial]
            result["gcd_derivative_ascending"] = [cell.rational(value) for value in cell.gcd(polynomial, cell.derivative(polynomial))]
            if not polynomial:
                result.update(kind="coincident", certificate="exact_zero_polynomial")
            else:
                roots = cell.isolate(polynomial)
                orders = cell.multiplicities(polynomial, roots)
                result["roots"] = [{"lo": a, "hi": b, "multiplicity": order}
                                   for (a, b), order in zip(roots, orders)]
                result.update(kind="hit" if roots else "miss", certificate="fraction_sturm")
        number = len(self.cell_oracles)
        self.cell_cache[key] = number
        self.cell_oracles.append(result)
        return number

    def resolve(self, item):
        result = dict(item)
        geometry_id = self.geometry_for(item)
        geometry = self.geometry[geometry_id]
        segments = geometry["segments"]
        result.update(geometry_id=geometry_id, segment_offset=geometry["segment_offset"], segment_count=len(segments),
                      expected_cells=0, width_delta=Q(0), first_lo=Q(0), first_hi=Q(0), prefix=[])
        if geometry["kind"] == "invalid":
            result.update(expected_status=4, expected_reason=30)
            return result
        if geometry["kind"] == "outside":
            result.update(expected_status=0, expected_reason=10)
            return result
        if geometry["kind"] == "grazing":
            result.update(expected_status=3, expected_reason=20, first_lo=geometry["entry"], first_hi=geometry["entry"])
            return result
        descriptor = self.descriptors[item["field_index"]]
        for ordinal, segment in enumerate(segments):
            lo, hi = segment["t0"], segment["t1"]
            if descriptor["missing_mask"] & (1 << segment["brick_id"]):
                result.update(expected_status=3, expected_reason=21, first_lo=lo, first_hi=hi,
                              width_delta=hi-lo, expected_cells=ordinal)
                return result
            reference_id = self.local_oracle(descriptor["source_field"], item, segment)
            reference = self.cell_oracles[reference_id]
            result["prefix"].append({"ordinal": ordinal, "cell_oracle_id": reference_id})
            result["expected_cells"] = ordinal + 1
            if reference["kind"] == "coincident":
                result.update(expected_status=2, expected_reason=3, first_lo=lo, first_hi=lo,
                              width_delta=hi-lo, coincident_segment=[lo, hi])
                return result
            if reference["kind"] == "hit":
                first = reference["roots"][0]
                result.update(expected_status=1, expected_reason=item["required_hit_reason"],
                              first_lo=lo+(hi-lo)*first["lo"], first_hi=lo+(hi-lo)*first["hi"], width_delta=hi-lo)
                if item["policy"] == "nondyadic_tangent":
                    assert first["multiplicity"] == 2
                    result.update(expected_status=3, expected_reason=23)
                if item["required_hit_reason"] == 2:
                    assert first["lo"] == first["hi"] and first["lo"] in (0, 1)
                return result
        result.update(expected_status=0, expected_reason=11)
        return result


def serialize(value):
    if isinstance(value, Q):
        return cell.rational(value)
    if isinstance(value, dict):
        return {key: serialize(item) for key, item in value.items()}
    if isinstance(value, (list, tuple)):
        return [serialize(item) for item in value]
    return value


def cpp_inc(fields, descriptors, segments, cases):
    lines = ["// Создан make_atlas_cases.py; эталон подготовлен до аппаратного wall budget.",
             "// Структуры AtlasField/AtlasDescriptor/AtlasSegment/AtlasRayCase объявляет вызывающий C++.",
             "static const AtlasField atlas_fields[] = {"]
    for field in fields:
        lines.append(f'    {{"{field["name"]}", {{')
        for start in range(0, 3375, 15):
            lines.append("        " + ", ".join(map(str, field["nodes"][start:start+15])) + ",")
        lines.append("    }},")
    lines.append("};\nstatic const AtlasDescriptor atlas_descriptors[] = {")
    for descriptor in descriptors:
        lines.append(f'    {{{descriptor["source_field"]}u, 0x{descriptor["missing_mask"]:02x}u}},')
    lines.append("};\nstatic const AtlasSegment atlas_segments[] = {")
    for segment in segments:
        lines.append(f'    {{{segment["cell_id"]}u, {int(segment["t0"])}, {int(segment["t1"])}}},')
    lines.append("};\nstatic const AtlasRayCase atlas_cases[] = {")
    for item in cases:
        origin = ", ".join(map(str, item["origin_ticks"]))
        direction = ", ".join(map(str, item["direction"]))
        lo, hi = cell.outward(item["first_lo"], True), cell.outward(item["first_hi"], False)
        lines.append(f'    {{"{item["name"]}", {{{origin}}}, {{{direction}}}, '
                     f'{item["tau_power"]}u, {item["field_index"]}u, '
                     f'{item["expected_status"]}u, {item["expected_reason"]}u, {item["expected_cells"]}u, '
                     f'{lo:.17g}, {hi:.17g}, {float(item["width_delta"]):.17g}, '
                     f'{str(item["must_resolve"]).lower()}, {item["segment_offset"]}u, {item["segment_count"]}u}},')
    lines.append("};")
    return "\n".join(lines) + "\n"


def check_results(cases, oracle):
    by_name = {item["name"]: item for item in cases}
    for item in cases:
        if item["must_resolve"]:
            assert item["expected_status"] != 3, item["name"]
        if item["reverse_of"]:
            forward = by_name[item["reverse_of"]]
            first = oracle.geometry[forward["geometry_id"]]["segments"]
            second = oracle.geometry[item["geometry_id"]]["segments"]
            assert [segment["cell_id"] for segment in first] == [segment["cell_id"] for segment in reversed(second)]
        assert 0 <= item["expected_cells"] <= item["segment_count"] <= 40
    assert by_name["closed_right_root_next_missing"]["expected_status"] == 1
    assert by_name["closed_right_root_next_missing"]["first_lo"] == 2048
    assert by_name["closed_right_root_next_missing"]["expected_cells"] == 7
    assert by_name["missing_before_root"]["expected_status"] == 3
    assert by_name["missing_before_root"]["expected_cells"] == 0
    assert by_name["patch_three_roots"]["first_lo"] == 64
    assert by_name["patch_tangent_half"]["first_lo"] == 128
    assert by_name["patch_tangent_third"]["expected_status"] == 3
    assert by_name["patch_zero_segment"]["expected_status"] == 2


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--json", type=Path, default=ROOT / "engine/bench/results/s5-atlas-traversal/cases.json")
    parser.add_argument("--include", type=Path, default=ROOT / "engine/bench/atlas_cases.inc")
    args = parser.parse_args()
    fields, descriptors = make_fields(), make_descriptors()
    oracle = Oracle(fields, descriptors)
    rays = make_rays()
    cases = []
    for number, item in enumerate(rays):
        cases.append(oracle.resolve(item))
        if (number + 1) % 200 == 0:
            print(f"ATLAS_ORACLE_PROGRESS cases={number+1}/{len(rays)} geometry={len(oracle.geometry)}", flush=True)
    check_results(cases, oracle)
    for item in cases:
        item["first_lo_double"] = cell.outward(item["first_lo"], True)
        item["first_hi_double"] = cell.outward(item["first_hi"], False)
    result = {"format": "s5_atlas_fraction_enumeration_sturm_v1", "ticks_per_cell": 256,
              "bbox": [[0, 0, 0], [14, 14, 14]], "node_order": "x + 15*(y + 15*z)",
              "cell_order": "x + 14*(y + 14*z)", "root_isolation_width_local": "1/1180591620717411303424",
              "endpoint_policy": "closed segments; resident right-endpoint root precedes next missing brick",
              "oracle_timing": "offline before GPU wall budget; runtime raw equality certificate links exact nodes to atlas",
              "fields": fields, "descriptors": descriptors, "geometry": oracle.geometry,
              "cell_oracles": oracle.cell_oracles, "cases": cases}
    args.json.parent.mkdir(parents=True, exist_ok=True)
    args.include.parent.mkdir(parents=True, exist_ok=True)
    args.json.write_text(json.dumps(serialize(result), ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    args.include.write_text(cpp_inc(fields, descriptors, oracle.flat_segments, cases), encoding="utf-8")
    counts = {status: sum(item["expected_status"] == status for item in cases) for status in range(5)}
    print(f"ATLAS_ORACLE_PASS fields={len(fields)} descriptors={len(descriptors)} rays={len(cases)} "
          f"geometry={len(oracle.geometry)} segments={len(oracle.flat_segments)} local_oracles={len(oracle.cell_oracles)} "
          f"statuses={counts} must_resolve={sum(item['must_resolve'] for item in cases)}", flush=True)
    print(args.json)
    print(args.include)


if __name__ == "__main__":
    main()
