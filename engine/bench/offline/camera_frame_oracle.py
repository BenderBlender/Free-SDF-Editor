"""Независимый Fraction-эталон геометрии кадров S5."""

from __future__ import annotations

import argparse
from array import array
from bisect import bisect_left, bisect_right
from collections import Counter
import csv
from dataclasses import dataclass, field
from fractions import Fraction as Q
from itertools import product
import json
from math import prod
from pathlib import Path
import random
import sys
from time import perf_counter

from make_camera_cell_cases import field_polynomial, roots_for
from make_camera_dda_cases import closed_slab, fraction32, make_ray, midpoint_owner, point, projected_candidates

ROOT = Path(__file__).resolve().parents[3]
MISSING_JOB = 0xFFFFFFFF
BRICK_PITCH = 7
BRICK_NODES = 8
MIN_COORD = -(1 << 31)
MAX_COORD = (1 << 31) - 1


@dataclass(frozen=True)
class Ray:
    origin: tuple[Q, Q, Q]
    direction: tuple[Q, Q, Q]
    clip: tuple[Q, Q]


def decode_ray(raw):
    if isinstance(raw, dict):
        raw = (*raw["origin"], *raw["direction"], raw["near_bits"], raw["far_bits"])
    if len(raw) != 8 or any(type(word) is not int or not 0 <= word <= MISSING_JOB for word in raw):
        raise ValueError("Ожидаются восемь сырых слов uint32")
    decoded = tuple(map(fraction32, raw))
    origin, direction, clip = decoded[:3], decoded[3:6], decoded[6:]
    if None in decoded or not any(direction) or not 0 <= clip[0] <= clip[1]:
        raise ValueError("Неконечный или вырожденный camera ray")
    return Ray(origin, direction, clip)


@dataclass(frozen=True)
class Segment:
    index: tuple[int, int, int]
    lower: tuple[int, int, int]
    interval: tuple[Q, Q]


def upper_corner(lower, pitch):
    return tuple(coord + pitch for coord in lower)


