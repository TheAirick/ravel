"""RAV-48 cloud soak: the realistic profile (3 Spaces, about 40 tabs) and the config that goes with it.

Every tab is a real public site except the four "probe" tabs, which are pages served by the soak's
own HTTP server on 127.0.0.1 so the run can check smart resume (scroll and video position) without
synthetic input or page scripting from outside: the probe page reports its own state back.
"""

from __future__ import annotations

import json
import time
from pathlib import Path

# Space ids (session.json) and display names.
SPACES = [
    ("default", "Personal"),
    ("work", "Work"),
    ("research", "Research"),
]

# Folders: id, name, Space, pinned folder?, folder sleep level ("" = kind default).
FOLDERS = [
    ("group-1", "Reading", "default", True, ""),
    ("group-2", "Live", "default", True, "doze"),
    ("group-3", "Docs", "work", True, ""),
    ("group-4", "Papers", "research", True, ""),
]

PROBE = "probe:"  # url prefix: probe:<name>?kind=<kind>, rewritten to the local probe server

# (title, url, space, kind, folder id, per-tab sleep level, note)
#   kind: essential | pinned | today   (a tab in a folder is "pinned"-kind: folders are pinned)
TABS = [
    # Essentials (shared by every Space; default level: Freeze, never unload)
    ("Wikipedia", "https://en.wikipedia.org/wiki/Main_Page", "default", "essential", "", "", "docs"),
    ("GitHub: Ladybird", "https://github.com/LadybirdBrowser/ladybird", "default", "essential", "", "", "github"),
    ("Hacker News", "https://news.ycombinator.com/", "default", "essential", "", "", "news"),
    ("Element (chat, doze)", "https://app.element.io/", "default", "essential", "", "doze", "webmail-like heavy JS app"),
    ("Probe: essential scroll", PROBE + "ess-scroll?kind=scroll", "default", "essential", "", "", "probe"),
    # Personal
    ("GNU (home)", "https://www.gnu.org/", "default", "today", "", "", "home tab"),
    ("BBC News", "https://www.bbc.com/news", "default", "pinned", "", "", "news"),
    ("YouTube (playing)", "https://www.youtube.com/watch?v=aqz-KE-bpKQ", "default", "pinned", "", "", "video"),
    ("Probe: playing video", PROBE + "vid-play?kind=video-playing", "default", "pinned", "", "", "probe"),
    ("Linux kernel", "https://en.wikipedia.org/wiki/Linux_kernel", "default", "pinned", "group-1", "", "docs"),
    ("The Guardian", "https://www.theguardian.com/international", "default", "pinned", "group-1", "", "news"),
    ("cgroups", "https://en.wikipedia.org/wiki/Cgroups", "default", "pinned", "group-1", "", "docs"),
    ("Wikimedia live edits", "https://stream.wikimedia.org/v2/ui/#/", "default", "pinned", "group-2", "", "live stream"),
    ("Lightning map (live)", "https://map.blitzortung.org/", "default", "pinned", "group-2", "", "live websocket map"),
    ("AP News", "https://apnews.com/", "default", "today", "", "", "news"),
    ("CNN Lite", "https://lite.cnn.com/", "default", "today", "", "", "news"),
    ("r/linux", "https://old.reddit.com/r/linux/", "default", "today", "", "", "news"),
    ("YouTube (paused)", "https://www.youtube.com/watch?v=jNQXAC9IVRw", "default", "today", "", "", "video"),
    ("Probe: scroll", PROBE + "today-scroll?kind=scroll", "default", "today", "", "", "probe"),
    # Work
    ("Ladybird issues", "https://github.com/LadybirdBrowser/ladybird/issues", "work", "pinned", "", "", "github"),
    ("MDN JavaScript", "https://developer.mozilla.org/en-US/docs/Web/JavaScript", "work", "pinned", "", "", "docs"),
    ("Rust std", "https://doc.rust-lang.org/std/", "work", "pinned", "group-3", "", "docs"),
    ("Python asyncio", "https://docs.python.org/3/library/asyncio.html", "work", "pinned", "group-3", "", "docs"),
    ("cgroup v2 docs", "https://docs.kernel.org/admin-guide/cgroup-v2.html", "work", "pinned", "group-3", "", "docs"),
    ("Excalidraw", "https://excalidraw.com/", "work", "today", "", "", "heavy JS app"),
    ("TodoMVC React", "https://todomvc.com/examples/react/dist/", "work", "today", "", "", "JS app"),
    ("Photopea", "https://www.photopea.com/", "work", "today", "", "", "heavy JS app"),
    ("GitHub Status (always awake)", "https://www.githubstatus.com/", "work", "today", "", "always-awake", "dashboard"),
    ("Probe: paused video", PROBE + "vid-pause?kind=video-paused", "work", "today", "", "", "probe"),
    # Research
    ("arXiv cs.OS", "https://arxiv.org/list/cs.OS/recent", "research", "pinned", "", "", "docs"),
    ("OpenStreetMap", "https://www.openstreetmap.org/", "research", "pinned", "", "", "heavy JS map"),
    ("Nature", "https://www.nature.com/", "research", "pinned", "group-4", "", "news"),
    ("zram", "https://en.wikipedia.org/wiki/Zram", "research", "pinned", "group-4", "", "docs"),
    ("LWN", "https://lwn.net/", "research", "pinned", "group-4", "", "news"),
    ("The Verge", "https://www.theverge.com/", "research", "today", "", "", "heavy news"),
    ("NPR", "https://www.npr.org/", "research", "today", "", "", "news"),
    ("docs.rs tokio", "https://docs.rs/tokio/latest/tokio/", "research", "today", "", "", "docs"),
    ("web.dev", "https://web.dev/", "research", "today", "", "", "docs"),
    ("Stack Overflow", "https://stackoverflow.com/questions", "research", "today", "", "", "docs"),
    ("Ars Technica", "https://arstechnica.com/", "research", "today", "", "", "heavy news"),
]

