"""Проверка передачи задачи между Codex и Прорабом в изолированном проекте."""

import json
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class CodexForemanTest(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / ".work"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(temporary.cleanup)
        self.kit = Path(temporary.name) / ".foreman"
        self.kit.mkdir()
        # Копируем код и словарь, чтобы пробные реплики не попали в журнал владельца.
        for name in ("codex.py", "foreman.py", "act.py", "recall.py", "lexicon.json"):
            shutil.copyfile(ROOT / ".foreman" / name, self.kit / name)
        config = json.loads((ROOT / ".foreman/config.json").read_text(encoding="utf-8"))
        config["lessons"]["memory_dir"] = "memory"
        (self.kit / "config.json").write_text(json.dumps(config), encoding="utf-8")

    def invoke(self, script, *args, stdin=None, expected=0):
        run = subprocess.run(
            [sys.executable, "-X", "utf8", str(self.kit / script), *args],
            cwd=self.kit.parent, input=stdin, capture_output=True, encoding="utf-8", timeout=20,
        )
        self.assertEqual(run.returncode, expected, run.stdout + run.stderr)
        return run.stdout

    def event(self, *args, **kwargs):
        return self.invoke("codex.py", "--session", "test", *args, **kwargs)

    def test_handoff_and_resume(self):
        self.event("start")
        quote = 'Подхвати задачу «перо».\nПуть с пробелом и "кавычками".'
        self.assertIn("I-0001", self.event("prompt", stdin=quote))
        self.assertIn("I-0001", self.event("stop", expected=2))
        item = {"title": "Перо", "quote": quote, "status": "doing", "probes": ["file:.foreman/codex.py"]}
        draft = self.kit.parent / "item.json"
        draft.write_text(json.dumps(item, ensure_ascii=False), encoding="utf-8")
        self.assertEqual(self.invoke("foreman.py", "add", "@item.json").strip(), "P-001")
        self.invoke("foreman.py", "take", "I-0001", "--as", "P-001")
        self.assertIn("P-001", self.event("compact"))
        row = json.loads((self.kit / "inbox.jsonl").read_text(encoding="utf-8"))
        self.assertEqual((row["text"], row["promise"], row["state"]), (quote, "P-001", "taken"))
        self.event("stop")

        self.event("prompt", "Да")
        self.invoke("foreman.py", "set", "P-001", "status=accepted", "--quote", "Да", expected=1)
        self.event("prompt", "Да", "--previous-reply", "Принимаете P-001?")
        self.invoke("foreman.py", "set", "P-001", "status=accepted", "--quote", "Да")


if __name__ == "__main__":
    unittest.main()
