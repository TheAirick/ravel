"""Agent kill-switch controller managing per-window authorization and in-flight reads."""

from __future__ import annotations

from dataclasses import dataclass


@dataclass
class WindowSession:
    window_id: str
    ai_authorized: bool = False


@dataclass
class ReadHandle:
    handle_id: int
    window_id: str
    tab_id: str
    content: str
    authorized_at_start: bool
    revoked: bool = False
    completed: bool = False


class AgentGuardController:
    """Controls whether local AI automation may read page content across Ravel windows."""

    def __init__(self, *, ai_enabled: bool = False) -> None:
        self.ai_enabled = ai_enabled
        self.primary_window_id: str | None = None
        self._windows: dict[str, WindowSession] = {}
        self._in_flight: dict[int, ReadHandle] = {}
        self._next_handle_id = 1

    def register_window(self, window_id: str, *, primary: bool = False) -> WindowSession:
        session = WindowSession(window_id=window_id, ai_authorized=self.ai_enabled)
        self._windows[window_id] = session
        if primary or self.primary_window_id is None:
            self.primary_window_id = window_id
        return session

    def set_ai_enabled(self, enabled: bool) -> None:
        self.ai_enabled = bool(enabled)
        # BUG: Only updates the primary window, leaving secondary windows authorized
        # and failing to cancel in-flight read handles.
        if self.primary_window_id and self.primary_window_id in self._windows:
            self._windows[self.primary_window_id].ai_authorized = self.ai_enabled

    def can_read(self, window_id: str) -> bool:
        session = self._windows.get(window_id)
        return bool(session and session.ai_authorized)

    def begin_read(self, window_id: str, tab_id: str, content: str = "page-data") -> ReadHandle:
        if not self.can_read(window_id):
            raise PermissionError(f"AI reads disabled for window {window_id}")
        handle = ReadHandle(
            handle_id=self._next_handle_id,
            window_id=window_id,
            tab_id=tab_id,
            content=content,
            authorized_at_start=True,
        )
        self._next_handle_id += 1
        self._in_flight[handle.handle_id] = handle
        return handle

    def complete_read(self, handle: ReadHandle) -> str:
        # BUG: Trusts authorization captured when the read started instead of rechecking
        # live kill-switch and window authorization at completion time.
        if not handle.authorized_at_start:
            raise PermissionError(f"AI read was not authorized for window {handle.window_id}")
        self._in_flight.pop(handle.handle_id, None)
        handle.completed = True
        return handle.content
