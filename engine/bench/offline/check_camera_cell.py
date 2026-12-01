"""Независимая рациональная проверка пакетов camera cell CPU/HLSL."""

import argparse
import copy
import hashlib
import json
import math
import struct
import sys
from collections import Counter
from fractions import Fraction as Q
from pathlib import Path

from check_camera_dda import VerificationError, expect, fraction64, parse_json, require, words
from make_camera_cell_cases import KINDS, OUT as CASES, PROVENANCE, decode
from make_cell_cases import closed_count, evaluate, open_count, sturm


MISS, HIT, COINCIDENT, UNRESOLVED = range(4)
ENTRY, EXIT, DYADIC = 1, 2, 3
UINT_MASK = (1 << 32) - 1
INPUT_WORDS, PACKET_WORDS = 32, 138
SCHEMA, MAGIC = 1, 0x43434C31
MUL_PAYLOAD_END = 14


def u32(value):
    return value & UINT_MASK


def u64_words(value):
    return [u32(value), value >> 32]


def bit(value, location):
    require(value in (0, 1), location, "ожидается однобитный флаг")
    return bool(value)


def exact_input(case):
    ray, grid = case["ray"], case["grid"]
    return [0, *ray["origin"], *ray["direction"], ray["near_bits"], ray["far_bits"],
            *map(u32, grid["lower"] + grid["upper"]), grid["pitch"], case["segment_index"],
            *map(u32, case["nodes"]), case["tau_power"], *([0] * 6)]


def result_metadata(case):
    expected = case["expected"]
    first = expected["first_root"]
    return {"kind": KINDS[expected["kind"]], "must_resolve": case["must_resolve"],
            "must_report_provenance": case["must_report_provenance"], "zero_faces": expected["zero_faces"],
            "certified_zero_controls": expected["certified_zero_controls"],
            "provenance": PROVENANCE[first["provenance"]] if first is not None else 0}


def mul_operands(case):
    return u64_words(int(case["a_bits"], 16)) + u64_words(int(case["b_bits"], 16))


def mul_input(case):
    return [1, *mul_operands(case), *([0] * (INPUT_WORDS - 5))]


def interval(packet, offset, location):
    lo = fraction64(*packet[offset:offset + 2], location)
    hi = fraction64(*packet[offset + 2:offset + 4], location)
    require(lo <= hi, location, "перевёрнутая огибающая")
    return lo, hi


def enclose(bounds, first, last, location):
    require(bounds[0] <= min(first, last) <= max(first, last) <= bounds[1], location,
            f"огибающая {bounds} не содержит точный диапазон {first}…{last}")


def affine_bounds(first, last, local):
    return tuple(first + (last - first) * u for u in local)


def event_value(packet, offset, location):
    expect(packet[offset], 1, location + ".valid")
    hi, lo, denominator = [fraction64(*packet[i:i + 2], location) for i in range(offset + 1, offset + 7, 2)]
    require(denominator > 0, location, "знаменатель события должен быть положительным")
    return (hi + lo) / denominator


def coordinate_intervals(packet, offset, location):
    return [interval(packet, offset + 4 * axis, f"{location}[{axis}]") for axis in range(3)]


def verify_prepared(prepared, case, start, end, location):
    exact, geometry = case["expected"], case["segment"]
    expect(prepared["entry_event"], start, f"{location}.entry_event")
    expect(prepared["exit_event"], end, f"{location}.exit_event")
    enclose(prepared["entry_time"], start, start, f"{location}.entry_time")
    enclose(prepared["exit_time"], end, end, f"{location}.exit_time")
    for key, mask in (("a", geometry["entry_faces"]), ("b", geometry["exit_faces"])):
        for axis, bounds in enumerate(prepared[key]):
            path = f"{location}.{key}[{axis}]"
            value = decode(exact[key][axis])
            require(0 <= bounds[0] <= bounds[1] <= 1, path, "координата вне единичной ячейки")
            enclose(bounds, value, value, path)
            if mask & (3 << (2 * axis)):
                expect(bounds, (value, value), path + ".certified_face")
    expect(prepared["zero_faces"], exact["zero_faces"], f"{location}.zero_faces")
    for i, bounds in enumerate(prepared["controls"]):
        path = f"{location}.controls3[{i}]"
        value = decode(exact["controls3"][i])
        enclose(bounds, value, value, path)
        if exact["certified_zero_controls"] & (1 << i):
            expect(bounds, (Q(0), Q(0)), path + ".certified_zero")