def grid_counts(lower, upper, pitch):
    if (len(lower) != 3 or len(upper) != 3 or pitch not in (1, BRICK_PITCH) or
            any(type(x) is not int or not MIN_COORD <= x <= MAX_COORD for x in (*lower, *upper))):
        raise ValueError("Несовместимые границы целочисленной сетки")
    extents = [hi - lo for lo, hi in zip(lower, upper)]
    if any(extent <= 0 or extent % pitch for extent in extents):
        raise ValueError("Границы сетки не сходятся с шагом")
    return tuple(extent // pitch for extent in extents)


def axis_slabs(indices, base, pitch, origin, direction, domain):
    if direction == 0:
        # Точная проекция уже удостоверила пересечение обоих closed faces.
        return [(domain[0], domain[1], index) for index in indices]
    if direction < 0:
        indices = reversed(indices)
    intervals = []
    for index in indices:
        lower = base + pitch * index
        start, end = sorted(((lower - origin) / direction, (lower + pitch - origin) / direction))
        intervals.append((max(start, domain[0]), min(end, domain[1]), index))
    return intervals


def enumerate_segments(ray, lower, upper, pitch, stats=None):
    """Enumerate closed grid AABBs by joining exact 1-D slab lists; stats is a Counter."""
    counts = grid_counts(lower, upper, pitch)
    domain = closed_slab(ray.origin, ray.direction, ray.clip, lower, upper)
    if domain is None:
        return "Outside", None, ()
    if domain[0] == domain[1]:
        return "Grazing", domain, ()

    ranges = projected_candidates(ray.origin, ray.direction, domain, lower, counts, pitch)
    axes = [axis_slabs(*args) for args in zip(ranges, lower, (pitch,) * 3, ray.origin, ray.direction, (domain,) * 3)]
    # На каждой оси closed интервалы упорядочены по обоим концам. Отбор
    # bisect оставляет все прямоугольные пересечения, включая касания.
    y_start = [item[0] for item in axes[1]]
    y_end = [item[1] for item in axes[1]]
    z_start = [item[0] for item in axes[2]]
    z_end = [item[1] for item in axes[2]]
    hits = []
    counts_by_kind = {"projected_boxes": prod(map(len, ranges)), "closed_boxes": 0, "point_contacts": 0, "other_owner": 0}
    for x0, x1, x in axes[0]:
        y_first = bisect_left(y_end, x0)
        y_last = bisect_right(y_start, x1)
        for y0, y1, y in axes[1][y_first:y_last]:
            xy0, xy1 = max(x0, y0), min(x1, y1)
            z_first = bisect_left(z_end, xy0)
            z_last = bisect_right(z_start, xy1)
            for z0, z1, z in axes[2][z_first:z_last]:
                counts_by_kind["closed_boxes"] += 1
                t0, t1 = max(xy0, z0), min(xy1, z1)
                if t0 == t1:
                    counts_by_kind["point_contacts"] += 1
                    continue
                index = x, y, z
                midpoint = point(ray.origin, ray.direction, (t0 + t1) / 2)
                if midpoint_owner(midpoint, lower, counts, pitch) != index:
                    counts_by_kind["other_owner"] += 1
                    continue
                corner = tuple(lo + i * pitch for i, lo in zip(index, lower))
                hits.append(Segment(index, corner, (t0, t1)))

    hits.sort(key=lambda item: item.interval)
    last = domain[0]
    for segment in hits:
        t0, t1 = segment.interval
        if t0 != last or not t0 < t1:
            raise ArithmeticError("Разрыв или наложение точного покрытия grid")
        last = t1
    if last != domain[1] or len(hits) > sum(counts) - 2:
        raise ArithmeticError("Не выполнено полное покрытие grid или превышен segment bound")
    if stats is not None:
        prefix = "brick" if pitch == BRICK_PITCH else "cell"
        stats.update({f"{prefix}_{name}": count for name, count in counts_by_kind.items()})
    return "Active", domain, tuple(hits)


class LookupRefusal(ValueError):
    def __init__(self, reason):
        self.reason = reason
        super().__init__(reason)


@dataclass(frozen=True)
class Brick:
    job: int
    values: tuple[int, ...]
    sign: int


def sign_summary(values):
    minimum, maximum = min(values), max(values)
    return minimum, maximum, 1 if minimum > 0 else 2 if maximum < 0 else 0


def atlas_values(raw_i16):
    values = array("h")
    values.frombytes(raw_i16)
    if sys.byteorder != "little":
        values.byteswap()
    return values


class Atlas:
    """Снимок сырых little-endian узлов X-fast и логического lookup.

    Размеры буферов проверяются один раз, каждая используемая запись job и
    её raw summary проверяются до чтения узлов дочерней ячейки.
    """

    def __init__(self, lower, upper, extent, lookup, jobs, raw_i16, summaries=None):
        self.lower, self.upper = tuple(lower), tuple(upper)
        self.counts = grid_counts(self.lower, self.upper, BRICK_PITCH)
        self.extent = tuple(extent)
        if (len(self.extent) != 3 or any(type(n) is not int or n <= 0 for n in self.extent) or
                len(raw_i16) != 2 * prod(self.extent) or len(lookup) != prod(self.counts) or
                (summaries is not None and len(summaries) != len(jobs))):
            raise ValueError("Несовместимые длины atlas/lookup/summary")
        self.raw_values = atlas_values(raw_i16)
        self.lookup, self.jobs, self.summaries = tuple(lookup), tuple(jobs), summaries
        self._bricks = {}

    def brick(self, segment):
        nx, ny, _ = self.counts
        ix, iy, iz = segment.index
        job_id = self.lookup[ix + nx * (iy + ny * iz)]
        if job_id == MISSING_JOB:
            raise LookupRefusal("Missing")
        if type(job_id) is not int or not 0 <= job_id < len(self.jobs):
            raise LookupRefusal("Metadata")
        job = self.jobs[job_id]
        if not isinstance(job, dict):
            raise LookupRefusal("Metadata")
        lower, physical = job.get("lattice_base"), job.get("atlas_base")
        if (not isinstance(lower, (list, tuple)) or tuple(lower) != segment.lower or
                any(type(n) is not int for n in lower) or not isinstance(physical, (list, tuple)) or len(physical) != 3 or
                any(type(n) is not int or n < 0 or n % BRICK_NODES or n + BRICK_NODES > extent
                    for n, extent in zip(physical, self.extent))):
            raise LookupRefusal("Metadata")
        if job_id in self._bricks:
            return self._bricks[job_id]

        width, height, _ = self.extent
        ox, oy, oz = physical
        values = []
        for z, y in product(range(BRICK_NODES), repeat=2):
            first = ox + width * (oy + y + height * (oz + z))
            values.extend(self.raw_values[first:first + BRICK_NODES])
        if -32768 in values:
            raise LookupRefusal("RawCode")
        minimum, maximum, sign = sign_summary(values)
        if self.summaries is not None:
            stated = self.summaries[job_id]
            if (not isinstance(stated, dict) or
                    (stated.get("minimum"), stated.get("maximum"), stated.get("sign")) != (minimum, maximum, sign)):
                raise LookupRefusal("SnapshotBinding")

        brick = Brick(job_id, tuple(values), sign)
        self._bricks[job_id] = brick
        return brick


def cell_nodes(brick, cell):
    x, y, z = cell.index
    if not all(0 <= axis < BRICK_PITCH for axis in cell.index):
        raise ArithmeticError("Дочерняя ячейка вышла за границы brick")
    first = x + BRICK_NODES * (y + BRICK_NODES * z)
    return tuple(brick.values[first + (corner & 1) + BRICK_NODES * ((corner >> 1) & 1)
                              + BRICK_NODES**2 * (corner >> 2)] for corner in range(8))


def exact_cell_polynomial(ray, segment, nodes):
    a, b = [tuple(coordinate - base for coordinate, base in zip(point(ray.origin, ray.direction, t), segment.lower))
            for t in segment.interval]
    if a == b or not all(0 <= coordinate <= 1 for coordinate in (*a, *b)):
        raise ArithmeticError("Точный child segment вне единичной ячейки")
    return field_polynomial(nodes, a, b)


@dataclass(frozen=True)
class BrickVisit:
    segment: Segment
    job: int | None = None
    sign: int | None = None


@dataclass(frozen=True)
class CellVisit:
    segment: Segment
    job: int
    nodes: tuple[int, ...]


@dataclass
class Trace:
    status: str
    reason: str
    domain: tuple[Q, Q] | None = None
    bricks: list[BrickVisit] = field(default_factory=list)
    cells: list[CellVisit] = field(default_factory=list)
    refusal_region: tuple[Q, Q] | None = None
    polynomial: tuple[Q, ...] | None = None
    first_root: dict | None = None


def trace_ray(raw32, atlas, stats=None):
    """Вычисляет доказанный наблюдаемый префикс, начиная от raw camera ray."""
    try:
        ray = decode_ray(raw32)
    except (ValueError, TypeError, KeyError):
        return Trace("Invalid", "Ray")
    geometry, domain, segments = enumerate_segments(ray, atlas.lower, atlas.upper, BRICK_PITCH, stats)
    if geometry == "Outside":
        return Trace("Miss", "Outside")
    if geometry == "Grazing":
        return Trace("Unresolved", "Grazing", domain, refusal_region=domain)

    result = Trace("Miss", "Finished", domain)
    for segment in segments:
        try:
            brick = atlas.brick(segment)
        except LookupRefusal as error:
            result.status = "Unresolved" if error.reason == "Missing" else "Invalid"
            result.reason, result.refusal_region = error.reason, segment.interval
            result.bricks.append(BrickVisit(segment))
            return result
        result.bricks.append(BrickVisit(segment, brick.job, brick.sign))
        if brick.sign != 0:
            continue

        geometry, child_domain, child_segments = enumerate_segments(
            ray, segment.lower, upper_corner(segment.lower, BRICK_PITCH), 1, stats)
        if geometry != "Active" or child_domain != segment.interval:
            raise ArithmeticError("Точное покрытие дочерними ячейками отличается от brick")
        for cell in child_segments:
            nodes = cell_nodes(brick, cell)
            result.cells.append(CellVisit(cell, brick.job, nodes))
            # Трилинейные угловые веса неотрицательны и суммируются в 1.
            if sign_summary(nodes)[2] != 0:
                continue
            polynomial = exact_cell_polynomial(ray, cell, nodes)
            if stats is not None:
                stats["polynomials"] += 1
            kind, _, first_root = roots_for(polynomial, *cell.interval)
            if kind != "Miss":
                result.status, result.reason = kind, "FirstRoot"
                result.polynomial, result.first_root = polynomial, first_root
                return result
    return result


def exhaustive(ray, lower, upper, pitch):
    """Прямой эталон на малых сетках для projected join selftest."""
    counts = grid_counts(lower, upper, pitch)
    visits = []
    for index in product(*(range(n) for n in counts)):
        base = tuple(lo + i * pitch for lo, i in zip(lower, index))
        span = closed_slab(ray.origin, ray.direction, ray.clip, base, upper_corner(base, pitch))
        if span is not None and span[0] < span[1]:
            midpoint = point(ray.origin, ray.direction, (span[0] + span[1]) / 2)
            if midpoint_owner(midpoint, lower, counts, pitch) == index:
                visits.append(Segment(index, base, span))
    return tuple(sorted(visits, key=lambda val: val.interval))


def pair_atlas(lookup, sample, summaries=None):
    jobs = [{"lattice_base": (offset * 7, 0, 0), "atlas_base": (offset * 8, 0, 0)} for offset in range(2)]
    values = array("h", (sample(x % 8, y, z) for z, y, x in product(range(8), range(8), range(16))))
    if sys.byteorder != "little":
        values.byteswap()
    return Atlas((0, 0, 0), (14, 7, 7), (16, 8, 8), lookup, jobs, values.tobytes(), summaries)


def selftest():
    rng = random.Random(0x53354652)
    for index in range(160):
        pitch = (1, 7)[index % 2]
        lower = tuple(rng.randrange(-5, 3) for _ in range(3))
        upper = tuple(lo + pitch * rng.randrange(1, 5) for lo in lower)
        origin = tuple(rng.randrange(2 * lo - 2, 2 * hi + 3) / 2 for lo, hi in zip(lower, upper))
        direction = tuple(rng.randrange(-4, 5) / 2 for _ in range(3))
        ray = decode_ray(make_ray(origin, direction if any(direction) else (0, 0, 1), 0, 12))
        _, _, projected = enumerate_segments(ray, lower, upper, pitch)
        assert projected == exhaustive(ray, lower, upper, pitch)

    stats = Counter()
    tied = decode_ray(make_ray((0, 0, 0), (1, 1, 1), 0, 2))
    _, _, cells = enumerate_segments(tied, (0, 0, 0), (2, 2, 2), 1, stats)
    assert [item.lower for item in cells] == [(0, 0, 0), (1, 1, 1)] and stats["cell_point_contacts"] == 6
    epsilon = Q(1, 1 << 149)
    unequal = decode_ray(make_ray((-epsilon, -2 * epsilon, .25), (1, 1, -0.0), 0, 2))
    _, _, cells = enumerate_segments(unequal, (0, 0, 0), (2, 2, 1), 1)
    assert cells[1].lower == (1, 0, 0) and cells[1].interval == (1 + epsilon, 1 + 2 * epsilon)

    atlas = pair_atlas((0, MISSING_JOB), lambda x, y, z: x - 7)
    forward = trace_ray(make_ray((-1, .25, .25), (1, 0, 0), 0, 20), atlas)
    assert forward.status == "Hit" and len(forward.bricks) == 1 and forward.cells[-1].segment.lower == (6, 0, 0)
    assert forward.first_root["provenance"] == "Exit" and forward.first_root["t_lo"] == {"numerator": "8", "denominator": "1"}
    backward = trace_ray(make_ray((15, .25, .25), (-1, 0, 0), 0, 20), atlas)
    assert backward.status == "Unresolved" and backward.reason == "Missing" and not backward.cells
    assert backward.refusal_region == (1, 8)
    atlas = pair_atlas((0, 1), lambda x, y, z: y)
    for x, final_cell_x in ((7, 7), (14, 13)):
        along = trace_ray(make_ray((x, -1, .25), (-0.0, 1, 0), 0, 20), atlas)
        assert along.status == "Hit" and along.bricks[0].job == 1
        assert along.cells[0].segment.lower == (final_cell_x, 0, 0)
    grazing = trace_ray(make_ray((-1, 1, .25), (1, -1, 0), 0, 20), atlas)
    assert grazing.status == "Unresolved" and grazing.reason == "Grazing" and grazing.refusal_region == (1, 1)
    atlas = pair_atlas((0, 1), lambda x, y, z: y, [{"minimum": 1, "maximum": 7, "sign": 1}] * 2)
    bad = trace_ray(make_ray((-1, .25, .25), (1, 0, 0), 0, 20), atlas)
    assert bad.status == "Invalid" and bad.reason == "SnapshotBinding" and not bad.cells
    raw = make_ray((-1, .25, .25), (1, 0, 0), 0, 20)
    malformed = trace_ray(raw, pair_atlas((0, 99), lambda x, y, z: 1))
    assert malformed.status == "Invalid" and malformed.reason == "Metadata" and len(malformed.bricks) == 2
    sentinel = trace_ray(raw, pair_atlas((0, 1), lambda x, y, z: -32768))
    assert sentinel.status == "Invalid" and sentinel.reason == "RawCode" and not sentinel.cells
    print("Fraction frame geometry selftest PASS: 160 random comparisons, 2 ties and 8 prefix fixtures")


def load_resident_example():
    # Только адаптер уже сохранённого S5 resident fixture. Формат dump кадра
    # сможет напрямую передать normalized jobs/lookup/raw в Atlas.
    folder = ROOT / "engine/bench/results/s5-resident-scene/Release"
    meta = json.loads((folder / "atlas.json").read_text(encoding="utf-8"))
    resident = json.loads((folder / "resident-scene.json").read_text(encoding="utf-8"))
    summaries = [{"minimum": item["min"], "maximum": item["max"], "sign": item["sign"]}
                 for item in resident["summaries"]]
    with (folder / "programs.csv").open(encoding="utf-8", newline="") as source:
        rows = list(csv.DictReader(source))
    coords = [tuple(int(row[name]) for name in ("bx", "by", "bz")) for row in rows]
    lower = tuple(min(axis) * BRICK_PITCH for axis in zip(*coords))
    upper = tuple((max(axis) + 1) * BRICK_PITCH for axis in zip(*coords))
    nx, ny, nz = grid_counts(lower, upper, BRICK_PITCH)
    lookup = [MISSING_JOB] * (nx * ny * nz)
    jobs = []
    for index, (row, coord) in enumerate(zip(rows, coords)):
        assert int(row["job"]) == index, "Неверный порядок resident jobs"
        base = tuple(x * BRICK_PITCH for x in coord)
        ix, iy, iz = ((x - lo) // BRICK_PITCH for x, lo in zip(base, lower))
        logical_offset = ix + nx * (iy + ny * iz)
        assert lookup[logical_offset] == MISSING_JOB, "Повторный resident brick"
        lookup[logical_offset] = index
        jobs.append({"lattice_base": base, "atlas_base": tuple(BRICK_NODES * int(row[key]) for key in ("sx", "sy", "sz"))})
    return Atlas(lower, upper, meta["extent"], lookup, jobs, (folder / "atlas.i16").read_bytes(), summaries)


def probe_resident():
    atlas = load_resident_example()
    stats, statuses = Counter(), Counter()
    start = perf_counter()
    # Диагностическая регулярная сетка косых лучей, не выгрузка кадра.
    for y, x in product(range(36), range(64)):
        raw = make_ray((-96 + 3 * x, -61 + 3.25 * y, -23), (1 / 3, 0.2, 1), 0, 55)
        hit = trace_ray(raw, atlas, stats)
        statuses[(hit.status, hit.reason)] += 1
    print(json.dumps({"probe_rays": sum(statuses.values()), "wall_seconds": round(perf_counter() - start, 3),
                      "statuses": {"/".join(key): count for key, count in statuses.items()}, **stats}, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--selftest", action="store_true")
    parser.add_argument("--probe-resident", action="store_true")
    args = parser.parse_args()
    if not (args.selftest or args.probe_resident):
        parser.error("Требуется --selftest или --probe-resident")
    if args.selftest:
        selftest()
    if args.probe_resident:
        probe_resident()


if __name__ == "__main__":
    main()