# The tab left on screen between actions. Its site is used by no other tab: same-site tabs share one
# renderer, and a renderer that hosts the visible tab never freezes.
HOME_TITLE = "GNU (home)"

# URLs for `ravel read` (agent path) and for churn "open" actions.
READ_URLS = [
    "https://en.wikipedia.org/wiki/Cgroups",
    "https://docs.kernel.org/admin-guide/cgroup-v2.html",
    "https://lwn.net/",
    "https://news.ycombinator.com/",
    "https://www.rust-lang.org/",
    "https://developer.mozilla.org/en-US/docs/Web/API/Page_Visibility_API",
    "https://en.wikipedia.org/wiki/Ladybird_(web_browser)",
    "https://www.kernel.org/",
]
CHURN_URLS = [
    "https://en.wikipedia.org/wiki/Special:Random",
    "https://en.wikipedia.org/wiki/Bolero_(Ravel)",
    "https://news.ycombinator.com/newest",
    "https://github.com/LadybirdBrowser/ladybird/pulls",
    "https://developer.mozilla.org/en-US/docs/Web/CSS",
    "https://www.bbc.com/news/technology",
    "https://docs.python.org/3/tutorial/",
    "https://www.openstreetmap.org/#map=12/48.8566/2.3522",
    "https://excalidraw.com/",
    "https://www.theguardian.com/technology",
]


def effective_level(kind: str, folder_level: str, tab_level: str, timers: dict) -> str:
    """The level the design gives this tab (tab > folder > kind default)."""
    if tab_level:
        return tab_level
    if folder_level:
        return folder_level
    if kind == "essential":
        return "freeze"
    if kind == "pinned":
        return f"unload {timers['pinned_unload']}"
    return f"unload {timers['today_unload']}"


def profile_domains() -> list[str]:
    """Every site the profile and the churn open, as allowed_domains entries."""
    hosts = set()
    for url in [t[1] for t in TABS] + CHURN_URLS:
        if url.startswith("https://"):
            host = url.split("/")[2]
            parts = host.split(".")
            hosts.add(".".join(parts[-2:]))
    return sorted(hosts)


