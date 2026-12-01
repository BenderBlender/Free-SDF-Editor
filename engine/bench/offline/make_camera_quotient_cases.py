"""Независимый Fraction-корпус для camera event quotient, без вызова solver.

Входные binary32 декодируются native struct, а ожидаемые ответы доказываются
рациональными сравнениями. Native division не моделируется: она обязана дать
verified canonical enclosure, либо стенд отдельно зафиксирует честный отказ.
"""

import argparse
import hashlib
import json
import math
import struct
from collections import Counter
from fractions import Fraction
from pathlib import Path


ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / "engine/bench/results/s5-camera-event/cases.json"
OUT_JSON = ROOT / "engine/bench/results/s5-camera-quotient/cases.json"
OUT_COVERAGE = ROOT / "engine/bench/results/s5-camera-quotient/coverage.json"
OUT_INC = ROOT / "engine/bench/camera_quotient_cases.inc"
UINT32_MAX = 0xffffffff
MASK64 = 0xffffffffffffffff
SIGN64 = 0x8000000000000000
GUARD_LOW = Fraction(1, 1 << 280)
GUARD_HIGH = Fraction(1 << 280)
MAX_STEPS = 4
EXACT, BRACKET = 0, 1
INVALID_EVENT, SEED_DOMAIN, ZERO_SEED = 10, 20, 21
CANDIDATE_DOMAIN, STEP_BUDGET, EXPANSION_FAILURE = 22, 23, 24
REASONS = {
    EXACT: "Exact", BRACKET: "Bracket", INVALID_EVENT: "InvalidEvent",
    SEED_DOMAIN: "SeedDomain", ZERO_SEED: "ZeroSeed",
    CANDIDATE_DOMAIN: "CandidateDomain", STEP_BUDGET: "StepBudget",
    EXPANSION_FAILURE: "ExpansionFailure",
}


def binary32(bits):
    # Binary32 -> binary64 точно; вычислений с FP32 и копии decoder HLSL нет.
    return struct.unpack("<f", struct.pack("<I", bits))[0]


def binary64(bits):
    return struct.unpack("<d", struct.pack("<Q", bits))[0]


def bits64(value):
    return struct.unpack("<Q", struct.pack("<d", value))[0]


