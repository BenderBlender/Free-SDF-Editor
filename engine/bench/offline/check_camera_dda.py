"""Сверка выгрузки CPU/HLSL camera DDA с независимым корпусом Fraction."""

import argparse
import copy
import hashlib
import json
import math
import struct
import sys
from fractions import Fraction
from pathlib import Path


CASES = Path(__file__).resolve().parents[1] / "results/s5-camera-dda/cases.json"
UINT_MAX = (1 << 32) - 1
INPUT_WORDS = 16
HEADER_WORDS = 16
SEGMENT_WORDS = 24
TRACE_MAGIC = 0xCADDAF01


class VerificationError(ValueError):
    pass


def require(condition, location, message):
    if not condition:
        raise VerificationError(f"{location}: {message}")


def expect(actual, expected, location):
    require(type(actual) is type(expected) and actual == expected, location,
            f"получено {actual!r}, ожидалось {expected!r}")


def parse_json(data):
    def unique_object(items):
        result = dict(items)
        require(len(result) == len(items), "JSON", "повторяющийся ключ")
        return result

    def bad_constant(value):
        raise VerificationError(f"JSON: недопустимая константа {value}")

    return json.loads(data, object_pairs_hook=unique_object, parse_constant=bad_constant)


def words(value, count, location):
    require(isinstance(value, list) and len(value) == count, location, f"ожидается {count} слов uint32")
    require(all(type(word) is int and 0 <= word <= UINT_MAX for word in value), location,
            "все слова должны быть целыми uint32")
    return value


def input_words(case):
    ray, grid = case["ray"], case["grid"]
    return [*ray["origin"], *ray["direction"], ray["near_bits"], ray["far_bits"],
            *(coordinate & UINT_MAX for coordinate in grid["lower"] + grid["upper"]), grid["pitch"], 0]


def fraction64(low, high, location):
    value = struct.unpack("<d", struct.pack("<II", low, high))[0]
    require(math.isfinite(value), location, "нечисловая или бесконечная компонента binary64")
    return Fraction.from_float(value)


def verify_time(packet, offset, rational, location):
    # Каждая компонента преобразуется отдельно, чтобы сохранить residual при
    # сложении числителя и не сливать соседние точные события в один double.
    hi, lo, denominator = (fraction64(packet[offset + i], packet[offset + i + 1], location)
                           for i in (0, 2, 4))
    require(denominator > 0, location, "знаменатель расширения должен быть положительным")
    expected = Fraction(int(rational["numerator"]), int(rational["denominator"]))
    expect((hi + lo) / denominator, expected, location)


def verify_packet(value, case, index, packet_size, location):
    packet = words(value, packet_size, location)
    count = len(case["segments"])
    begin, terminal = case["begin"], case["terminal"]
    header = {
        0: ("begin_status", begin["status"]), 1: ("begin_reason", begin["reason"]),
        2: ("terminal_status", terminal["status"]), 3: ("terminal_reason", terminal["reason"]),
        4: ("segment_count", count), 6: ("overflow", 0), 7: ("terminal_identity", int(terminal["identity"])),
        8: ("terminal_segment_count", count), 9: ("terminal_entry_faces", 0), 10: ("terminal_exit_faces", 0),
        11: ("case_index", index), 12: ("trace_magic", TRACE_MAGIC),
    }
    if case["segment_bound"] is not None:
        header[5] = ("segment_bound", case["segment_bound"])
    for offset, (field, expected) in header.items():
        expect(packet[offset], expected, f"{location}.{field}")
    expect(packet[13:HEADER_WORDS], [0, 0, 0], f"{location}.reserved")

    for sequence, segment in enumerate(case["segments"]):
        offset = HEADER_WORDS + sequence * SEGMENT_WORDS
        path = f"{location}.segments[{sequence}]"
        expect(packet[offset:offset + 3], segment["index"], f"{path}.index")
        lower = [coordinate & UINT_MAX for coordinate in segment["cell_lower"]]
        expect(packet[offset + 3:offset + 6], lower, f"{path}.cell_lower")
        expect(packet[offset + 6], segment["entry_faces"], f"{path}.entry_faces")
        expect(packet[offset + 7], segment["exit_faces"], f"{path}.exit_faces")
        verify_time(packet, offset + 8, segment["t0"], f"{path}.t0")
        verify_time(packet, offset + 14, segment["t1"], f"{path}.t1")
        footer = [sequence + 1, begin["status"], begin["reason"], TRACE_MAGIC]
        expect(packet[offset + 20:offset + SEGMENT_WORDS], footer, f"{path}.sequence_status_reason_magic")

    tail = packet[HEADER_WORDS + count * SEGMENT_WORDS:]
    require(not any(tail), f"{location}.tail", "неиспользованные слова должны быть нулевыми")
    return packet