def config_toml(timers: dict) -> str:
    # Live-tab automation (sleep-tab, close-tab) in the user's Spaces needs the site in allowed_domains.
    domains = ", ".join(f'"{d}"' for d in profile_domains())
    spaces = "\n".join(
        f"""[automation.spaces.{key}]
trust = "full-control"
allowed_domains = [{domains}]
"""
        for key in ("default", "personal", "work", "research"))
    return f"""# RAV-48 cloud soak profile (throwaway HOME). Short sleep timers so one hour covers every state.
[automation]
enabled = true

[automation.spaces.automation]
trust = "full-control"
web = "public"
logins = "sandboxed"

{spaces}
[lifecycle]
enabled = true
freeze_after = "{timers['freeze_after']}"

[lifecycle.essentials]
sleep = "freeze"

[lifecycle.pinned]
sleep = "unload"
unload_after = "{timers['pinned_unload']}"

[lifecycle.today]
sleep = "unload"
unload_after = "{timers['today_unload']}"
"""


PROBE_NAMES = [t[1][len(PROBE):].split("?")[0] for t in TABS if t[1].startswith(PROBE)]


def resolve_url(url: str, probe_bases: list[str]) -> str:
    """probe:<name> -> the probe's own loopback host (one per probe, so one renderer per probe)."""
    if url.startswith(PROBE):
        name = url[len(PROBE):].split("?")[0]
        return f"{probe_bases[PROBE_NAMES.index(name)]}/probe/{url[len(PROBE):]}"
    return url


def build_session(probe_bases: list[str]) -> tuple[dict, list[dict]]:
    """session.json for the profile, and the tab table the soak keeps (id -> what it is)."""
    now = int(time.time() * 1000)
    folder_by_id = {f[0]: f for f in FOLDERS}
    tabs = []
    meta = []
    home_id = -1
    for i, (title, url, space, kind, folder, level, note) in enumerate(TABS, start=1):
        real = resolve_url(url, probe_bases)
        entry = {
            "id": i, "title": title, "url": real, "faviconSource": "",
            "isPinned": kind == "pinned", "isEssential": kind == "essential",
            "groupId": folder, "stackId": "", "splitGroupId": "",
            "workspaceId": space, "lastActiveMs": now - i * 1000, "unloaded": False,
        }
        if level:
            entry["sleep"] = level
        tabs.append(entry)
        f = folder_by_id.get(folder)
        meta.append({
            "id": i, "title": title, "url": real, "space": space, "kind": kind,
            "folder": f[1] if f else "", "folder_level": f[4] if f else "", "tab_level": level,
            "note": note, "probe": url[len(PROBE):].split("?")[0] if url.startswith(PROBE) else "",
        })
        if title == HOME_TITLE:
            home_id = i
    groups = [{
        "id": gid, "name": name, "color": "", "isPinned": pinned, "isExpanded": True,
        "parentGroupId": "", "workspaceId": space, "viewMode": "list",
        **({"sleep": level} if level else {}),
    } for gid, name, space, pinned, level in FOLDERS]
    root = {
        "version": 1,
        "sidebar": {"width": 308, "collapsed": False, "pinnedCollapsed": False},
        "activeWorkspaceId": "default",
        "workspaces": [{"id": sid, "name": name, "icon": "", "accent": "",
                        "lastActiveTabId": home_id if sid == "default" else -1,
                        "profileKey": f"space-{sid}"} for sid, name in SPACES],
        "nextWorkspaceId": len(SPACES) + 1,
        "groups": groups, "stacks": [], "splitGroups": [], "essentialSlots": [],
        "tabs": tabs, "activeTabId": home_id, "archivedTabs": [],
    }
    return root, meta


def write_profile(sandbox: Path, probe_bases: list[str], timers: dict) -> list[dict]:
    (sandbox / "config" / "ravel").mkdir(parents=True, exist_ok=True)
    (sandbox / "state" / "ravel").mkdir(parents=True, exist_ok=True)
    (sandbox / "config" / "ravel" / "config.toml").write_text(config_toml(timers))
    root, meta = build_session(probe_bases)
    (sandbox / "state" / "ravel" / "session.json").write_text(json.dumps(root, indent=2))
    return meta