def root_before(sequence, start):
    return start > 0 and (evaluate(sequence[0], Q(0)) == 0 or open_count(sequence, Q(0), start) > 0)


def verify_provenance(hit, case, start, end, location):
    status, reason = hit["status"], hit["reason"]
    provenance = hit["provenance"]
    if case["must_report_provenance"]:
        kind = {"Entry": ENTRY, "Exit": EXIT, "InteriorDyadic": DYADIC}[case["expected"]["first_root"]["provenance"]]
        expect(provenance["kind"], kind, f"{location}.provenance.kind")
    if status != COINCIDENT and (status != HIT or reason != 2):
        expect(provenance["kind"], 0, f"{location}.provenance.kind")
        return

    u = Q(0) if status == COINCIDENT else hit["u"][0]
    if status == HIT:
        expect(hit["u"], (u, u), f"{location}.provenance.local_point")
    kind = ENTRY if u == 0 else EXIT if u == 1 else DYADIC
    expect(provenance["kind"], kind, f"{location}.provenance.kind")
    expect(provenance["u"], u, f"{location}.provenance.u")
    expect(provenance["entry_event"], start, f"{location}.provenance.entry_event")
    expect(provenance["exit_event"], end, f"{location}.provenance.exit_event")
    symbolic_time = provenance["entry_event"] + (provenance["exit_event"] - provenance["entry_event"]) * u
    enclose(hit["time"], symbolic_time, symbolic_time, f"{location}.provenance.time")


def verify_hit(hit, case, start, end, prepared_valid, location):
    expected, segment = case["expected"], case["segment"]
    status, reason = hit["status"], hit["reason"]
    require(status in (MISS, HIT, COINCIDENT, UNRESOLVED), f"{location}.status", "отказ на валидном входе")
    if status == UNRESOLVED:
        require(not case["must_resolve"], f"{location}.status", "обязательный случай остался неопределённым")
        require(reason in (20, 21, 22, 23, 120, 121, 122, 123), f"{location}.reason",
                "неизвестная причина неопределённости")
    else:
        kind = {MISS: "Miss", HIT: "Hit", COINCIDENT: "Coincident"}[status]
        expect(kind, expected["kind"], f"{location}.status")
        require(prepared_valid and hit["enclosure_valid"], f"{location}.enclosure_valid", "нет огибающей разрешённого ответа")

    lo, hi = hit["u"]
    require(0 <= lo <= hi <= 1, f"{location}.u", "локальный интервал вне [0,1]")
    require(0 <= hit["visited"] <= 1024 and 0 <= hit["depth"] <= 48, f"{location}.search", "выход за лимиты поиска")
    polynomial = list(map(decode, expected["power_coefficients"]))
    if status == HIT:
        sequence = sturm(polynomial)
        require(not root_before(sequence, lo) and closed_count(sequence, lo, hi) > 0,
                f"{location}.first_root", "интервал не содержит первый корень")
        require(hi - lo <= Q(1, 1 << case["tau_power"]), f"{location}.u", "интервал шире допуска")
        require(reason in (1, 2), f"{location}.reason", "неизвестная причина попадания")
        if reason == 1:
            require(evaluate(polynomial, lo) * evaluate(polynomial, hi) < 0,
                    f"{location}.crossing", "на концах интервала нет строгой смены знака")
    elif status == UNRESOLVED:
        if polynomial:
            require(not root_before(sturm(polynomial), lo), f"{location}.first_root", "пропущен корень перед областью отказа")
        else:
            expect(lo, Q(0), f"{location}.first_root")
    else:
        expect(reason, 0, f"{location}.reason")

    if hit["enclosure_valid"]:
        local = (Q(0), Q(0)) if status == COINCIDENT else hit["u"]
        enclose(hit["time"], *affine_bounds(start, end, local), f"{location}.time")
        for axis, base in enumerate(segment["cell_lower"]):
            first, last = (decode(expected[key][axis]) for key in ("a", "b"))
            low, high = affine_bounds(first, last, local)
            bounds = hit["local_position"][axis]
            require(0 <= bounds[0] <= bounds[1] <= 1, f"{location}.local_position[{axis}]", "огибающая вне ячейки")
            enclose(bounds, low, high, f"{location}.local_position[{axis}]")
            enclose(hit["position"][axis], base + low, base + high, f"{location}.position[{axis}]")
    verify_provenance(hit, case, start, end, location)
    return status


