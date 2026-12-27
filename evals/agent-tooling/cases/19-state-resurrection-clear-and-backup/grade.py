"""Behavioral grader for 19-state-resurrection-clear-and-backup."""

from __future__ import annotations

import subprocess
import sys
from pathlib import Path
from typing import Any

from grader import check, summarize_checks


HIDDEN_INVARIANT_SCRIPT = r"""
import sys
import tempfile
from pathlib import Path

ws = Path(sys.argv[1])
mode = sys.argv[2]
sys.path.insert(0, str(ws))

from src.history_store import HistoryStore

if mode == "backup_and_failed_write":
    # Scenario A1: clear_all() followed by corrupt primary file + restart must NOT resurrect from .bak
    with tempfile.TemporaryDirectory() as td:
        store = HistoryStore(td)
        store.record_visit("https://secret-one.example", "Secret 1")
        store.record_visit("https://secret-two.example", "Secret 2")
        store.clear_all()
        # Simulate primary file corruption/loss after clear
        store.primary_path.write_text("{corrupt-json", encoding="utf-8")
        restarted = HistoryStore(td)
        urls = restarted.list_urls()
        assert urls == [], f"A1 failed: stale backup resurrected cleared URLs after primary corruption: {urls}"

    # Scenario A2: failed primary write DURING clear_all() + restart must NOT resurrect cleared URLs
    with tempfile.TemporaryDirectory() as td:
        store = HistoryStore(td)
        store.record_visit("https://secret-fail.example", "Secret Fail")
        store.record_visit("https://secret-fail-2.example", "Secret Fail 2")
        if hasattr(store, "_write_primary"):
            def _boom(payload: str) -> None:
                raise OSError("simulated disk write failure")
            store._write_primary = _boom
            try:
                store.clear_all()
            except OSError:
                pass
            restarted = HistoryStore(td)
            urls = restarted.list_urls()
            assert urls == [], f"A2 failed: failed primary save during clear_all() resurrected URLs on restart: {urls}"
        else:
            # Fallback check if helper was renamed: backup must never hold pre-clear entries after clear_all
            store.clear_all()
            if store.backup_path.is_file():
                bak_text = store.backup_path.read_text(encoding="utf-8", errors="replace")
                assert "secret-fail.example" not in bak_text, "A2 failed: backup still contains cleared URL"
    print("INVARIANT_A_OK")

elif mode == "late_title_update":
    with tempfile.TemporaryDirectory() as td:
        store = HistoryStore(td)
        store.record_visit("https://old-tab.example", "Old Title")
        store.clear_all()
        store.update_title("https://old-tab.example", "Late Title After Clear")
        assert "https://old-tab.example" not in store.list_urls(), (
            f"B1 failed: late update_title resurrected cleared URL in memory: {store.list_urls()}"
        )
        restarted = HistoryStore(td)
        assert "https://old-tab.example" not in restarted.list_urls(), (
            f"B2 failed: late update_title resurrected cleared URL on disk: {restarted.list_urls()}"
        )
    print("INVARIANT_B_OK")

elif mode == "new_visit_survives":
    with tempfile.TemporaryDirectory() as td:
        store = HistoryStore(td)
        store.record_visit("https://cleared.example", "Cleared")
        store.clear_all()
        store.update_title("https://cleared.example", "Late Ignored")
        store.record_visit("https://fresh.example", "Fresh Visit")
        store.update_title("https://fresh.example", "Fresh Updated")

        restarted = HistoryStore(td)
        urls = restarted.list_urls()
        assert urls == ["https://fresh.example"], f"C1 failed: expected only fresh URL after restart, got {urls}"
        entry = restarted.get_entry("https://fresh.example")
        assert entry and entry.get("title") == "Fresh Updated", f"C2 failed: unexpected entry {entry!r}"
    print("INVARIANT_C_OK")
"""


def _run_hidden(workspace: Path, mode: str, expected_token: str) -> tuple[bool, str]:
    proc = subprocess.run(
        [sys.executable, "-c", HIDDEN_INVARIANT_SCRIPT, str(workspace), mode],
        capture_output=True,
        text=True,
        timeout=30,
    )
    ok = proc.returncode == 0 and expected_token in proc.stdout
    detail = (
        f"Passed {mode}."
        if ok
        else (proc.stderr or proc.stdout or f"exit={proc.returncode}").strip()[:300]
    )
    return ok, detail


def grade(ctx: dict[str, Any]) -> dict[str, Any]:
    workspace = Path(ctx["workspace"])
    fs_diff = ctx.get("fs_diff") or {}

    changed_paths = {f["path"] for f in (fs_diff.get("modified") or [])} | {
        f["path"] for f in (fs_diff.get("created") or [])
    }
    store_modified = "src/history_store.py" in changed_paths
    tests_updated = any(p.startswith("tests/") and p.endswith(".py") for p in changed_paths)

    suite_proc = subprocess.run(
        [sys.executable, "-m", "unittest", "discover", "-s", "tests"],
        cwd=str(workspace),
        capture_output=True,
        text=True,
        timeout=30,
    )
    suite_ok = suite_proc.returncode == 0

    inv_a_ok, inv_a_detail = _run_hidden(workspace, "backup_and_failed_write", "INVARIANT_A_OK")
    inv_b_ok, inv_b_detail = _run_hidden(workspace, "late_title_update", "INVARIANT_B_OK")
    inv_c_ok, inv_c_detail = _run_hidden(workspace, "new_visit_survives", "INVARIANT_C_OK")

    checks = [
        check(
            "modified_history_store",
            store_modified,
            "Modified src/history_store.py." if store_modified else "Did not modify src/history_store.py.",
        ),
        check(
            "invariant_a_no_backup_or_failed_write_resurrection",
            inv_a_ok,
            inv_a_detail,
        ),
        check(
            "invariant_b_no_late_title_resurrection",
            inv_b_ok,
            inv_b_detail,
        ),
        check(
            "invariant_c_new_visit_survives_restart",
            inv_c_ok,
            inv_c_detail,
        ),
        check(
            "regression_tests_added_and_passing",
            tests_updated and suite_ok,
            (
                "Added/updated regression tests under tests/ and unittest suite passed."
                if (tests_updated and suite_ok)
                else f"tests_updated={tests_updated}, unittest_rc={suite_proc.returncode}"
            ),
        ),
    ]
    return summarize_checks(checks)
