import argparse
import json
import math
import random
import struct
from fractions import Fraction
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
OUT_JSON = ROOT / "engine/bench/results/s5-camera-event/cases.json"
OUT_INC = ROOT / "engine/bench/camera_event_cases.inc"
OUT_COVERAGE = ROOT / "engine/bench/results/s5-camera-event/coverage.json"
MASK32 = 0xffffffff


def f32_fraction(bits):
    bits &= MASK32
    sign = -1 if bits >> 31 else 1
    exp = (bits >> 23) & 255
    mant = bits & 0x7fffff
    if exp == 255:
        return None
    if exp == 0:
        n, e = mant, -149
    else:
        n, e = (1 << 23) | mant, exp - 150
    return Fraction(sign * n * (1 << max(e, 0)), 1 << max(-e, 0))


def double_bits(value):
    return struct.unpack("<Q", struct.pack("<d", value))[0]


def decode_expected(bits):
    value = f32_fraction(bits)
    if value is None:
        return False, 0
    # Преобразование конечного binary32 в Python float точно.
    if (bits & 0x7fffffff) == 0:
        return True, (0x8000000000000000 if bits >> 31 else 0)
    return True, double_bits(float(value))


def event(desc):
    kind, face_word, value_bits, direction_bits = desc
    face = face_word if face_word < 0x80000000 else face_word - 0x100000000
    if kind == 0:
        o = f32_fraction(value_bits)
        d = f32_fraction(direction_bits)
        if o is None or d is None or d == 0:
            return None
        return Fraction(face - o, d)
    if kind == 1:
        p = f32_fraction(value_bits)
        # Поля face/direction у Parameter не участвуют в событии.
        return p
    return None


def descriptor(kind, face=0, value=0, direction=0):
    return [kind & MASK32, face & MASK32, value & MASK32, direction & MASK32]


def pair(name, a, b, axis_a=None, axis_b=None, group=None):
    ea, eb = event(a), event(b)
    valid = ea is not None and eb is not None
    order = (ea > eb) - (ea < eb) if valid else 0
    raw = [a[2], a[3], b[2], b[3]]
    mask = 0
    decoded = []
    for i, bits in enumerate(raw):
        ok, out = decode_expected(bits)
        if ok:
            mask |= 1 << i
        decoded.append(out)
    return {
        "name": name,
        "a": a, "b": b,
        "axis_a": axis_a, "axis_b": axis_b,
        "group": group,
        "expected_valid": int(valid), "expected_order": order,
        "decode_valid_mask": mask,
        "decoded_bits": [f"0x{x:016x}" for x in decoded],
        "fraction_a": frac_json(ea), "fraction_b": frac_json(eb),
    }


def frac_json(value):
    return None if value is None else {"numerator": str(value.numerator), "denominator": str(value.denominator)}


def finite_values():
    return [0x00000000, 0x80000000, 0x00000001, 0x00000002, 0x003fffff,
            0x007fffff, 0x00800000, 0x3f000000, 0x3f800000, 0xbf800000,
            0x40000000, 0xc0000000, 0x7f7fffff, 0xff7fffff]


def face(k, origin, direction): return descriptor(0, k, origin, direction)
def param(bits): return descriptor(1, 0, bits, 0)