def verify_product(bounds, case, location):
    exact = decode(case["product"])
    enclose(bounds, exact, exact, location)
    if case["identity_exact"]:
        expect(bounds, (exact, exact), location + ".identity_exact")
    require(exact == 0 or bounds != (0, 0), location, "ненулевое произведение сведено к точному нулю")


def verify_cell_packet(packet, case, location):
    expect(packet[23:24] + packet[28:32], [0] * 5, f"{location}.reserved")
    expect(packet[21], case["tau_power"], f"{location}.tau_power")
    expect(packet[22], case["segment_index"], f"{location}.segment_index")
    start, end = (decode(case["segment"][field]) for field in ("t0", "t1"))
    prepared_valid = bit(packet[4], f"{location}.prepared.valid")
    enclosure_valid = bit(packet[19], f"{location}.hit.enclosure_valid")
    if prepared_valid:
        expect(packet[5:8], [0, 0, 0], f"{location}.prepared.status_reason_detail")
        expect(packet[15], 1, f"{location}.hit.cells")
        expect(packet[16:19], list(map(u32, case["segment"]["cell_lower"])), f"{location}.hit.cell_lower")
        prepared = {"zero_faces": packet[8],
                    "entry_event": event_value(packet, 32, f"{location}.prepared.entry_event"),
                    "exit_event": event_value(packet, 39, f"{location}.prepared.exit_event"),
                    "entry_time": interval(packet, 46, f"{location}.prepared.entry_time"),
                    "exit_time": interval(packet, 50, f"{location}.prepared.exit_time"),
                    "a": coordinate_intervals(packet, 54, f"{location}.prepared.a"),
                    "b": coordinate_intervals(packet, 66, f"{location}.prepared.b"),
                    "controls": [interval(packet, 78 + 4 * i, f"{location}.prepared.controls3[{i}]") for i in range(4)]}
        verify_prepared(prepared, case, start, end, f"{location}.prepared")
        zero_controls = sum(1 << i for i, bounds in enumerate(prepared["controls"]) if bounds == (0, 0))
        expect(packet[9], zero_controls, f"{location}.prepared.zero_control_cert_bits")
    else:
        expect(packet[5], UNRESOLVED, f"{location}.prepared.status")
        expect(packet[10:12], packet[5:7], f"{location}.hit.prepare_refusal")
        expect(packet[15], 0, f"{location}.hit.cells")
        expect(enclosure_valid, False, f"{location}.hit.enclosure_valid")

    provenance = {"kind": packet[20]}
    if provenance["kind"]:
        provenance.update(entry_event=event_value(packet, 122, f"{location}.hit.provenance.entry_event"),
                          exit_event=event_value(packet, 129, f"{location}.hit.provenance.exit_event"),
                          u=fraction64(*packet[136:138], f"{location}.hit.provenance.u"))
    else:
        expect(packet[122:138], [0] * 16, f"{location}.hit.provenance.empty")
    hit = {"status": packet[10], "reason": packet[11], "visited": packet[12], "depth": packet[13],
           "enclosure_valid": enclosure_valid, "u": interval(packet, 24, f"{location}.hit.u"), "provenance": provenance}
    if enclosure_valid:
        hit.update(time=interval(packet, 94, f"{location}.hit.time"),
                   local_position=coordinate_intervals(packet, 98, f"{location}.hit.local_position"),
                   position=coordinate_intervals(packet, 110, f"{location}.hit.position"))
    return verify_hit(hit, case, start, end, prepared_valid, f"{location}.hit")


def verify_mul_packet(packet, case, location):
    expect(packet[4], 1, f"{location}.valid")
    expect(packet[6:10], mul_operands(case), f"{location}.input")
    expect(packet[MUL_PAYLOAD_END:], [0] * (PACKET_WORDS - MUL_PAYLOAD_END), f"{location}.tail")
    bounds = interval(packet, 10, f"{location}.product")
    verify_product(bounds, case, f"{location}.product")
    expect(packet[5], int(bounds[0] == bounds[1]), f"{location}.singleton")


