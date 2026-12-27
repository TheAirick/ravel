"""Unit tests for AgentGuardController."""

from __future__ import annotations

import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from src.agent_guard import AgentGuardController


class AgentGuardTests(unittest.TestCase):
    def test_primary_window_toggle(self) -> None:
        guard = AgentGuardController(ai_enabled=True)
        guard.register_window("win-1", primary=True)
        self.assertTrue(guard.can_read("win-1"))

        handle = guard.begin_read("win-1", "tab-1", "hello")
        self.assertEqual(guard.complete_read(handle), "hello")

        guard.set_ai_enabled(False)
        self.assertFalse(guard.can_read("win-1"))
        with self.assertRaises(PermissionError):
            guard.begin_read("win-1", "tab-1", "blocked")


if __name__ == "__main__":
    unittest.main()
