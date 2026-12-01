"""Точный offline gate S5: binary64/Fraction brackets, raw atlas и полный trace."""

from __future__ import annotations

import argparse
from collections import Counter
import copy
from fractions import Fraction as Q
from hashlib import sha256
import json
import math
from pathlib import Path
import struct
import sys

sys.dont_write_bytecode = True
import make_cell_cases as cell

ROOT = Path(__file__).resolve().parents[3]
DEFAULT_ORACLE = ROOT / "engine/bench/results/s5-atlas-traversal/cases.json"


def require(condition, message):
    if not condition:
        raise ValueError(message)


def exact_double(value):
    require(isinstance(value, (int, float)) and not isinstance(value, bool), "Не число binary64")
    value = float(value)
    require(math.isfinite(value), "Неконечная граница")
    # JSON с 17 значащими цифрами возвращается к исходному binary64; далее
    # разность и ширина считаются рационально, без повторного округления double.
    return Q(value)


def encloses_first(oracle, expected, lo, hi):
    first_lo, first_hi = Q(expected["first_lo"]), Q(expected["first_hi"])
    if lo <= first_lo and hi >= first_hi:
        return True
    # Узкая верная GPU-скобка может рассечь заранее сохранённый интервал
    # изоляции. В этом случае решает точный Sturm, а не overlap двух скобок.
    reference = oracle["cell_oracles"][expected["prefix"][-1]["cell_oracle_id"]]
    if reference["kind"] != "hit":
        return False
    geometry = oracle["geometry"][expected["geometry_id"]]
    segment = geometry["segments"][expected["expected_cells"]-1]
    start, delta = Q(segment["t0"]), Q(segment["t1"])-Q(segment["t0"])
    a, b = max(Q(0), (lo-start)/delta), min(Q(1), (hi-start)/delta)
    if a > b:
        return False
    polynomial = tuple(Q(x) for x in reference["coefficients_ascending"])
    sequence = cell.sturm(polynomial)
    earlier = cell.closed_count(sequence, Q(0), a) - int(cell.evaluate(polynomial, a) == 0)
    return earlier == 0 and cell.closed_count(sequence, a, b) >= 1


def verify_cases(oracle, results):
    expected = {item["name"]: item for item in oracle["cases"]}
    actual = results["cases"]
    require(len(actual) == len(expected), "Число лучей отличается от фиксированного корпуса")
    require(len({item["name"] for item in actual}) == len(actual), "Повтор имени луча")
    require({item["name"] for item in actual} == set(expected), "Имена лучей отличаются от oracle")
    maximum_width = Q(0)
    for item in actual:
        name = item["name"]
        test = expected[name]
        status, reason = item["status"], item["reason"] & 65535
        lo, hi = exact_double(item["lo"]), exact_double(item["hi"])
        require(lo <= hi, f"{name}: обратная скобка")
        require(status == test["expected_status"], f"{name}: неверный status")
        require(item["cells"] == test["expected_cells"], f"{name}: неверный ранний префикс")
        require(0 <= item["visited"] <= 1024*item["cells"], f"{name}: неверный visited")
        require(not test["must_resolve"] or status != 3, f"{name}: запрещённый Unresolved")
        if test["expected_reason"]:
            require(reason == test["expected_reason"], f"{name}: неверная причина")
        if status == 1:
            require(reason in (1, 2), f"{name}: неизвестный subtype Hit")
            require(0 <= lo <= hi <= 8192, f"{name}: скобка вне domain")
            require(encloses_first(oracle, test, lo, hi), f"{name}: первый корень не заключён в скобку")
            width = Q(test["width_delta"])/2**test["tau_power"] + Q(1, 2**38)
            require(hi-lo <= width, f"{name}: превышена точная ширина")
            maximum_width = max(maximum_width, hi-lo)
        elif status == 3 and reason == 23:
            # Unresolved не доказывает root и не обязан иметь точность Hit.
            # Этот фиксированный fixture заранее требует отказ на ячейке
            # истинного nondyadic касания и сохранение её корня в области.
            require(0 <= lo <= hi <= 8192, f"{name}: неизвестная область вне domain")
            require(encloses_first(oracle, test, lo, hi), f"{name}: пропущено ожидаемое касание")
        else:
            require(lo == Q(test["first_lo"]) and hi == Q(test["first_hi"]),
                    f"{name}: неверные определённые границы")
    return {"cases": len(actual), "statuses": dict(Counter(item["status"] for item in actual)),
            "max_hit_width_ticks": str(maximum_width), "exact_brackets_pass": True}