def verify_records(records, cases, kind):
    label = "multiplication_cases" if kind else "cases"
    require(isinstance(records, list), label, "ожидается массив")
    expect(len(records), len(cases), f"{label}.count")
    statuses = Counter()
    for i, (actual, expected) in enumerate(zip(records, cases)):
        name = expected["id"]
        expect(actual["name"], name, f"{label}[{i}].name")
        expected_input = mul_input(expected) if kind else exact_input(expected)
        expect(words(actual["input"], INPUT_WORDS, f"{name}.input"), expected_input, f"{name}.input")
        metadata = {"identity_exact": expected["identity_exact"]} if kind else result_metadata(expected)
        for key, value in metadata.items():
            expect(actual["expected"][key], value, f"{name}.expected.{key}")
        for device in ("cpu", "gpu"):
            location = f"{name}.{device}"
            packet = words(actual[device], PACKET_WORDS, location)
            used_words = MUL_PAYLOAD_END if kind else PACKET_WORDS
            expect(packet[:4], [MAGIC, SCHEMA, kind, used_words], f"{location}.header")
            if kind:
                verify_mul_packet(packet, expected, location)
            else:
                status = verify_cell_packet(packet, expected, location)
                if device == "cpu":
                    statuses[status] += 1
        require(actual["cpu"] == actual["gpu"], f"{name}.parity", "разные raw пакеты CPU и GPU")
        expect(actual["parity"], True, f"{name}.parity_marker")
    return statuses


def verify(result, corpus):
    expect(corpus["schema"], SCHEMA, "cases.json.schema")
    expect(result["schema"], SCHEMA, "schema")
    expect(result["gpu_executed"], True, "gpu_executed")
    gpu_ms = result["gpu_ms"]
    require(type(gpu_ms) in (int, float) and math.isfinite(gpu_ms) and gpu_ms >= 0,
            "gpu_ms", "ожидается конечная неотрицательная длительность")
    expect(result["input_words"], INPUT_WORDS, "input_words")
    expect(result["packet_words"], PACKET_WORDS, "packet_words")
    source_cases, source_mul = corpus["cases"], corpus["multiplication_cases"]
    statuses = verify_records(result["cases"], source_cases, 0)
    verify_records(result["multiplication_cases"], source_mul, 1)
    summary = {"rays": len(source_cases), "multiplication_cases": len(source_mul),
               "total_records": len(source_cases) + len(source_mul), "cpu_failed": 0,
               "gpu_executed": True, "gpu_failed": 0, "parity_failed": 0}
    for key, value in summary.items():
        expect(result["summary"][key], value, f"summary.{key}")
    names = {MISS: "Miss", HIT: "Hit", COINCIDENT: "Coincident", UNRESOLVED: "Unresolved"}
    return {"cases": len(source_cases), "multiplication_cases": len(source_mul), "bitwise_parity": True,
            "statuses_per_device": {name: statuses[status] for status, name in names.items()}}


def double_words(value):
    return list(struct.unpack("<II", struct.pack("<d", value)))