def verify(result, corpus):
    expected_cases = corpus["cases"]
    expect(corpus["schema"], 1, "cases.json.schema")
    require(bool(expected_cases), "cases.json.cases", "пустой эталон")
    capacity = max(len(case["segments"]) for case in expected_cases)
    packet_size = HEADER_WORDS + capacity * SEGMENT_WORDS
    expect(result["schema"], 1, "schema")
    expect(result["gpu_executed"], True, "gpu_executed")
    gpu_ms = result["gpu_ms"]
    require(type(gpu_ms) in (int, float) and math.isfinite(gpu_ms) and gpu_ms >= 0,
            "gpu_ms", "ожидается конечное неотрицательное время")
    expect(result["trace_capacity"], capacity, "trace_capacity")
    expect(result["packet_words"], packet_size, "packet_words")
    actual_cases = result["cases"]
    require(isinstance(actual_cases, list), "cases", "ожидается массив")
    expect(len(actual_cases), len(expected_cases), "cases.count")

    for index, (actual, expected) in enumerate(zip(actual_cases, expected_cases)):
        expect(actual["name"], expected["id"], f"cases[{index}].name")
        name = expected["id"]
        expect(words(actual["input"], INPUT_WORDS, f"{name}.input"), input_words(expected), f"{name}.input")
        cpu = verify_packet(actual["cpu"], expected, index, packet_size, f"{name}.cpu")
        gpu = verify_packet(actual["gpu"], expected, index, packet_size, f"{name}.gpu")
        require(cpu == gpu, f"{name}.parity", "пакеты CPU и GPU различаются побитово")

    summary = result["summary"]
    expect(summary["cases"], len(expected_cases), "summary.cases")
    for field in ("cpu_failed", "gpu_failed", "parity_failed"):
        expect(summary[field], 0, f"summary.{field}")
    segments = sum(len(case["segments"]) for case in expected_cases)
    return {"cases": len(expected_cases), "segments_per_device": segments,
            "rational_endpoints_per_device": 2 * segments, "trace_capacity": capacity,
            "packet_words": packet_size, "gpu_ms": gpu_ms, "bitwise_parity": True}


