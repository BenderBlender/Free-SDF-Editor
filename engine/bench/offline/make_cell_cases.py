"""Точный независимый эталон первой поверхности трилинейной ячейки."""

from __future__ import annotations

import argparse
from fractions import Fraction as Q
import json
import math
from pathlib import Path
import random
import struct


SEED = 20261124
ISOLATION_WIDTH = Q(1, 1 << 70)
ROOT = Path(__file__).resolve().parents[3]


def trim(p):
    p = list(map(Q, p))
    while p and p[-1] == 0:
        p.pop()
    return tuple(p)


def add(a, b):
    return trim([(a[i] if i < len(a) else 0) + (b[i] if i < len(b) else 0)
                 for i in range(max(len(a), len(b)))])


def multiply(a, b):
    if not a or not b:
        return ()
    out = [Q(0)] * (len(a) + len(b) - 1)
    for i, x in enumerate(a):
        for j, y in enumerate(b):
            out[i + j] += x * y
    return trim(out)


def derivative(p):
    return trim([i * p[i] for i in range(1, len(p))])


def evaluate(p, t):
    value = Q(0)
    for coefficient in reversed(p):
        value = value * t + coefficient
    return value


def divide(a, b):
    if not b:
        raise ZeroDivisionError("Нулевой полином-делитель")
    remainder = list(a)
    quotient = [Q(0)] * max(0, len(a) - len(b) + 1)
    while remainder and len(remainder) >= len(b):
        shift = len(remainder) - len(b)
        factor = remainder[-1] / b[-1]
        quotient[shift] = factor
        for i, value in enumerate(b):
            remainder[i + shift] -= factor * value
        remainder = list(trim(remainder))
    return trim(quotient), trim(remainder)


def monic(p):
    return trim([x / p[-1] for x in p]) if p else ()


def gcd(a, b):
    while b:
        _, remainder = divide(a, b)
        a, b = b, remainder
    return monic(a)


def square_free(p):
    if len(p) < 2:
        return monic(p)
    common = gcd(p, derivative(p))
    quotient, remainder = divide(p, common)
    assert not remainder
    return monic(quotient)


def sturm(p):
    p = square_free(p)
    if len(p) < 2:
        return (p,)
    sequence = [p, derivative(p)]
    while sequence[-1]:
        _, remainder = divide(sequence[-2], sequence[-1])
        if not remainder:
            break
        # Положительное масштабирование не меняет знаки последовательности Штурма.
        factor = abs(remainder[-1])
        sequence.append(trim([-x / factor for x in remainder]))
    return tuple(sequence)


def variations(sequence, t):
    signs = []
    for polynomial in sequence:
        value = evaluate(polynomial, t)
        if value:
            signs.append(1 if value > 0 else -1)
    return sum(a != b for a, b in zip(signs, signs[1:]))


def open_count(sequence, a, b):
    if len(sequence[0]) < 2:
        return 0
    # V(a)-V(b) считает (a,b]; корень правого конца удаляется явно.
    count = variations(sequence, a) - variations(sequence, b)
    count -= evaluate(sequence[0], b) == 0
    assert count >= 0
    return count


def closed_count(sequence, a, b):
    if len(sequence[0]) < 2:
        return 0
    if a == b:
        return int(evaluate(sequence[0], a) == 0)
    return (open_count(sequence, a, b) + int(evaluate(sequence[0], a) == 0)
            + int(evaluate(sequence[0], b) == 0))


def isolate(p):
    if len(p) < 2:
        return []
    sequence = sturm(p)
    simple = sequence[0]
    roots = []
    for endpoint in (Q(0), Q(1)):
        if evaluate(simple, endpoint) == 0:
            roots.append((endpoint, endpoint))
    stack = [(Q(0), Q(1), open_count(sequence, Q(0), Q(1)), 0)]
    while stack:
        lo, hi, count, depth = stack.pop()
        if not count:
            continue
        if depth > 1024:
            raise RuntimeError("Точная изоляция превысила защитный предел глубины")
        if (count == 1 and hi - lo <= ISOLATION_WIDTH
                and evaluate(simple, lo) and evaluate(simple, hi)):
            roots.append((lo, hi))
            continue
        middle = (lo + hi) / 2
        middle_root = evaluate(simple, middle) == 0
        left = open_count(sequence, lo, middle)
        right = open_count(sequence, middle, hi)
        assert left + right + int(middle_root) == count
        if middle_root:
            roots.append((middle, middle))
        stack.append((middle, hi, right, depth + 1))
        stack.append((lo, middle, left, depth + 1))
    roots.sort()
    assert len(roots) == closed_count(sequence, Q(0), Q(1))
    for i, (lo, hi) in enumerate(roots):
        assert 0 <= lo <= hi <= 1 and hi - lo <= ISOLATION_WIDTH
        assert closed_count(sequence, lo, hi) == 1
        if i:
            assert roots[i - 1][1] < lo
    return roots


