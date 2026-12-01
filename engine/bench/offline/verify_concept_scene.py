"""Проверить локальность полного BAKE и защиту отчётов от предыдущего запуска."""
import csv
import json
import shutil
import subprocess
import uuid
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[3]
RESULTS = ROOT / "engine/bench/results/concept-scene"


def load(folder):
    meta = json.loads((folder / "scene.json").read_text(encoding="utf-8"))
    status = json.loads((folder / "gpu-status.json").read_text(encoding="utf-8"))
    run = json.loads((folder / "run-status.json").read_text(encoding="utf-8"))
    assert meta["run_id"] == status["run_id"] == run["run_id"]
    assert status["pass"] and status["executed"] and run["phase"] == "gpu_complete"
    return meta, np.fromfile(folder / "atlas.i16", dtype="<i2")


def locality():
    before, a = load(RESULTS / "detailed")
    after, b = load(RESULTS / "detailed-moved")
    assert before["instructions"] == after["instructions"]
    assert before["extent"] == after["extent"] == [128, 96, 64]
    assert before["movable_edit"] == after["movable_edit"]
    changed_edits = [i for i, (x, y) in enumerate(zip(before["edits"], after["edits"])) if x != y]
    assert changed_edits == [before["movable_edit"]]
    old = before["edits"][changed_edits[0]]
    new = after["edits"][changed_edits[0]]
    assert old["name"] == new["name"] == "service_pull_tab"
    assert old["position"] == [47, -29, -7] and new["position"] == [50, -29, -7]
    assert old["params"][:3] == new["params"][:3] == [6, 5, 6]
    assert a.size == b.size == 128 * 96 * 64
    mask = a != b
    assert mask.any()
    unique, jobs = set(), []
    outside_changes = 0
    # Последний hard-union Box может менять clamped field только в этой рамке.
    # Проверка не использует engine primitive_bounds или его BVH.
    lower = np.array([44, -31.5, -10]) - before["band"] - 1e-4
    upper = np.array([53, -26.5, -4]) + before["band"] + 1e-4
    with (RESULTS / "detailed/programs.csv").open(newline="", encoding="utf-8") as f:
        rows = list(csv.DictReader(f))
    for row in rows:
        slot = np.array([int(row[k]) for k in ["sx", "sy", "sz"]])
        brick = np.array([int(row[k]) for k in ["bx", "by", "bz"]])
        changed_here = False
        for z in range(8):
            for y in range(8):
                for x in range(8):
                    p = slot * 8 + [x, y, z]
                    offset = int((p[2] * 96 + p[1]) * 128 + p[0])
                    if not mask[offset]:
                        continue
                    world = brick * 7 + [x, y, z]
                    outside_changes += int(np.any(world < lower) or np.any(world > upper))
                    unique.add(tuple(map(int, world)))
                    changed_here = True
        if changed_here:
            jobs.append(int(row["job"]))
    assert outside_changes == 0
    pts = np.array(sorted(unique))
    result = {
        "pass": True, "source": "two complete GPU bakes; not an incremental-update timing",
        "changed_edit": changed_edits[0], "changed_physical_nodes": int(mask.sum()),
        "changed_unique_world_nodes": len(unique), "changed_jobs": jobs,
        "outside_influence_changes": outside_changes,
        "changed_world_min": pts.min(axis=0).tolist(), "changed_world_max": pts.max(axis=0).tolist(),
        "unchanged_physical_nodes": int((~mask).sum()),
    }
    (RESULTS / "locality.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


def stale_run_regression():
    work = (ROOT / ".work").resolve()
    folder = (work / ("concept-stale-" + uuid.uuid4().hex)).resolve()
    assert folder.is_relative_to(work)
    folder.mkdir()
    source = RESULTS / "detailed"
    for name in ["scene.json", "programs.csv", "atlas.i16", "gpu-status.json", "run-status.json"]:
        shutil.copy2(source / name, folder / name)
    previous = json.loads((folder / "scene.json").read_text())["run_id"]
    command = [str(ROOT / "build/bin/Release/concept_scene_bench.exe"), "--level", "detailed",
               "--moved", "--cpu-only", "--dump", str(folder)]
    proc = subprocess.run(command, capture_output=True, text=True, encoding="utf-8", timeout=30)
    (folder / "run.txt").write_text(proc.stdout + proc.stderr, encoding="utf-8")
    assert proc.returncode == 0, proc.stdout + proc.stderr
    current = json.loads((folder / "scene.json").read_text())
    run = json.loads((folder / "run-status.json").read_text())
    assert current["run_id"] != previous and current["run_id"] == run["run_id"]
    assert current["variant"] == "moved" and run["phase"] == "cpu_complete"
    assert not (folder / "atlas.i16").exists()
    assert not (folder / "gpu-status.json").exists()
    assert not (folder / "cpu-atlas.i16").exists()
    result = {"pass": True, "scenario": "GPU dump copied; same-directory moved CPU-only run",
              "gpu_executed": False, "previous_gpu_artifacts_removed": True,
              "result_directory": str(folder)}
    (RESULTS / "stale-run-regression.json").write_text(json.dumps(result, indent=2), encoding="utf-8")
    return result


if __name__ == "__main__":
    print(json.dumps({"locality": locality(), "stale_run": stale_run_regression()}, indent=2))