def generate():
    out = []
    # 128 сравнений параметров: оба знака нуля и разные конечные значения.
    vals = finite_values() + [0x00000003, 0x00800001, 0x3f800001, 0xbf7fffff]
    for i in range(128):
        out.append(pair(f"parameter-{i:03d}", param(vals[i % len(vals)]), param(vals[(i * 7 + 3) % len(vals)]), group=f"parameter-{i//3}"))

    # 128 точных равенств плоскостей на разных осях и масштабах луча.
    for i in range(128):
        k = [-2147483648, -3, -1, 0, 1, 3, 2147483647][i % 7]
        d1 = [0x3f800000, 0x40000000, 0xbf800000, 0xc0000000][i % 4]
        # Make a's time exactly k/d1; b scales both displacement and direction.
        scale = 1 if abs(k) > 200000000 else [2, 4, 8][i % 3]
        dval = f32_fraction(d1)
        t_num = Fraction(k, 1) / dval
        # For representable integer-scaled tie, use k2 and d2 as exact scale.
        k2 = int(k * scale)
        d2val = dval * scale
        d2 = double_to_f32_bits(float(d2val))
        a = face(k, 0x00000000, d1)
        b = face(k2, 0x80000000, d2)
        out.append(pair(f"face-tie-{i:03d}", a, b, i % 3, (i + 1) % 3, f"tie-{i//2}"))

    # Направленные малые/крайние значения закрывают обязательную raw-bit матрицу.
    directed_directions = [0x00000001, 0x80000001, 0x007fffff, 0x807fffff,
                           0x00800000, 0x80800000, 0xff7fffff]
    directed_cases = [
        (face(1, 0, directed_directions[0]), face(2, 0, 0x00000002)),
        (face(-1, 0, directed_directions[1]), face(-2, 0, 0x80000002)),
        (face(1, 0, directed_directions[2]), face(2, 0, 0x00fffffe)),
        (face(-1, 0, directed_directions[3]), face(-2, 0, 0x80fffffe)),
        (face(1, 0, directed_directions[4]), face(2, 0, 0x01000000)),
        (face(-1, 0, directed_directions[5]), face(-2, 0, 0x81000000)),
        (face(-2147483648, 0x7f7fffff, directed_directions[6]), face(2147483647, 0x7f7fffff, 0x7f7fffff)),
        # Подтверждает минимальный ненулевой квант произведения 2^-149 * 2^-149.
        (face(0, 0x00000001, 0x00000001), face(0, 0x00000000, 0x00000001)),
        # Декодер обязан сохранить отрицательные largest-subnormal и min-normal.
        (face(1, 0x807fffff, 0x3f800000), face(1, 0x80800000, 0x3f800000)),
        # Одинаковое время при масштабировании subnormal-направления.
        (face(1, 0, 0x00000001), face(2, 0, 0x00000002)),
        # Направленная пара и её обратный порядок нужны для проверки antisymmetry.
        (face(1, 0, 0x3f800000), face(3, 0, 0x3f800000)),
        (face(3, 0, 0x3f800000), face(1, 0, 0x3f800000)),
        # Совмещает int32-края, max-origin и min-subnormal направление.
        (face(2147483647, 0x7f7fffff, 0x00000001),
         face(-2147483648, 0xff7fffff, 0x80000001)),
    ]
    for i, (a, b) in enumerate(directed_cases):
        out.append(pair(f"directed-float-{i:02d}", a, b, i % 3, (i + 1) % 3, f"directed-{i:02d}"))

    # 83 близких сравнения и сокращения, включая времена с одинаковым binary64.
    for i in range(96):
        if i < 13:
            continue
        if i % 3 == 0:
            a = face(1, 0x00000000, 0x3f800000)
            b = face(1, 0x80000001, 0x3f800000)
        elif i % 3 == 1:
            a = face(1, 0x7f7fffff, 0x7f7fffff)
            b = face(0, 0x7f7fffff, 0x7f7fffff)
        else:
            a = face(-1, 0xff7fffff, 0x7f7fffff)
            b = face(0, 0xff7fffff, 0x7f7fffff)
        out.append(pair(f"close-cancel-{i:03d}", a, b, i % 3, (i + 1) % 3, f"close-{i//3}"))

    # 64 смешанных сравнений: точные равенства и соседние float-параметры.
    for i in range(64):
        k = [-3, -1, 0, 1, 3][i % 5]
        d = [0x3f800000, 0xbf800000, 0x40000000, 0xc0000000][i % 4]
        t = Fraction(k, 1) / f32_fraction(d)
        bits = fraction_to_f32_bits(t)
        if i % 4 == 1: bits = (bits + 1) & MASK32
        if i % 4 == 2: bits = (bits - 1) & MASK32
        out.append(pair(f"face-param-{i:03d}", face(k, 0, d), param(bits), i % 3, None, f"endpoint-{i//4}"))

    # 48 invalid: нулевые/NaN/Inf направления, нечисловые origin/parameter, неизвестный тип.
    invalid = [
        (face(1, 0, 0), param(0x3f800000)), (face(1, 0, 0x80000000), param(0)),
        (face(1, 0x7f800000, 0x3f800000), param(0)), (face(1, 0xff800000, 0x3f800000), param(0)),
        (face(1, 0, 0x7f800000), param(0)), (face(1, 0, 0x7fc00000), param(0)),
        (param(0x7f800000), param(0)), (param(0xffc00000), face(1, 0, 0x3f800000)),
        (descriptor(7, 0, 0, 0), param(0)),
    ]
    for i in range(48):
        a, b = invalid[i % len(invalid)]
        out.append(pair(f"invalid-{i:03d}", a, b))

    # 48 случаев с фиксированным seed: 16 троек для прямой проверки транзитивности.
    rng = random.Random(0x5A5C0DE)
    def finite_bits():
        while True:
            x = rng.getrandbits(32)
            if ((x >> 23) & 255) != 255:
                return x
    for i in range(16):
        events = []
        for j in range(3):
            k = rng.choice([-2147483648, -7, -1, 0, 1, 7, 2147483647])
            origin, direction = finite_bits(), finite_bits()
            if i % 8 == 0 and j == 0: direction = 0x7f800000
            if i % 8 == 1 and j == 1: direction = 0x80000000
            events.append(face(k, origin, direction))
        for suffix, left, right in (("ab", 0, 1), ("bc", 1, 2), ("ac", 0, 2)):
            out.append(pair(f"seeded-{i:02d}-{suffix}", events[left], events[right],
                            left, right, f"seeded-triple-{i:02d}"))

    assert len(out) == 512, len(out)
    return out