def multiplicities(p, roots):
    ladder = []
    current = p
    while len(current) > 1:
        current = gcd(current, derivative(current))
        if len(current) > 1:
            ladder.append(sturm(current))
    return [1 + sum(closed_count(sequence, lo, hi) for sequence in ladder)
            for lo, hi in roots]


def f32_bits(value):
    return struct.unpack("<I", struct.pack("<f", value))[0]


def exact_float(bits):
    sign = -1 if bits >> 31 else 1
    exponent = (bits >> 23) & 255
    mantissa = bits & 0x7FFFFF
    if exponent == 255:
        raise ValueError("Неконечная координата")
    power = -149 if exponent == 0 else exponent - 150
    integer = mantissa if exponent == 0 else mantissa | (1 << 23)
    return Q(sign * integer) * (Q(1 << power) if power >= 0 else Q(1, 1 << -power))


def cell_polynomial(nodes, a_bits, b_bits):
    if len(nodes) != 8 or any(not -32767 <= value <= 32767 for value in nodes):
        raise ValueError("Код узла вне контракта R16_SNORM")
    a, b = [list(map(exact_float, bits)) for bits in (a_bits, b_bits)]
    if any(not 0 <= value <= 1 for value in a + b):
        raise ValueError("Конец отрезка вне ячейки")
    if a == b:
        raise ValueError("Нулевой отрезок")
    # Преобразование Мёбиуса даёт точные коэффициенты x^i y^j z^k.
    corner = list(nodes)
    for bit in (1, 2, 4):
        for index in range(8):
            if index & bit:
                corner[index] -= corner[index ^ bit]
    polynomial = ()
    for index, coefficient in enumerate(corner):
        term = (Q(coefficient),)
        for axis in range(3):
            if index & (1 << axis):
                term = multiply(term, (a[axis], b[axis] - a[axis]))
        polynomial = add(polynomial, term)
    return polynomial


def outward(value, lower):
    rounded = float(value)
    represented = Q.from_float(rounded)
    if lower and represented > value:
        rounded = math.nextafter(rounded, -math.inf)
    if not lower and represented < value:
        rounded = math.nextafter(rounded, math.inf)
    assert Q.from_float(rounded) <= value if lower else Q.from_float(rounded) >= value
    return rounded


def rational(value):
    return f"{value.numerator}/{value.denominator}"


def node_values(coefficients):
    coefficients = list(coefficients) + [0] * (4 - len(coefficients))
    return [coefficients[0] + coefficients[1] * (i & 1)
            + coefficients[2] * (i & 1) * ((i >> 1) & 1)
            + coefficients[3] * (i & 1) * ((i >> 1) & 1) * ((i >> 2) & 1)
            for i in range(8)]


def case(name, nodes, a=(0, 0, 0), b=(1, 1, 1), *, a_bits=None, b_bits=None):
    return {"name": name, "nodes": list(nodes),
            "a_bits": list(a_bits) if a_bits is not None else list(map(f32_bits, a)),
            "b_bits": list(b_bits) if b_bits is not None else list(map(f32_bits, b)),
            "tau_power": 20}


