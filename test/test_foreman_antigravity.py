"""Проверка работы Antigravity с Прорабом и панели моделей в изолированном проекте."""

import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]


class AntigravityForemanTest(unittest.TestCase):
    def setUp(self):
        scratch = ROOT / ".work"
        scratch.mkdir(exist_ok=True)
        temporary = tempfile.TemporaryDirectory(dir=scratch)
        self.addCleanup(temporary.cleanup)
        self.kit = Path(temporary.name) / ".foreman"
        self.kit.mkdir()
        for name in ("antigravity.py", "foreman.py", "act.py", "recall.py", "panel.py", "lexicon.json"):
            shutil.copyfile(ROOT / ".foreman" / name, self.kit / name)
        config = json.loads((ROOT / ".foreman/config.json").read_text(encoding="utf-8"))
        config["lessons"]["memory_dir"] = "memory"
        (self.kit / "config.json").write_text(json.dumps(config, ensure_ascii=False, indent=2), encoding="utf-8")

    def invoke(self, script, *args, stdin=None, expected=0, extra_env=None):
        env = dict(os.environ)
        if extra_env:
            env.update(extra_env)
        run = subprocess.run(
            [sys.executable, "-X", "utf8", str(self.kit / script), *args],
            cwd=self.kit.parent, input=stdin, capture_output=True, encoding="utf-8", timeout=20, env=env,
        )
        self.assertEqual(run.returncode, expected, run.stdout + run.stderr)
        return run.stdout

    def event(self, *args, session="agy-test", **kwargs):
        extra = kwargs.pop("extra_env", None)
        cli = ["antigravity.py"]
        if session is not None:
            cli += ["--session", session]
        cli += list(args)
        return self.invoke(*cli, extra_env=extra, **kwargs)

    def test_handoff_env_session_and_file_utf8(self):
        env = {"ANTIGRAVITY_CONVERSATION_ID": "conv-agy-123", "ANTIGRAVITY_AGENT": "1"}
        self.event("start", session=None, extra_env=env)
        quote = 'Добавь инструмент «перо».\nПуть M:\\Work\\тест и "кавычки".'
        msg_file = self.kit.parent / "prompt.txt"
        msg_file.write_text(quote, encoding="utf-8")
        self.assertIn("I-0001", self.event("prompt", "--file", str(msg_file), session=None, extra_env=env))
        self.assertIn("I-0001", self.event("stop", session=None, expected=2, extra_env=env))

        item = {"title": "Перо", "quote": quote, "status": "doing", "probes": ["file:.foreman/antigravity.py"]}
        draft = self.kit.parent / "item.json"
        draft.write_text(json.dumps(item, ensure_ascii=False), encoding="utf-8")
        self.assertEqual(self.invoke("foreman.py", "add", "@item.json").strip(), "P-001")
        self.invoke("foreman.py", "take", "I-0001", "--as", "P-001")
        self.assertIn("P-001", self.event("compact", session=None, extra_env=env))

        row = json.loads((self.kit / "inbox.jsonl").read_text(encoding="utf-8"))
        self.assertEqual((row["text"], row["promise"], row["state"]), (quote, "P-001", "taken"))
        self.event("stop", session=None, extra_env=env)

        self.event("prompt", "Да", session=None, extra_env=env)
        self.invoke("foreman.py", "set", "P-001", "status=accepted", "--quote", "Да", expected=1)
        self.event("prompt", "Да", "--previous-reply", "Принимаете P-001?", session=None, extra_env=env)
        self.invoke("foreman.py", "set", "P-001", "status=accepted", "--quote", "Да")

    def test_rule_replace_and_panel_detect_pro_and_neon(self):
        env = {"ANTIGRAVITY_CONVERSATION_ID": "conv-agy-rule", "ANTIGRAVITY_AGENT": "1"}
        old_rule = {"when": "Старое", "do": "Звать Астру", "quote": "Звать Астру 6.0", "keys": ["Астра"]}
        old_json = self.kit.parent / "r1.json"
        old_json.write_text(json.dumps(old_rule, ensure_ascii=False), encoding="utf-8")
        self.invoke("foreman.py", "rule", "add", "@r1.json")

        mid_verdict = "Замени правило: звать Неон или Аргон."
        self.event("prompt", mid_verdict, session=None, extra_env=env)
        mid_rule = {
            "when": "Затруднение или разработка плана",
            "do": "Звать Неон или Аргон",
            "quote": mid_verdict,
            "keys": ["Неон", "Аргон"],
        }
        mid_json = self.kit.parent / "r2.json"
        mid_json.write_text(json.dumps(mid_rule, ensure_ascii=False), encoding="utf-8")
        self.invoke("foreman.py", "rule", "add", "@r2.json", "--situation", "Затруднение при разработке или сбой среды")
        self.invoke("foreman.py", "rule", "accept", "R-002", "--quote", mid_verdict)
        self.invoke("foreman.py", "rule", "replace", "R-001", "--by", "R-002")

        final_verdict = 'Меняем Аргон и Карбон на Model: "pro". Вызываем ее в сложных случаях и для консилиумов.'
        self.event("prompt", final_verdict, session=None, extra_env=env)
        final_rule = {
            "when": "Сложный случай, затруднение, сбой среды, разработка плана или анализ среза",
            "do": 'Вызывать субагента invoke_subagent с Model: "pro" для консилиума и анализа',
            "quote": final_verdict,
            "keys": ["pro", "консилиум", "сложный", "план", "срез", "затруднение", "сбой"],
        }
        final_json = self.kit.parent / "r3.json"
        final_json.write_text(json.dumps(final_rule, ensure_ascii=False), encoding="utf-8")
        self.invoke("foreman.py", "rule", "add", "@r3.json", "--situation", "Нужен консилиум для плана или сложный сбой среды")
        self.invoke("foreman.py", "rule", "accept", "R-003", "--quote", final_verdict)
        self.invoke("foreman.py", "rule", "replace", "R-002", "--by", "R-003")

        rules = [json.loads(line) for line in (self.kit / "rules.jsonl").read_text(encoding="utf-8").splitlines() if line.strip()]
        by_id = {r["id"]: r for r in rules}
        self.assertEqual(by_id["R-001"]["status"], "replaced")
        self.assertEqual(by_id["R-002"]["status"], "replaced")
        self.assertEqual(by_id["R-002"]["replaced_by"], "R-003")
        self.assertEqual(by_id["R-003"]["status"], "active")
        self.assertIn("recall@3 1.0", self.invoke("foreman.py", "recall", "--eval"))

        raw = self.invoke("foreman.py", "panel", "detect", "--no-local", "--json", extra_env=env)
        members = {m["name"]: m for m in json.loads(raw)}
        self.assertEqual(members["subagents"]["how"], "Antigravity")
        self.assertIn('Model="pro"', members["subagents"]["label"])
        self.assertTrue(members["neon"]["enabled"])
        self.assertNotIn("argon", members)
        self.assertTrue(members["codex"]["enabled"])
        self.assertIn("gpt-6.2-astra", members["codex"].get("args") or [])

        panel_dir = Path(self.invoke("foreman.py", "panel", "new", "test-slice", extra_env=env).strip().splitlines()[-1])
        (panel_dir / "BRIEF.md").write_text("# Test\nContext.\n", encoding="utf-8")
        out_run = self.invoke("foreman.py", "panel", "run", str(panel_dir), "--members", "neon", expected=1, extra_env=env)
        self.assertIn("neon (manual)", out_run)
        self.assertNotIn("нет такого участника", out_run)

    def test_panel_sandbox_stays_outside_project(self):
        sandbox_root = Path(self.kit.parent.parent) / ("agy_sb_" + self.kit.parent.name)
        self.addCleanup(lambda: shutil.rmtree(sandbox_root, ignore_errors=True))
        cfg = json.loads((self.kit / "config.json").read_text(encoding="utf-8"))
        cfg["panel"]["sandbox_dir"] = str(sandbox_root)
        (self.kit / "config.json").write_text(json.dumps(cfg, ensure_ascii=False, indent=2), encoding="utf-8")
        probe_script = self.kit.parent / "check_sb.py"
        probe_script.write_text(
            "import sys; sys.path.insert(0, '.foreman'); import foreman, panel; "
            "panel.FM = foreman; p = panel._make_sandbox(); print(p)",
            encoding="utf-8",
        )
        sb = Path(
            subprocess.check_output(
                [sys.executable, "-X", "utf8", str(probe_script)],
                cwd=self.kit.parent, encoding="utf-8", timeout=20,
            ).strip()
        )
        self.addCleanup(lambda: shutil.rmtree(sb, ignore_errors=True))
        self.assertEqual(sb.parent.resolve(), sandbox_root.resolve())


if __name__ == "__main__":
    unittest.main()