def selftest(result, corpus, result_bytes):
    cases = corpus["cases"]
    active = next(i for i, case in enumerate(cases) if len(case["segments"]) >= 2)
    has_tail = next(i for i, case in enumerate(cases) if not case["segments"])
    nonzero_residual = next(
        (i, HEADER_WORDS + s * SEGMENT_WORDS + event + 2)
        for i, case in enumerate(result["cases"])
        for s in range(len(cases[i]["segments"])) for event in (8, 14)
        if case["cpu"][HEADER_WORDS + s * SEGMENT_WORDS + event + 2] or
        case["cpu"][HEADER_WORDS + s * SEGMENT_WORDS + event + 3] & 0x7FFFFFFF)

    def flip(index, offset, devices=("cpu", "gpu")):
        def mutate(record):
            for device in devices:
                record["cases"][index][device][offset] ^= 1

        return mutate

    def drop_case(record):
        record["cases"].pop()
        record["summary"]["cases"] -= 1

    def flip_input(record):
        record["cases"][active]["input"][0] ^= 1

    def reorder_segments(record):
        a, b, c = (HEADER_WORDS + i * SEGMENT_WORDS for i in range(3))
        for device in ("cpu", "gpu"):
            packet = record["cases"][active][device]
            packet[a:c] = packet[b:c] + packet[a:b]

    def signed_zero_gpu(record):
        # Изменяем только знак точно нулевой компоненты: Fraction прежний,
        # поэтому тест изолирует побитовое сравнение CPU/GPU.
        packet = record["cases"][active]["gpu"]
        offset = HEADER_WORDS + 10
        expect(packet[offset] | (packet[offset + 1] & 0x7FFFFFFF), 0, "selftest.signed_zero")
        packet[offset + 1] ^= 0x80000000

    mutations = [
        ("input_raw_bit", "input", flip_input),
        ("packet_missing_word", "слов uint32", lambda r: r["cases"][active]["gpu"].pop()),
        ("begin_status", "begin_status", flip(active, 0)),
        ("terminal_reason", "terminal_reason", flip(active, 3)),
        ("segment_count", "segment_count", flip(active, 4)),
        ("segment_bound", "segment_bound", flip(active, 5)),
        ("terminal_identity", "terminal_identity", flip(active, 7)),
        ("packet_magic", "trace_magic", flip(active, 12)),
        ("cell_index", ".index", flip(active, HEADER_WORDS)),
        ("cell_lower", "cell_lower", flip(active, HEADER_WORDS + 3)),
        ("entry_mask", "entry_faces", flip(active, HEADER_WORDS + 6)),
        ("exit_mask", "exit_faces", flip(active, HEADER_WORDS + 7)),
        ("entry_time", ".t0", flip(active, HEADER_WORDS + 8)),
        ("exit_time", ".t1", flip(active, HEADER_WORDS + 14)),
        ("nonzero_residual_low_word", "получено Fraction", flip(*nonzero_residual)),
        ("nonzero_tail", ".tail", flip(has_tail, HEADER_WORDS)),
        ("segment_order", ".index", reorder_segments),
        ("raw_cpu_gpu_parity", ".parity", signed_zero_gpu),
        ("missing_case", "cases.count", drop_case),
        ("gpu_not_executed", "gpu_executed", lambda r: r.update(gpu_executed=False)),
    ]
    rejected = []
    for label, diagnostic, mutate in mutations:
        modified = copy.deepcopy(result)
        mutate(modified)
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
    parser.add_argument("--result", type=Path, required=True, help="выгрузка camera_dda_bench --json")
    parser.add_argument("--out", type=Path, help="записать сводку проверки в JSON")
    parser.add_argument("--selftest", action="store_true", help="проверить отклонение мутаций выгрузки")
    args = parser.parse_args()
    if args.out and args.out.resolve() in {args.result.resolve(), CASES.resolve()}:
        parser.error("--out должен отличаться от выгрузки и корпуса")

    report = {"schema": 1, "pass": False}
    try:
        corpus_bytes, result_bytes = CASES.read_bytes(), args.result.read_bytes()
        corpus, result = parse_json(corpus_bytes), parse_json(result_bytes)
        report["cases_sha256"] = hashlib.sha256(corpus_bytes).hexdigest()
        report["result_sha256"] = hashlib.sha256(result_bytes).hexdigest()
        report.update(verify(result, corpus))
        if args.selftest:
            report["selftest_rejected"] = selftest(result, corpus, result_bytes)
        report["pass"] = True
    except (OSError, ValueError, OverflowError, KeyError, TypeError, StopIteration) as error:
        report["error"] = str(error) or type(error).__name__

    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    if report["pass"]:
        print(f"CAMERA_DDA_OFFLINE_PASS cases={report['cases']} segments_per_device={report['segments_per_device']} "
              f"rational_endpoints_per_device={report['rational_endpoints_per_device']} "
              f"selftest_rejected={len(report.get('selftest_rejected', []))}")
        return 0
    print(f"CAMERA_DDA_OFFLINE_FAIL {report['error']}", file=sys.stderr)
    return 1


if __name__ == "__main__":
    raise SystemExit(main())