def make_cases(random_count):
    cases = []
    analytic = {
        "constant_positive": [1], "constant_negative": [-1], "coincident_zero": [0],
        "linear_one_root": [-1, 2], "quadratic_two_roots": [3, -16, 16],
        "cubic_three_roots": [-3, 22, -48, 32], "tangent_half": [1, -4, 4],
        "tangent_third": [1, -6, 9], "triple_half": [-1, 6, -12, 8],
        "endpoint_zero": [0, 1], "endpoint_one": [-1, 1],
        "both_endpoints": [0, -1, 1], "endpoints_and_half": [0, 1, -3, 2],
        "near_tangent_miss": [1025, -4096, 4096],
        "near_tangent_two": [1023, -4096, 4096],
    }
    for name, coefficients in analytic.items():
        cases.append(case(name, node_values(coefficients)))
    cases.append(case("cubic_reverse", node_values(analytic["cubic_three_roots"]), (1, 1, 1), (0, 0, 0)))
    cases.append(case("axis_plane", node_values([-1, 2]), (0, .25, .75), (1, .25, .75)))
    cases.append(case("axis_plane_reverse", node_values([-1, 2]), (1, .25, .75), (0, .25, .75)))
    cases.append(case("plane_coincident_segment", node_values([-1, 2]), (.5, 0, 0), (.5, 1, 1)))
    cases.append(case("nearparallel_crossing", node_values([-1, 2]),
                      a_bits=[f32_bits(.5) - 1, 0, 0], b_bits=[f32_bits(.5) + 1, f32_bits(1), f32_bits(1)]))
    cases.append(case("nearparallel_miss", node_values([-1, 2]),
                      a_bits=[f32_bits(.5) + 1, 0, 0], b_bits=[f32_bits(.5) + 2, f32_bits(1), f32_bits(1)]))
    y_plane = [2 * ((i >> 1) & 1) - 1 for i in range(8)]
    cases.append(case("subnormal_irrelevant_axis", y_plane,
                      a_bits=[1, f32_bits(.25), f32_bits(.5)],
                      b_bits=[2, f32_bits(.75), f32_bits(.5)]))
    cases.append(case("subnormal_positive", node_values([0, 1]),
                      a_bits=[1, 0, 0], b_bits=[2, f32_bits(1), f32_bits(1)]))
    cases.append(case("subnormal_first_root", [(i & 1) - ((i >> 1) & 1) for i in range(8)],
                      a_bits=[1, 0, 0], b_bits=[0, f32_bits(1), f32_bits(1)]))
    cases.append(case("subnormal_endpoint_zero", node_values([0, 1]),
                      a_bits=[0, 1, 0], b_bits=[1, f32_bits(1), 0]))
    cases.append(case("negative_zero_endpoint", node_values([0, 1]),
                      a_bits=[0x80000000, 0, 0], b_bits=[f32_bits(1), 0, 0]))
    for name, invalid_node in (("invalid_unwritten_node", -32768), ("invalid_large_node", 32768)):
        nodes = node_values([-1, 2]); nodes[3] = invalid_node
        cases.append(case(name, nodes))
    for name, invalid_bits in (("invalid_nan", 0x7FC00001), ("invalid_infinity", 0x7F800000),
                               ("invalid_negative", f32_bits(-.25)), ("invalid_above_one", f32_bits(1) + 1)):
        cases.append(case(name, node_values([-1, 2]), a_bits=[invalid_bits, 0, 0]))
    cases.append(case("invalid_zero_segment", node_values([-1, 2]), (.5, .5, .5), (.5, .5, .5)))
    rng = random.Random(SEED)
    for i in range(random_count):
        nodes = [rng.randint(-2048, 2048) for _ in range(8)]
        a = [rng.random() for _ in range(3)]
        b = [rng.random() for _ in range(3)]
        cases.append(case(f"random_{i:03d}", nodes, a, b))
    for item in cases:
        name = item["name"]
        if name == "tangent_third":
            reason = "Кратный недвоичный корень 1/3 может остаться Unresolved без точного нулевого endpoint."
        elif name.startswith(("near_tangent_", "nearparallel_", "subnormal_", "random_")):
            reason = "Заранее выделенный стресс-корпус: отсутствие ложных ответов обязательно, разрешимость учитывается отдельно."
        else:
            reason = "Простой аналитический или некорректный вход обязан получить определённый исход."
        item["must_resolve"] = not (name == "tangent_third" or name.startswith(
            ("near_tangent_", "nearparallel_", "subnormal_", "random_")))
        item["resolution_policy"] = reason
    assert len({item["name"] for item in cases}) == len(cases)
    return cases


def resolve(item):
    result = dict(item)
    try:
        polynomial = cell_polynomial(item["nodes"], item["a_bits"], item["b_bits"])
    except ValueError as error:
        result.update(expected_kind=2, root_count=0, first=None, roots=[], invalid_reason=str(error))
        return result
    result["coefficients_ascending"] = [rational(value) for value in polynomial]
    result["gcd_derivative_ascending"] = [rational(value) for value in gcd(polynomial, derivative(polynomial))]
    if not polynomial:
        result.update(expected_kind=1, root_count=0, first=None, roots=[])
        return result
    roots = isolate(polynomial)
    orders = multiplicities(polynomial, roots)
    encoded = [{"lo_fraction": rational(lo), "hi_fraction": rational(hi),
                "lo_double": outward(lo, True), "hi_double": outward(hi, False),
                "multiplicity": order}
               for (lo, hi), order in zip(roots, orders)]
    result.update(expected_kind=0, root_count=len(roots), roots=encoded,
                  first=encoded[0] if encoded else None)
    return result


