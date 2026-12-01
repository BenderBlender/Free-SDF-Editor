"""CPU smoke-проверки диагностического стенда кадрового продолжения."""

import json
import importlib.util
import os
from pathlib import Path
import struct
import subprocess
import sys
from tempfile import TemporaryDirectory
import unittest
from unittest.mock import patch


PROJECT = Path(__file__).resolve().parents[1]
STAGE = PROJECT / "engine/bench/results/s5-camera-frame/fallback-profile/resume-frame"
WORK = PROJECT / ".work"


def invoke(*args):
    return subprocess.run([sys.executable, "-B", "-X", "utf8", STAGE / "check.py", *args],
                          cwd=PROJECT, capture_output=True, text=True, encoding="utf-8")


def write_viewport(folder, trace):
    folder.mkdir()
    for name in ("scene.json", "render-input.bin", "atlas.i16", "certified-atlas.i16",
                 "uploaded-atlas.i16", "matcap.rgba"):
        (folder / name).write_bytes(b"fixture")
    (folder / "camera.json").write_text('{"width":1,"height":1}', encoding="utf-8")
    (folder / "rays.u32").write_bytes(b"\0" * 32)
    (folder / "viewport.u32").write_bytes(struct.pack("<4I", 0xFF211D18, 0, 1, 1))
    (folder / "run-status.json").write_text(json.dumps({
        "complete": True, "mode": "viewport", "output_schema": "viewport-v1", "trace_path": trace,
        "raw_upload_equal": True, "sourcechecks_failed": 0, "ray_count": 1,
    }), encoding="utf-8")
    (folder / "timing.json").write_text('{"frame_prefix_batches":1,"frame_resume_batches":1}', encoding="utf-8")


class ResumeFrameSmokeTest(unittest.TestCase):
    def test_fraction_fixtures(self):
        run = invoke("--selftest")
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertIn("RESUME_FRACTION_PASS cases=9", run.stdout)

    def test_viewport_checks_output_bytes(self):
        WORK.mkdir(exist_ok=True)
        with TemporaryDirectory(prefix="resume-frame-smoke-", dir=WORK) as directory:
            baseline, candidate = (Path(directory) / mode for mode in ("standard", "continuation"))
            write_viewport(baseline, "standard")
            write_viewport(candidate, "continuation")
            run = invoke("--viewport", baseline, candidate)
            self.assertEqual(run.returncode, 0, run.stderr)
            self.assertIn("RESUME_VIEWPORT_PASS pixels=1 words=4", run.stdout)

            (candidate / "viewport.u32").write_bytes(struct.pack("<4I", 0xFF211D19, 0, 1, 1))
            run = invoke("--viewport", baseline, candidate)
            self.assertNotEqual(run.returncode, 0)
            self.assertIn("viewport GPU packets differ", run.stderr)

    def test_independent_stages_distinct_inputs_and_records_guard_exit(self):
        spec = importlib.util.spec_from_file_location("resume_frame_smoke", STAGE / "check.py")
        checker = importlib.util.module_from_spec(spec)
        with patch.dict(sys.modules, {spec.name: checker}):
            spec.loader.exec_module(checker)
        scene, raw, rays = checker.fixture()
        atlas, _ = checker.certified_atlas(scene, raw)

        WORK.mkdir(exist_ok=True)
        with TemporaryDirectory(prefix="resume-frame-independent-", dir=WORK) as directory:
            root = Path(directory)
            exe, baseline, prefix, resume = (root / name for name in ("diagnostic.exe", "a.dxil", "b.dxil", "c.dxil"))
            for path in (exe, baseline, prefix, resume):
                path.write_bytes(path.name.encode("ascii"))
            published = root / "summary.json"
            calls = []

            def simulate_native(command, *, capture_output):
                self.assertTrue(capture_output)
                calls.append(command)
                return subprocess.CompletedProcess(command, 0 if command[-1] == "standard" else 3, b"", b"")

            with patch.object(checker.subprocess, "run", side_effect=simulate_native):
                code = checker.run_independent(exe, baseline, prefix, resume, published, scene, raw, rays, atlas)

            self.assertEqual(code, 3)
            report = json.loads(published.read_bytes())
            self.assertFalse(report["verified"])
            self.assertEqual([command[-1] for command in calls], ["standard", "continuation"])
            self.assertNotEqual(calls[0][1], calls[1][1])
            self.assertEqual(report["runs"]["standard"]["native_exit"], 0)
            self.assertEqual(report["runs"]["continuation"]["native_exit"], 3)
            self.assertEqual(set(report["runs"]["standard"]["shaders_sha256"]), {baseline.name})
            self.assertEqual(set(report["runs"]["continuation"]["shaders_sha256"]), {prefix.name, resume.name})

    @unittest.skipUnless(os.name == "nt", "Требуется CMD")
    def test_native_exit_and_markers(self):
        source = (STAGE / "run-diagnostic.cmd").read_text(encoding="utf-8")
        start = source.index("echo RESUME_DIAGNOSTIC_GPU_BEGIN")
        end = source.index("python -B -X utf8", start)
        lines = source[start:end].strip().splitlines()
        WORK.mkdir(exist_ok=True)
        with TemporaryDirectory(prefix="resume-frame-exit-", dir=WORK) as directory:
            command = Path(directory) / "probe.cmd"
            for expected in (0, 2, 3, 17):
                with self.subTest(native_exit=expected):
                    mock = [f'cmd /d /c exit /b {expected}' if line.startswith('"%WORK%\\diagnostic.exe"') else line
                            for line in lines]
                    command.write_text("\n".join(["@echo off", *mock, "echo POSTPROCESS_REACHED"]), encoding="ascii")
                    run = subprocess.run(["cmd", "/d", "/c", command], capture_output=True, text=True)
                    self.assertEqual(run.returncode, expected, run.stderr)
                    self.assertIn("RESUME_DIAGNOSTIC_GPU_BEGIN", run.stdout)
                    self.assertIn(f"RESUME_DIAGNOSTIC_GPU_END native_exit={expected}", run.stdout)
                    self.assertEqual("POSTPROCESS_REACHED" in run.stdout, expected == 0)


if __name__ == "__main__":
    unittest.main()