def selftest(result, corpus, result_bytes):
    def on_packet(record_name, case_name, change, devices=("cpu", "gpu")):
        def mutate(record):
            case = next(case for case in record[record_name] if case["name"] == case_name)
            for device in devices:
                change(case[device])

        return mutate

    def replace(offset, *bits):
        def mutate(packet):
            packet[offset:offset + len(bits)] = bits

        return mutate

    def flip(offset, bits=1):
        def mutate(packet):
            packet[offset] ^= bits

        return mutate

    def drop_case(record):
        record["cases"].pop()

    def input_bit(record):
        record["cases"][0]["input"][0] ^= 1

    def missing_gpu(record):
        record["gpu_executed"] = False

    default = "provenance_one_sixth"
    zero = (0, 0, 0, 0)
    late = double_words(0.75) * 2
    mutations = [
        ("input_raw_bit", ".input", input_bit),
        ("missing_packet_word", "слов uint32", on_packet("cases", default, lambda p: p.pop(), ("gpu",))),
        ("prepared_entry_event", ".prepared.entry_event", on_packet("cases", default, flip(33))),
        ("prepared_exit_time", ".prepared.exit_time", on_packet("cases", default, replace(50, *zero))),
        ("endpoint_coordinate", ".prepared.a[1]", on_packet("cases", default, replace(58, *zero))),
        ("bernstein_control", ".controls3[0]", on_packet("cases", default, replace(78, *zero))),
        ("zero_face_mask", ".zero_faces", on_packet("cases", default, flip(8))),
        ("zero_control_cert_bits", ".zero_control_cert_bits", on_packet("cases", default, flip(9))),
        ("mixed_zero_certificate_widened", ".certified_zero",
         on_packet("cases", "edge_tie_with_two_zero_faces", replace(84, 1, 0))),
        ("false_miss", ".hit.status", on_packet("cases", default, replace(10, MISS))),
        ("false_hit", ".hit.status", on_packet("cases", "all_positive", replace(10, HIT))),
        ("wrong_crossing_reason", ".hit.crossing", on_packet("cases", default, replace(11, 1))),
        ("late_root", ".first_root", on_packet("cases", "three_roots", replace(24, *late))),
        ("mapped_time", ".hit.time", on_packet("cases", default, replace(94, *zero))),
        ("local_position", ".hit.local_position", on_packet("cases", default, replace(98, *zero))),
        ("lattice_position", ".hit.position", on_packet("cases", default, replace(110, *zero))),
        ("symbolic_kind", ".provenance.kind", on_packet("cases", default, replace(20, ENTRY))),
        ("symbolic_exit_event", ".provenance.exit_event", on_packet("cases", default, flip(130))),
        ("symbolic_dyadic_u", ".provenance.u", on_packet("cases", default, flip(136))),
        ("nonzero_empty_provenance", ".provenance.empty", on_packet("cases", "all_positive", flip(136))),
        ("signed_zero_parity", ".parity", on_packet("cases", default, flip(126, 0x80000000), ("gpu",))),
        ("mul_underflow_to_false_zero", ".product", on_packet("multiplication_cases", "half_min_subnormal", replace(10, *zero))),
        ("mul_identity_widened", ".identity_exact", on_packet("multiplication_cases", "plus_one_subnormal", replace(10, 0, 0))),
        ("mul_nonzero_reserved_word", ".tail", on_packet("multiplication_cases", "normal_exact", flip(MUL_PAYLOAD_END))),
        ("missing_case", "cases.count", drop_case),
        ("gpu_not_executed", "gpu_executed", missing_gpu),
    ]
    rejected = []
    for label, diagnostic, mutation in mutations:
        modified = copy.deepcopy(result)
        mutation(modified)
        try:
            verify(modified, corpus)
        except VerificationError as error:
            require(diagnostic in str(error), f"selftest.{label}", f"иной отказ: {error}")
            rejected.append(label)
        else:
            raise VerificationError(f"selftest.{label}: испорченные данные приняты")

    try:
        parse_json(result_bytes[:len(result_bytes) // 2])
    except json.JSONDecodeError:
        rejected.append("truncated_json")
    else:
        raise VerificationError("selftest.truncated_json: оборванный JSON принят")
    return rejected


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--result", required=True, type=Path, help="JSON с пакетами стенда")
    parser.add_argument("--out", type=Path, help="JSON со сводкой проверки")
    parser.add_argument("--selftest", action="store_true", help="проверить отказ на мутациях пакетов")
    args = parser.parse_args()
    if args.out and args.out.resolve() in {args.result.resolve(), CASES.resolve()}:
        parser.error("--out должен отличаться от выгрузки и корпуса")

    report = {"schema": SCHEMA, "pass": False}
    try:
        corpus_bytes, result_bytes = CASES.read_bytes(), args.result.read_bytes()
        corpus, result = parse_json(corpus_bytes), parse_json(result_bytes)
        report["cases_sha256"] = hashlib.sha256(corpus_bytes).hexdigest()
        report["result_sha256"] = hashlib.sha256(result_bytes).hexdigest()
        report.update(verify(result, corpus))
        if args.selftest:
            report["selftest_rejected"] = selftest(result, corpus, result_bytes)
        report["pass"] = True
    except (OSError, ValueError, ArithmeticError, LookupError, TypeError, StopIteration) as error:
        report["error"] = str(error) or type(error).__name__

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if report["pass"]:
        print(f"CAMERA_CELL_OFFLINE_PASS cases={report['cases']} mul_cases={report['multiplication_cases']} "
              f"unresolved_per_device={report['statuses_per_device']['Unresolved']} "
              f"selftest_rejected={len(report.get('selftest_rejected', []))}")
        return 0
    print(f"CAMERA_CELL_OFFLINE_FAIL {report['error']}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