def selfcheck():
    known = [([-1, 2], [(Q(1, 2), 1)]), ([3, -16, 16], [(Q(1, 4), 1), (Q(3, 4), 1)]),
             ([-3, 22, -48, 32], [(Q(1, 4), 1), (Q(1, 2), 1), (Q(3, 4), 1)]),
             ([1, -4, 4], [(Q(1, 2), 2)]), ([1, -6, 9], [(Q(1, 3), 2)]),
             ([-1, 6, -12, 8], [(Q(1, 2), 3)]),
             ([0, 1, -3, 2], [(Q(0), 1), (Q(1, 2), 1), (Q(1), 1)])]
    for coefficients, expected in known:
        polynomial = trim(coefficients)
        roots = isolate(polynomial)
        orders = multiplicities(polynomial, roots)
        assert len(roots) == len(expected)
        for (lo, hi), order, (root, expected_order) in zip(roots, orders, expected):
            assert lo <= root <= hi and order == expected_order
        actual = cell_polynomial(node_values(coefficients), [0, 0, 0], [f32_bits(1)] * 3)
        assert actual == polynomial
    assert exact_float(1) == Q(1, 1 << 149)
    assert exact_float(0x80000000) == 0
    assert not isolate(trim([1])) and not isolate(trim([-1]))
    # Наружное double-округление проверяется на обеих сторонах недвоичных дробей.
    for value in (Q(1, 3), Q(2, 3), Q(1, (1 << 149) + 1)):
        assert Q.from_float(outward(value, True)) <= value <= Q.from_float(outward(value, False))


def cpp_initializer(cases):
    lines = ["// Создан make_cell_cases.py; редактировать исходный генератор.",
             "// Включать после объявления CellCase. root_count считает различные корни на [0,1].",
             "static const CellCase cell_cases[] = {"]
    for item in cases:
        integers = ", ".join(map(str, item["nodes"]))
        a = ", ".join(f"0x{value:08x}u" for value in item["a_bits"])
        b = ", ".join(f"0x{value:08x}u" for value in item["b_bits"])
        first = item["first"]
        lo, hi = (first["lo_double"], first["hi_double"]) if first else (0.0, 0.0)
        lines.append(f'    {{"{item["name"]}", {{{integers}}}, {{{a}}}, {{{b}}}, '
                     f'{item["tau_power"]}u, {item["expected_kind"]}u, {item["root_count"]}u, '
                     f'{lo:.17g}, {hi:.17g}, {str(item["must_resolve"]).lower()}}},')
    lines.append("};")
    return "\n".join(lines) + "\n"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--random-count", type=int, default=128)
    parser.add_argument("--json", type=Path, default=ROOT / "engine/bench/results/s5-cell-intersection/cases.json")
    parser.add_argument("--include", type=Path, default=ROOT / "engine/bench/cell_cases.inc")
    args = parser.parse_args()
    if not 0 <= args.random_count <= 1024:
        parser.error("random-count должен быть от0 до1024")
    selfcheck()
    cases = [resolve(item) for item in make_cases(args.random_count)]
    kinds = {kind: sum(item["expected_kind"] == kind for item in cases) for kind in range(3)}
    result = {"format": "s5_cell_fraction_sturm_v1", "seed": SEED, "random_count": args.random_count,
              "case_count": len(cases), "node_order": "x + 2*y + 4*z", "tau_power": 20,
              "root_count_semantics": "distinct roots on closed [0,1]; kind=1 has infinitely many roots and root_count=0 sentinel",
              "kind_map": {"0": "regular", "1": "coincident", "2": "invalid"},
              "isolation_width": rational(ISOLATION_WIDTH), "cases": cases}
    args.json.parent.mkdir(parents=True, exist_ok=True)
    args.include.parent.mkdir(parents=True, exist_ok=True)
    args.json.write_text(json.dumps(result, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
    args.include.write_text(cpp_initializer(cases), encoding="utf-8")
    print(f"CELL_ORACLE_PASS cases={len(cases)} random={args.random_count} regular={kinds[0]} "
          f"coincident={kinds[1]} invalid={kinds[2]} isolation=2^-70 seed={SEED}")
    print(f"MUST_RESOLVE cases={sum(item['must_resolve'] for item in cases)} policy=fixed_before_gpu")
    print(args.json)
    print(args.include)


if __name__ == "__main__":
    main()