def bits32(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def fraction32(bits):
    value = binary32(bits)
    return Fraction.from_float(value) if math.isfinite(value) else None


def face(face_value, origin_bits, direction_bits):
    return (0, face_value & UINT32_MAX, origin_bits, direction_bits)


def parameter(value_bits, unused_face=0, unused_direction=0):
    return (1, unused_face, value_bits, unused_direction)


def event_value(descriptor):
    kind, face_bits, origin_bits, direction_bits = descriptor
    origin = fraction32(origin_bits)
    if kind == 1:
        # Неиспользуемые поля Parameter не влияют на factory validity.
        return origin
    if kind != 0:
        return None
    direction = fraction32(direction_bits)
    if origin is None or direction is None or direction == 0:
        return None
    integer_face = struct.unpack("<i", struct.pack("<I", face_bits))[0]
    return (Fraction(integer_face) - origin) / direction


def fraction_json(value):
    if value is None:
        return None
    return {"numerator": str(value.numerator), "denominator": str(value.denominator)}


def canonical_enclosure(value):
    """Минимальные соседние doubles; их корректность проверяется Fraction."""
    if value == 0:
        return 0.0, 0.0
    candidate = float(value)
    assert math.isfinite(candidate)
    rounded = Fraction.from_float(candidate)
    if rounded == value:
        return candidate, candidate
    if rounded < value:
        lo, hi = candidate, math.nextafter(candidate, math.inf)
    else:
        lo, hi = math.nextafter(candidate, -math.inf), candidate
    # Даже преобразованию Fraction -> double не доверяем без сертификата.
    assert Fraction.from_float(lo) < value < Fraction.from_float(hi)
    assert math.nextafter(lo, math.inf) == hi
    return lo, hi


def guarded(value):
    if not math.isfinite(value):
        return False
    return value == 0 or GUARD_LOW <= abs(Fraction.from_float(value)) <= GUARD_HIGH


def failure(reason, steps):
    return 0, reason, steps, 0.0, 0.0


def expected(value, seeded, seed_bits):
    if value is None:
        return failure(INVALID_EVENT, 0)
    lo, hi = canonical_enclosure(value)
    if not seeded:
        return 1, EXACT if lo == hi else BRACKET, UINT32_MAX, lo, hi

    seed = binary64(seed_bits)
    if not guarded(seed):
        return failure(SEED_DOMAIN, 0)
    seed_fraction = Fraction.from_float(seed)
    if seed_fraction == value:
        return 1, EXACT, 0, lo, hi
    if seed == 0:
        return failure(ZERO_SEED, 0)

    # Это буквальный контракт четырёх соседних кандидатов, не арифметика
    # реализации: нет hi/lo, TwoSum, TwoProduct, residual expansion или divide.
    upward = seed_fraction < value
    direction = math.inf if upward else -math.inf
    candidate = seed
    for step in range(1, MAX_STEPS + 1):
        candidate = math.nextafter(candidate, direction)
        if not guarded(candidate):
            return failure(CANDIDATE_DOMAIN, step)
        rational_candidate = Fraction.from_float(candidate)
        if rational_candidate == value:
            return 1, EXACT, step, lo, hi
        if (upward and rational_candidate > value) or (not upward and rational_candidate < value):
            return 1, BRACKET, step, lo, hi
    return failure(STEP_BUDGET, MAX_STEPS)


def offset_ulps(value, offset):
    direction = math.inf if offset > 0 else -math.inf
    for _ in range(abs(offset)):
        value = math.nextafter(value, direction)
    return value


def seed_class(bits):
    value = binary64(bits)
    if math.isnan(value):
        return "nan"
    if math.isinf(value):
        return "infinity"
    if value == 0:
        return "negative_zero" if bits & SIGN64 else "positive_zero"
    if not guarded(value):
        return "finite_outside_guard"
    return "guarded_negative" if value < 0 else "guarded_positive"


def cases():
    source_bytes = SOURCE.read_bytes()
    source = json.loads(source_bytes.decode("utf-8"))
    imported = list(dict.fromkeys(tuple(d) for row in source["cases"] for d in (row["a"], row["b"])))
    source_hash = hashlib.sha256(source_bytes).hexdigest()
    rows, by_key = [], {}

    def add(name, descriptor, seeded=False, seed=0, tags=()):
        key = (tuple(descriptor), bool(seeded), seed)
        if key in by_key:
            # Один и тот же вход не становится новым испытанием из-за имени.
            existing = by_key[key]
            existing["tags"] = sorted(set(existing["tags"]) | set(tags))
            existing["aliases"].append(name)
            return
        value = event_value(descriptor)
        valid, reason, steps, lo, hi = expected(value, seeded, seed)
        if value is not None:
            lower, upper = canonical_enclosure(value)
            canonical = [f"0x{bits64(lower):016x}", f"0x{bits64(upper):016x}"]
            assert value == 0 or Fraction(1, 1 << 277) < abs(value) < Fraction(1 << 278)
        else:
            canonical = None
        row = {
            "name": name, "descriptor": list(descriptor), "seeded": int(seeded),
            "seed_bits": f"0x{seed:016x}", "expected_valid": valid,
            "expected_reason": reason, "expected_steps": steps,
            "expected_lo_bits": f"0x{bits64(lo):016x}",
            "expected_hi_bits": f"0x{bits64(hi):016x}",
            "true_rational": fraction_json(value), "canonical_enclosure_bits": canonical,
            "tags": sorted(set(tags)), "aliases": [],
        }
        rows.append(row)
        by_key[key] = row

    for index, descriptor in enumerate(imported):
        add(f"native-imported-{index:03d}", descriptor, tags=("native", "imported-event-descriptor"))

    anchors = {
        "exact-positive-one": parameter(bits32(1.0)),
        "exact-negative-one": parameter(bits32(-1.0)),
        "parameter-positive-minsub": parameter(0x00000001),
        "parameter-negative-minsub": parameter(0x80000001),
        "parameter-positive-maxfinite": parameter(0x7f7fffff),
        "parameter-negative-maxfinite": parameter(0xff7fffff),
        "positive-third": face(1, 0, bits32(3.0)),
        "negative-third": face(-1, 0, bits32(3.0)),
        "minimum-positive-scale": face(0, 0x80000001, 0x7f7fffff),
        "minimum-negative-scale": face(0, 0x00000001, 0x7f7fffff),
        "maximum-positive-scale": face(0x7fffffff, 0xff7fffff, 0x00000001),
        "maximum-negative-scale": face(-0x80000000, 0x7f7fffff, 0x00000001),
        "positive-double-halfway": face(1, bits32(-math.ldexp(1.0, -53)), bits32(1.0)),
        "negative-double-halfway": face(-1, bits32(math.ldexp(1.0, -53)), bits32(1.0)),
    }
    extras = {
        "positive-zero-parameter": parameter(0),
        "negative-zero-parameter": parameter(0x80000000),
        "positive-low-numerator": face(1, bits32(-math.ldexp(1.0, -100)), bits32(1.0)),
        "negative-low-numerator": face(-1, bits32(math.ldexp(1.0, -100)), bits32(1.0)),
        "zero-face-negative-D": face(-1, bits32(-1.0), 0x80000001),
        "parameter-ignored-NaN-fields": parameter(bits32(1.0), 0xffffffff, 0x7fc00001),
    }
    for name, descriptor in {**anchors, **extras}.items():
        add("native-" + name, descriptor, tags=("native", "focused"))

    offsets = (-32, -5, -4, -3, -1, 0, 1, 3, 4, 5, 32)
    for name, descriptor in anchors.items():
        lower, _ = canonical_enclosure(event_value(descriptor))
        for offset in offsets:
            add(f"seed-{name}-floor-offset-{offset:+d}", descriptor, True,
                bits64(offset_ulps(lower, offset)),
                ("seeded", "ulp-neighborhood", name, f"floor-offset:{offset:+d}"))

    low, high = float(GUARD_LOW), float(GUARD_HIGH)
    domain_seeds = {
        "positive-zero": 0, "negative-zero": SIGN64,
        "positive-infinity": 0x7ff0000000000000, "negative-infinity": 0xfff0000000000000,
        "positive-qNaN": 0x7ff8000000000042, "negative-qNaN": 0xfff8000000000042,
        "positive-sNaN": 0x7ff0000000000001, "negative-sNaN": 0xfff0000000000001,
        "positive-lower-bound": bits64(low), "negative-lower-bound": bits64(-low),
        "positive-below-lower": bits64(math.nextafter(low, 0.0)),
        "negative-below-lower": bits64(math.nextafter(-low, 0.0)),
        "positive-upper-bound": bits64(high), "negative-upper-bound": bits64(-high),
        "positive-above-upper": bits64(math.nextafter(high, math.inf)),
        "negative-above-upper": bits64(math.nextafter(-high, -math.inf)),
        "positive-minnormal64": 0x0010000000000000, "negative-minnormal64": 0x8010000000000000,
        "positive-minsubnormal64": 1, "negative-minsubnormal64": SIGN64 | 1,
    }
    for offset in (1, 3, 4):
        value = offset_ulps(low, offset)
        domain_seeds[f"positive-lower-plus-{offset}ulp"] = bits64(value)
        domain_seeds[f"negative-lower-plus-{offset}ulp"] = bits64(-value)
    for name, descriptor in {
        "zero": parameter(0), "positive": parameter(bits32(1.0)),
        "negative": parameter(bits32(-1.0)),
    }.items():
        for seed_name, seed in domain_seeds.items():
            add(f"domain-{name}-{seed_name}", descriptor, True, seed,
                ("seeded", "seed-domain-matrix", name, seed_name))

    for index, descriptor in enumerate(d for d in imported if event_value(d) is None):
        for name, seed in (("zero", 0), ("finite", bits64(1.0)), ("NaN", 0x7ff8000000000042)):
            add(f"invalid-priority-{index:02d}-{name}", descriptor, True, seed,
                ("seeded", "invalid-event-priority", name))

    # У ±0 разные raw input, но единственный exact numerical answer +0.
    for seed in (0, SIGN64):
        add("negative-zero-parameter-seed-" + ("negative" if seed else "positive"),
            parameter(0x80000000), True, seed, ("seeded", "zero-canonicalization"))
    assert len(rows) == len(by_key) <= 500, len(rows)
    return rows, imported, source_hash


def coverage(rows, imported, source_hash):
    seeded = [r for r in rows if r["seeded"]]
    native = [r for r in rows if not r["seeded"]]
    count_reason = lambda rs: {str(k): sum(r["expected_reason"] == k for r in rs) for k in REASONS}
    histogram = lambda values: dict(sorted(Counter(values).items()))
    result = {
        "format": "s5-camera-quotient-coverage-v1", "source_event_cases_sha256": source_hash,
        "count": len(rows), "distinct_input_count": len(rows),
        "unique_descriptor_count": len({tuple(r["descriptor"]) for r in rows}),
        "imported_unique_descriptor_count": len(imported),
        "native_count": len(native), "seeded_count": len(seeded),
        "native_expected_valid": sum(r["expected_valid"] for r in native),
        "seeded_expected_valid": sum(r["expected_valid"] for r in seeded),
        "expected_reason_counts": count_reason(rows),
        "native_reason_counts": count_reason(native), "seeded_reason_counts": count_reason(seeded),
        "seeded_steps_counts": histogram(str(r["expected_steps"]) for r in seeded),
        "seed_classes": histogram(seed_class(int(r["seed_bits"], 16)) for r in seeded),
        "ulp_offsets": histogram(tag for r in seeded for tag in r["tags"] if tag.startswith("floor-offset:")),
        "expected_candidate_domain_steps": histogram(str(r["expected_steps"]) for r in seeded
                                                       if r["expected_reason"] == CANDIDATE_DOMAIN),
        "native_step_policy": "UINT32_MAX for valid native; zero for invalid event",
        "duplicates": "Identical descriptor/mode/seed inputs are merged with aliases; no padding rows.",
        "reason_22_note": "Reachable: zero/opposite-sign event with seed at the inner guard boundary, including refusal on step 4.",
        "reason_24_note": "Not expected: guarded factory products/expansions cannot underflow, overflow or exceed capacity under the arithmetic contract; no forged CameraEvent tuples.",
        "oracle": "native struct binary32 decode -> Fraction.from_float; canonical adjacent binary64 enclosure; up to four math.nextafter candidates checked with exact Fraction comparisons",
    }
    assert set(tuple(r["descriptor"]) for r in native).issuperset(imported)
    assert all(result["seeded_reason_counts"][str(k)] > 0 for k in (0, 1, 10, 20, 21, 22, 23))
    assert result["expected_reason_counts"][str(EXPANSION_FAILURE)] == 0
    assert result["expected_candidate_domain_steps"].get("1", 0) > 0
    assert result["expected_candidate_domain_steps"].get("4", 0) > 0
    for step in range(5):
        assert any(r["seeded"] and r["expected_valid"] and r["expected_steps"] == step for r in rows)
    return result


def include_text(rows, source_hash):
    lines = [
        "// Сгенерировано make_camera_quotient_cases.py; эталон не вызывает camera_quotient.hlsli.",
        "// Исходный event corpus SHA256: " + source_hash,
        "// Поля: name, descriptor[4], seeded, seed_bits, expected_valid/reason/steps, expected_lo/hi_bits.",
        "constexpr CameraQuotientCase camera_quotient_cases[] = {",
    ]
    for row in rows:
        descriptor = ", ".join(f"0x{x:08x}u" for x in row["descriptor"])
        lines.append('    {"%s", {%s}, %du, %sull, %du, %du, %du, %sull, %sull},' % (
            row["name"], descriptor, row["seeded"], row["seed_bits"],
            row["expected_valid"], row["expected_reason"], row["expected_steps"],
            row["expected_lo_bits"], row["expected_hi_bits"]))
    return "\n".join(lines + ["};", ""])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--check", action="store_true", help="Проверить артефакты без перезаписи")
    args = parser.parse_args()
    rows, imported, source_hash = cases()
    summary = coverage(rows, imported, source_hash)
    document = {
        "format": "s5-camera-quotient-cases-v1", "count": len(rows),
        "source_event_cases": str(SOURCE.relative_to(ROOT)).replace("\\", "/"),
        "source_event_cases_sha256": source_hash,
        "max_neighbor_steps": MAX_STEPS, "reason_codes": {str(k): v for k, v in REASONS.items()},
        "seed_bits_policy": "raw binary64; native cases carry +0 unused seed",
        "endpoint_policy": "minimal adjacent enclosure or exact point; exact zero and refusals canonical +0",
        "cases": rows,
    }
    artifacts = {
        OUT_JSON: json.dumps(document, ensure_ascii=False, indent=2) + "\n",
        OUT_COVERAGE: json.dumps(summary, ensure_ascii=False, indent=2) + "\n",
        OUT_INC: include_text(rows, source_hash),
    }
    for path, contents in artifacts.items():
        encoded = contents.encode("utf-8")
        if args.check:
            assert path.read_bytes() == encoded, f"Artifact mismatch: {path}"
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(encoded)
    print(json.dumps({"mode": "check" if args.check else "write", "count": len(rows),
                      "native": summary["native_count"], "seeded": summary["seeded_count"],
                      "reasons": summary["expected_reason_counts"]}, ensure_ascii=False))


if __name__ == "__main__":
    main()
