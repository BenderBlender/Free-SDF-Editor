"""Сравнение сохранённых результатов до/после отсечения по знаку узлов."""
import argparse
import hashlib
import json
from pathlib import Path
import statistics
import struct


def read(path):
    # C++ печатает double(-0) как -0: обычный parse_int потерял бы знак.
    return json.loads(path.read_text(encoding="utf-8"), parse_int=float)


def packet(row, mode):
    if mode == "cell":
        return struct.pack("<IIddII", int(row["status"]), int(row["reason"]),
                           row["lo"], row["hi"], int(row["visited"]), int(row["depth"]))
    if mode == "traversal":
        return struct.pack("<IIIIdd", *(int(row[k]) for k in
                           ("status", "reason", "cells", "visited")), row["lo"], row["hi"])
    # Visual JSON не сохранял visited: не выдаём эту запись за полный GPU packet.
    return struct.pack("<IIIdd", *(int(row[k]) for k in
                       ("status", "reason", "cells")), row["lo"], row["hi"])


def compare_rows(a, b, mode):
    assert len(a) == len(b)
    before, after = bytearray(), bytearray()
    for index, (x, y) in enumerate(zip(a, b)):
        for key in ("name", "origin"):
            assert x.get(key) == y.get(key), (mode, index, key)
        left, right = packet(x, mode), packet(y, mode)
        assert left == right, (mode, index, x, y)
        before.extend(left)
        after.extend(right)
    return {"rows": len(a), "mismatches": 0,
            "baseline_sha256": hashlib.sha256(before).hexdigest(),
            "candidate_sha256": hashlib.sha256(after).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parents[1] /
                        "results/s5-nodal-rejection")
    args = parser.parse_args()
    root = args.root
    output = {"pass": True, "zero_sign_preserved": True, "repeats": [], "medians": {}}
    timings = {mode: {phase: [] for phase in ("baseline", "candidate")}
               for mode in ("traversal", "visual")}
    for repeat in range(1, 4):
        a, b = root / f"baseline-{repeat}", root / f"candidate-{repeat}"
        result = {"repeat": repeat}
        for mode in ("traversal", "visual"):
            x, y = read(a / f"{mode}.json"), read(b / f"{mode}.json")
            for data, phase in ((x, "baseline"), (y, "candidate")):
                assert data["parity_failed"] == 0
                timings[mode][phase].append(data["gpu_ms"])
            if mode == "traversal":
                assert x["failed"] == y["failed"] == 0
                result[mode] = compare_rows(x["cases"], y["cases"], mode)
                assert result[mode]["rows"] == 1178
            else:
                assert x["width"] == y["width"] == x["height"] == y["height"] == 64
                assert len(x["views"]) == len(y["views"]) == 4
                assert x["unresolved"] == y["unresolved"] == x["invalid"] == y["invalid"] == 0
                left, right = [], []
                for v, w in zip(x["views"], y["views"]):
                    for key in ("name", "field", "direction"):
                        assert v[key] == w[key], key
                    left.extend(v["rays"])
                    right.extend(w["rays"])
                result[mode] = compare_rows(left, right, mode)
                assert result[mode]["rows"] == 16384
                result[mode]["scope"] = "stored status/reason/cells/lo/hi; visited unavailable"
        result["raw_files"] = {}
        for name in ("atlas.i16", "trace.u32", "layout.json"):
            left, right = (a / name).read_bytes(), (b / name).read_bytes()
            assert left == right, (repeat, name)
            result["raw_files"][name] = {"bytes": len(left), "sha256": hashlib.sha256(left).hexdigest()}
        output["repeats"].append(result)
    for mode, values in timings.items():
        a, b = (statistics.median(values[phase]) for phase in ("baseline", "candidate"))
        output["medians"][mode] = {"baseline_ms": a, "candidate_ms": b,
                                    "time_reduction_percent": 100 * (1 - b / a), "speedup": a / b}
    output["cell"] = compare_rows(read(root.parent / "s5-cell-intersection/gpu-Release.json")["cases"],
                                  read(root / "cell-Release.json")["cases"], "cell")
    (root / "comparison.json").write_text(json.dumps(output, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"pass": output["pass"], "cell_cases": output["cell"]["rows"],
                      "medians": output["medians"]}))


if __name__ == "__main__":
    main()
