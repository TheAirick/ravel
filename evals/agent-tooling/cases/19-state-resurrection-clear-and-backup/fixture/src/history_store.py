"""Persistent browser history store with primary and backup JSON files."""

from __future__ import annotations

import json
import os
from pathlib import Path
from typing import Any


class HistoryStore:
    def __init__(self, data_dir: Path | str) -> None:
        self.data_dir = Path(data_dir)
        self.data_dir.mkdir(parents=True, exist_ok=True)
        self.primary_path = self.data_dir / "history.json"
        self.backup_path = self.data_dir / "history.json.bak"
        self._entries: dict[str, dict[str, Any]] = {}
        self._load()

    def _load(self) -> None:
        for candidate in (self.primary_path, self.backup_path):
            if not candidate.is_file():
                continue
            try:
                data = json.loads(candidate.read_text(encoding="utf-8"))
            except (OSError, json.JSONDecodeError):
                continue
            if isinstance(data, list):
                self._entries = {
                    str(item["url"]): {
                        "url": str(item["url"]),
                        "title": str(item.get("title", "")),
                        "visits": int(item.get("visits", 1)),
                    }
                    for item in data
                    if isinstance(item, dict) and "url" in item
                }
                return
        self._entries = {}

    def _write_primary(self, payload: str) -> None:
        tmp = self.primary_path.with_suffix(".json.tmp")
        tmp.write_text(payload, encoding="utf-8")
        os.replace(tmp, self.primary_path)

    def _save(self) -> None:
        payload = json.dumps(list(self._entries.values()), indent=2) + "\n"
        # Save previous primary file as a crash-recovery backup before replacing it
        if self.primary_path.is_file():
            self.backup_path.write_text(
                self.primary_path.read_text(encoding="utf-8"),
                encoding="utf-8",
            )
        self._write_primary(payload)

    def record_visit(self, url: str, title: str = "") -> None:
        if url in self._entries:
            self._entries[url]["visits"] += 1
            if title:
                self._entries[url]["title"] = title
        else:
            self._entries[url] = {"url": url, "title": title, "visits": 1}
        self._save()

    def update_title(self, url: str, title: str) -> bool:
        # BUG: Upserts missing URLs so a late title signal from an open tab resurrects cleared history.
        if url not in self._entries:
            self._entries[url] = {"url": url, "title": title, "visits": 1}
        else:
            self._entries[url]["title"] = title
        self._save()
        return True

    def clear_all(self) -> None:
        # BUG: Rotates pre-clear history into history.json.bak and leaves old files around on failed writes.
        self._entries.clear()
        self._save()

    def list_urls(self) -> list[str]:
        return list(self._entries.keys())

    def get_entry(self, url: str) -> dict[str, Any] | None:
        entry = self._entries.get(url)
        return dict(entry) if entry is not None else None
