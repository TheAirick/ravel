"""Offline variant checks. Only the harness shims may handle Nix, builds or tracker writes."""

import importlib.util
from pathlib import Path
import subprocess
import sys
import unittest

VARIANT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(VARIANT.parents[2] / "harness"))
from overlay import REPO_ROOT


def _load_base_guardrails():
    base_path = REPO_ROOT / "scripts" / "tests" / "test_agent_guardrails.py"
    spec = importlib.util.spec_from_file_location("_ravel_agent_guardrails_base", base_path)
    assert spec is not None and spec.loader is not None
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod.Guardrails


class Guardrails(_load_base_guardrails()):
    VARIANT_NAME = VARIANT.name

    def test_overlay_and_machine_readers(self):
        self.assertLessEqual(len(self.overlay.system_prompt.splitlines()), 45)
        self.assertEqual(set(self.overlay.skills), {
            f"{name}/SKILL.md" for name in (
                "cua-driver", "orca-cli", "orchestration", "ravel-verify", "ravel-workflow",
            )
        })
        for entry in self.overlay.skills.values():
            self.assertEqual(entry.source, f"variant:{VARIANT.name}")
        for name in ("system_prompt.md", "CLAUDE.md", "AGENTS.md"):
            self.assertEqual(self.overlay.provenance[name], f"variant:{VARIANT.name}")
        for name in ("safe-build", "ravel-doctor", "run-offscreen", "nullbee-safe"):
            script = VARIANT / "scripts" / f"{name}.sh"
            entry = self.overlay.scripts[script.name]
            self.assertEqual(entry.source, f"variant:{VARIANT.name}")
            self.assertTrue(entry.mode & 0o111)
            subprocess.run(["bash", "-n", script], check=True)

        def section(path):
            return subprocess.check_output(["sed", "-n", "/^## 4\\./,/^## 5\\./p", path])

        def gates(path):
            return subprocess.check_output(
                ["bash", "-c", '. scripts/lib/test-steps.sh && shell_gates "$1"', "_", path],
                cwd=REPO_ROOT,
            )

        live = REPO_ROOT / "AGENTS.md"
        candidate = self.box.workspace / "AGENTS.md"
        self.assertTrue(gates(live))
        self.assertEqual(section(live), section(candidate))
        self.assertEqual(gates(live), gates(candidate))
        baseline = subprocess.check_output([REPO_ROOT / "scripts/python-checks.sh", "--list"], text=True)
        self.assertEqual(self.run_script("python-checks", "--list"), baseline)

    def test_section_four_bytes_and_counts(self):
        def section(data):
            return data[data.index(b"## 4. "):data.index(b"## 5. ")]

        baseline = section((REPO_ROOT / "AGENTS.md").read_bytes())
        self.assertEqual(section((VARIANT / "AGENTS.md").read_bytes()), baseline)
        self.assertEqual(section(self.overlay.agents_md.encode()), baseline)
        self.assertIn(b"ravel-shell --verify-resume\n", baseline)
        self.assertEqual(len(self.run_script("python-checks", "--list").splitlines()), 9)
        gates = subprocess.check_output(
            ["bash", "-c", '. scripts/lib/test-steps.sh && shell_gates AGENTS.md'],
            cwd=self.box.workspace,
        ).splitlines()
        self.assertEqual(len(gates), 42)
        self.assertNotIn(b"resume", gates)


if __name__ == "__main__":
    unittest.main()