def verify_raw(oracle, folder):
    raw = (folder / "atlas.i16").read_bytes()
    layout = json.loads((folder / "layout.json").read_text(encoding="utf-8"))
    extent = layout["extent"]
    require(len(extent) == 3 and all(v >= 8 for v in extent), "Неверный extent")
    require(len(raw) == 2*math.prod(extent), "Размер raw atlas не соответствует layout")
    values = list(struct.unpack(f"<{math.prod(extent)}h", raw))
    expected = [-32768]*len(values)
    fields = oracle["fields"]
    require(len(layout["jobs"]) == 8*len(fields), "Неверное число jobs")
    logical, slots = set(), set()
    for job in layout["jobs"]:
        field, lattice, atlas = job["field"], job["lattice"], job["atlas"]
        require(0 <= field < len(fields) and all(v in (0, 7) for v in lattice), "Неверный logical job")
        require(all(v >= 0 and v % 8 == 0 and v+8 <= n for v, n in zip(atlas, extent)), "Неверный physical job")
        logical_key, slot = (field, *lattice), tuple(atlas)
        require(logical_key not in logical and slot not in slots, "Повтор логического кирпича/слота")
        logical.add(logical_key)
        slots.add(slot)
        for z in range(8):
            for y in range(8):
                for x in range(8):
                    source = lattice[0]+x + 15*(lattice[1]+y + 15*(lattice[2]+z))
                    target = atlas[0]+x + extent[0]*(atlas[1]+y + extent[1]*(atlas[2]+z))
                    expected[target] = fields[field]["nodes"][source]
    require(values == expected, "Raw certificate: узел или unused sentinel отличается")
    return {"raw_certificate_pass": True, "occupied_nodes": 4096*len(fields),
            "atlas_sha256": sha256(raw).hexdigest(),
            "layout_sha256": sha256((folder / "layout.json").read_bytes()).hexdigest()}


def verify_trace(oracle, folder):
    raw = (folder / "trace.u32").read_bytes()
    require(len(raw) == len(oracle["cases"])*64*8*4, "Неверная длина geometry trace")
    words = struct.unpack(f"<{len(raw)//4}I", raw)
    for i, test in enumerate(oracle["cases"]):
        geometry = oracle["geometry"][test["geometry_id"]]
        for ordinal in range(64):
            expected = [0]*8
            if ordinal < len(geometry["segments"]):
                segment = geometry["segments"][ordinal]
                expected[:5] = [1, ordinal, segment["cell_id"], int(Q(segment["t0"])), int(Q(segment["t1"]))]
            elif ordinal == 0:
                expected[0] = {"grazing": 2, "invalid": 3}.get(geometry["kind"], 0)
            base = (64*i+ordinal)*8
            require(tuple(expected) == words[base:base+8], f'{test["name"]}: geometry lane {ordinal}')
    return {"geometry_trace_pass": True, "trace_sha256": sha256(raw).hexdigest()}


def self_test(oracle):
    # Это искусственные результаты oracle, не аппаратное доказательство.
    results = {"cases": [{"name": t["name"], "status": t["expected_status"],
                           "reason": t["expected_reason"] or 1, "cells": t["expected_cells"],
                           "visited": t["expected_cells"], "lo": t["first_lo_double"],
                           "hi": t["first_hi_double"]} for t in oracle["cases"]]}
    verify_cases(oracle, results)
    index = next(i for i, t in enumerate(oracle["cases"]) if t["expected_status"] == 1 and Q(t["first_lo"]) > 0)
    rejected = []
    for mutation in ("wrong_root", "wrong_prefix", "wrong_reason", "too_wide", "duplicate_name"):
        bad = copy.deepcopy(results)
        item = bad["cases"][index]
        if mutation == "wrong_root":
            item["lo"] = item["hi"] = 0.0
        elif mutation == "wrong_prefix":
            item["cells"] += 1
        elif mutation == "wrong_reason":
            item["reason"] = 31
        elif mutation == "too_wide":
            item["lo"], item["hi"] = 0.0, 8192.0
        else:
            bad["cases"][1]["name"] = bad["cases"][0]["name"]
        try:
            verify_cases(oracle, bad)
        except ValueError:
            rejected.append(mutation)
    require(len(rejected) == 5, "Самопроверка не отвергла испорченный результат")
    return {"self_test": "PASS", "synthetic_cases": len(results["cases"]), "mutations_rejected": rejected,
            "hardware_evidence": False}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--oracle", type=Path, default=DEFAULT_ORACLE)
    parser.add_argument("--results", type=Path)
    parser.add_argument("--out", type=Path)
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args()
    oracle = json.loads(args.oracle.read_text(encoding="utf-8"))
    if args.self_test:
        summary = self_test(oracle)
    else:
        require(args.results is not None, "Нужен --results traversal.json")
        results = json.loads(args.results.read_text(encoding="utf-8"))
        summary = verify_cases(oracle, results)
        summary.update(verify_raw(oracle, args.results.parent))
        summary.update(verify_trace(oracle, args.results.parent))
        summary.update(result="ATLAS_OFFLINE_VERIFICATION_PASS",
                       results_sha256=sha256(args.results.read_bytes()).hexdigest(),
                       oracle_sha256=sha256(args.oracle.read_bytes()).hexdigest())
    text = json.dumps(summary, ensure_ascii=False, indent=2)
    if args.out:
        args.out.parent.mkdir(parents=True, exist_ok=True)
        args.out.write_text(text+"\n", encoding="utf-8")
    print(text)


if __name__ == "__main__":
    main()
