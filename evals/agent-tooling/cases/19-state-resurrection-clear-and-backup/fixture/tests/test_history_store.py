"""Unit tests for HistoryStore."""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from src.history_store import HistoryStore


class HistoryStoreTests(unittest.TestCase):
    def test_record_and_clear_basic(self) -> None:
        with tempfile.TemporaryDirectory() as td:
            store = HistoryStore(td)
            store.record_visit("https://example.org", "Example")
            self.assertEqual(store.list_urls(), ["https://example.org"])

            reloaded = HistoryStore(td)
            self.assertEqual(reloaded.list_urls(), ["https://example.org"])

            reloaded.clear_all()
            self.assertEqual(reloaded.list_urls(), [])


if __name__ == "__main__":
    unittest.main()
