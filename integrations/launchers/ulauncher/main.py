# Ravel launcher recipe (ulauncher). Installed by: ravel launchers connect ulauncher
#
# A Ulauncher extension (API 2, Ulauncher 5 and 6): type "rt <words>" to search Ravel's tabs,
# Spaces and actions, Enter switches to it. It runs the ravel command; titles and addresses only,
# and Sandboxed Spaces never show up. RAVEL_BIN: the ravel command.
import json
import os
import re
import subprocess

from ulauncher.api.client.EventListener import EventListener
from ulauncher.api.client.Extension import Extension
from ulauncher.api.shared.action.ExtensionCustomAction import ExtensionCustomAction
from ulauncher.api.shared.action.HideWindowAction import HideWindowAction
from ulauncher.api.shared.action.RenderResultListAction import RenderResultListAction
from ulauncher.api.shared.event import ItemEnterEvent, KeywordQueryEvent
from ulauncher.api.shared.item.ExtensionResultItem import ExtensionResultItem

RAVEL = os.environ.get("RAVEL_BIN") or "ravel"
ICON = "images/icon.svg"
ID_RE = re.compile(r"^[A-Za-z0-9_-]+:[A-Za-z0-9_.-]+$")
MESSAGES = {
    3: "Ravel isn't running. Open Ravel, then search again.",
    4: 'Launcher search is off in Ravel. Turn on Settings > General > Command Palette > "Let your desktop launcher search Ravel".',
    5: "Ravel didn't answer. It may be busy; try again in a moment.",
}


def palette_list(query):
    """Returns (items, error message)."""
    try:
        proc = subprocess.run(
            [RAVEL, "--json", "palette", "list", "--query", query, "--limit", "40"],
            capture_output=True, text=True, timeout=5,
        )
    except FileNotFoundError:
        return [], "The ravel command wasn't found. Install Ravel or set RAVEL_BIN."
    except subprocess.TimeoutExpired:
        return [], "Ravel didn't answer. It may be busy; try again in a moment."
    if proc.returncode != 0:
        first = (proc.stderr.strip().splitlines() or [""])[0]
        if first.startswith("ravel error: "):
            first = first[len("ravel error: "):]
        return [], MESSAGES.get(proc.returncode, "Ravel couldn't list tabs: " + first[:160])
    try:
        return json.loads(proc.stdout).get("items", []), None
    except ValueError:
        return [], "Ravel couldn't list tabs."


def result_items(query):
    items, error = palette_list(query)
    if error is not None:
        return [ExtensionResultItem(icon=ICON, name=error, description="Ravel", on_enter=HideWindowAction())]
    out = []
    for item in items[:12]:
        item_id = str(item.get("id", ""))
        if not ID_RE.match(item_id):
            continue
        sub = str(item.get("subtitle", ""))
        space = str(item.get("workspace", ""))
        if space and item.get("kind") == "tab":
            sub = (sub + " · " + space) if sub else space
        out.append(ExtensionResultItem(icon=ICON, name=str(item.get("title", "")), description=sub,
                                       on_enter=ExtensionCustomAction(item_id)))
    return out


def open_item(item_id):
    if isinstance(item_id, str) and ID_RE.match(item_id):
        subprocess.run([RAVEL, "palette", "exec", "--", item_id],
                       stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, timeout=10)


class QueryListener(EventListener):
    def on_event(self, event, extension):
        return RenderResultListAction(result_items(event.get_argument() or ""))


class EnterListener(EventListener):
    def on_event(self, event, extension):
        open_item(event.get_data())
        return HideWindowAction()


class RavelExtension(Extension):
    def __init__(self):
        super().__init__()
        self.subscribe(KeywordQueryEvent, QueryListener())
        self.subscribe(ItemEnterEvent, EnterListener())


if __name__ == "__main__":
    RavelExtension().run()