def double_to_f32_bits(x):
    try: return struct.unpack("<I", struct.pack("<f", x))[0]
    except OverflowError: return 0x7f800000 if x > 0 else 0xff800000


def fraction_to_f32_bits(x):
    return double_to_f32_bits(float(x))


def cpp_u32(x): return f"0x{x & MASK32:08x}u"
def cpp_i32_bits(x): return f"static_cast<int32_t>({cpp_u32(x)})"


def write_inc(cases):
    lines = ["// Сгенерировано make_camera_event_cases.py; не редактировать вручную.",
             "constexpr CameraEventCase camera_event_cases[] = {"]
    for c in cases:
        bits = ", ".join(x + "ull" for x in c["decoded_bits"])
        lines.append("    {\"%s\", {%s}, {%s}, %du, %d, %du, {%s}}," % (
            c["name"], ", ".join(cpp_u32(x) for x in c["a"]),
            ", ".join(cpp_u32(x) for x in c["b"]), c["expected_valid"],
            c["expected_order"], c["decode_valid_mask"], bits))
    lines.append("};")
    OUT_INC.parent.mkdir(parents=True, exist_ok=True)
    OUT_INC.write_text("\n".join(lines) + "\n", encoding="utf-8")


def write_coverage(cases):
    directions = sorted({f"0x{x[3]:08x}" for c in cases for x in (c["a"], c["b"]) if x[0] == 0})
    pair_keys = [(tuple(c["a"]), tuple(c["b"])) for c in cases]
    unique_pair_count = len(set(pair_keys))
    unordered_keys = [tuple(sorted(p)) for p in pair_keys]
    unique_unordered_count = len(set(unordered_keys))
    repeated_unordered = len(unordered_keys) - unique_unordered_count
    antisymmetry_keys = {(tuple(c["a"]), tuple(c["b"])) for c in cases
                         if c["name"] in ("directed-float-10", "directed-float-11")}
    antisymmetry_duplicate_count = 1 if len(antisymmetry_keys) == 2 else 0
    directed = [0x00000001, 0x80000001, 0x007fffff, 0x807fffff,
                0x00800000, 0x80800000, 0xff7fffff]
    counts = {f"0x{x:08x}": sum(1 for c in cases for d in (c["a"], c["b"]) if d[0] == 0 and d[3] == x)
              for x in directed}
    counts["unique_descriptor_pair_count"] = unique_pair_count
    counts["unique_unordered_descriptor_pair_count"] = unique_unordered_count
    counts["descriptor_pair_occurrences"] = len(pair_keys)
    counts["intentional_antisymmetry_duplicate_occurrences"] = antisymmetry_duplicate_count
    counts["other_duplicate_pair_occurrences"] = repeated_unordered - antisymmetry_duplicate_count
    counts["negative_largest_subnormal_decode_cases"] = sum("0xb80fffffc0000000" in c["decoded_bits"] for c in cases)
    counts["negative_min_normal_decode_cases"] = sum("0xb810000000000000" in c["decoded_bits"] for c in cases)
    counts["unique_direction_bits"] = len(directions)
    OUT_COVERAGE.write_text(json.dumps({"format": "s5-camera-event-coverage-v1", "counts": counts,
                                        "directed_direction_bits": [f"0x{x:08x}" for x in directed],
                                        "intentional_duplicates": ["directed-float-10", "directed-float-11"]}, indent=2) + "\n", encoding="utf-8")


def main():
    cases = generate()
    payload = {"format": "s5-camera-event-cases-v1", "count": len(cases), "seed": "0x05a5c0de",
               "fraction_oracle": "Python fractions.Fraction over exact binary32 decoding",
               "decode_valid_mask_bits": {"0": "a.value", "1": "a.direction", "2": "b.value", "3": "b.direction"},
               "cases": cases}
    OUT_JSON.parent.mkdir(parents=True, exist_ok=True)
    OUT_JSON.write_text(json.dumps(payload, indent=2) + "\n", encoding="utf-8")
    write_inc(cases)
    write_coverage(cases)
    print(f"wrote {len(cases)} cases: {OUT_JSON} and {OUT_INC}")

if __name__ == "__main__": main()


