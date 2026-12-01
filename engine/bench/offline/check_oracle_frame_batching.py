#!/usr/bin/env python3
"""Сравнить кадровый dump oracle при разных размерах пакетного Dispatch."""

from __future__ import annotations

import argparse
import json
from pathlib import Path
import subprocess
import sys


GROUP_COUNTS = (128, 1)
MODES = ("cache", "hybrid", "exact")
FRAME_WIDTH = 64
FRAME_HEIGHT = 36
SCENE = "oracle_s2_1000"
PASS_MARKERS = {"P011_FRAME_DATA_PASS", "P011_FRAME_PASS", "DATA_PASS", "PASS"}


def run_frame(bench: Path, output: Path, groups: int) -> tuple[Path, int, bool]:
    run_dir = output / f"batch-groups-{groups}"
    dump_dir = run_dir / "dump"
    run_dir.mkdir()
    command = [
        str(bench),
        "--width", str(FRAME_WIDTH),
        "--mode", "all",
        "--batch-groups", str(groups),
        "--dump", str(dump_dir),
    ]
    try:
        completed = subprocess.run(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE, check=False)
        stdout, stderr, exit_code = completed.stdout, completed.stderr, completed.returncode
    except OSError as error:
        stdout, stderr, exit_code = b"", str(error).encode("utf-8", errors="replace"), 127

    (run_dir / "stdout.log").write_bytes(stdout)
    (run_dir / "stderr.log").write_bytes(stderr)
    (run_dir / "exit-code.txt").write_text(f"{exit_code}\n", encoding="ascii")
    has_pass = any(line.strip() in PASS_MARKERS for line in stdout.decode("utf-8", errors="replace").splitlines())
    return run_dir, exit_code, has_pass


def read_dump(run_dir: Path, groups: int) -> tuple[dict, dict[str, bytes]]:
    dump = run_dir / "dump"
    metadata_path = dump / "frame.json"
    if not metadata_path.is_file():
        raise RuntimeError(f"groups={groups}: отсутствует {metadata_path}")
    try:
        metadata = json.loads(metadata_path.read_text(encoding="utf-8"))
    except (OSError, UnicodeError, json.JSONDecodeError) as error:
        raise RuntimeError(f"groups={groups}: некорректный frame.json: {error}") from error

    expected_header = {
        "width": FRAME_WIDTH,
        "height": FRAME_HEIGHT,
        "batch_groups": groups,
        "scene": SCENE,
    }
    for key, expected in expected_header.items():
        if metadata.get(key) != expected:
            raise RuntimeError(
                f"groups={groups}: frame.json {key}={metadata.get(key)!r}, ожидается {expected!r}"
            )

    records = metadata.get("modes")
    if (not isinstance(records, list) or len(records) != len(MODES)
            or not all(isinstance(item, dict) for item in records)
            or {item.get("mode") for item in records} != set(MODES)):
        raise RuntimeError(f"groups={groups}: frame.json должен содержать режимы {MODES}")

    frames: dict[str, bytes] = {}
    expected_size = FRAME_WIDTH * FRAME_HEIGHT * 4 * 4  # 4 planes, float32 little-endian
    for record in records:
        name = record["mode"]
        if record.get("file") != f"{name}.f32":
            raise RuntimeError(f"groups={groups}: неожиданный файл для режима {name}")
        path = dump / record["file"]
        try:
            data = path.read_bytes()
        except OSError as error:
            raise RuntimeError(f"groups={groups}: не читается {path}: {error}") from error
        if len(data) != expected_size:
            raise RuntimeError(
                f"groups={groups}: {path.name} имеет {len(data)} байт, ожидается {expected_size}"
            )
        frames[name] = data

    if not isinstance(metadata.get("certification"), dict):
        raise RuntimeError(f"groups={groups}: отсутствует объект certification")
    return metadata, frames


def check_batch_invariance(first: dict, first_frames: dict[str, bytes],
                           second: dict, second_frames: dict[str, bytes]) -> None:
    for key in ("width", "height", "scene"):
        if first.get(key) != second.get(key):
            raise RuntimeError(f"frame.json отличается по {key}: {first.get(key)!r} / {second.get(key)!r}")
    if first["certification"] != second["certification"]:
        raise RuntimeError("certification различается между размерами batch")
    for mode in MODES:
        if len(first_frames[mode]) != len(second_frames[mode]):
            raise RuntimeError(f"{mode}.f32 имеет разный размер при разных batch")
        if first_frames[mode] != second_frames[mode]:
            raise RuntimeError(f"{mode}.f32 различается побитно при разных batch")


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bench", required=True, type=Path, help="путь к oracle_frame_bench.exe")
    parser.add_argument("--output", required=True, type=Path, help="новая папка результатов")
    args = parser.parse_args()

    try:
        bench = args.bench.resolve(strict=True)
        if not bench.is_file():
            raise RuntimeError(f"не файл benchmark: {bench}")
        output = args.output.resolve()
        output.mkdir(parents=True, exist_ok=True)
        for groups in GROUP_COUNTS:
            run_dir = output / f"batch-groups-{groups}"
            if run_dir.exists():
                raise RuntimeError(f"папка уже существует: {run_dir}; передайте новую --output")

        runs = [run_frame(bench, output, groups) for groups in GROUP_COUNTS]
        for groups, (run_dir, exit_code, has_pass) in zip(GROUP_COUNTS, runs):
            if exit_code != 0:
                raise RuntimeError(f"groups={groups}: exit={exit_code}; логи в {run_dir}")
            if not has_pass:
                raise RuntimeError(f"groups={groups}: нет маркера DATA_PASS/PASS; логи в {run_dir}")

        loaded = [read_dump(run_dir, groups) for groups, (run_dir, _, _) in zip(GROUP_COUNTS, runs)]
        check_batch_invariance(loaded[0][0], loaded[0][1], loaded[1][0], loaded[1][1])
    except (OSError, RuntimeError) as error:
        print(f"ORACLE_FRAME_BATCH_FAIL: {error}", file=sys.stderr)
        return 1

    print(
        "ORACLE_FRAME_BATCH_PASS "
        f"runs={len(runs)} frame={FRAME_WIDTH}x{FRAME_HEIGHT} "
        f"groups={','.join(map(str, GROUP_COUNTS))} bit_identical={len(MODES)}/{len(MODES)} "
        f"output={output}"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
