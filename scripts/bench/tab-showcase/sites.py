"""RAV-63 tab showcase: the pinned site lists and the 10 tabs that get used."""

from __future__ import annotations

from pathlib import Path

# The 10 used tabs: nine real sites from the list (by name) and the local probe page.
# Actions: scroll = the Down arrow key 40 times; video = click play, 10 s, click pause;
# type = click the field, then type a sentence. Same actions, same order, in every browser.
# (BBC News is not used: Ravel's automation refuses it as a captcha page; see the report.)
USED_REAL = [
    {"key": "wikipedia", "name": "Wikipedia: Linux", "actions": ["scroll"]},
    {"key": "github", "name": "GitHub: Ladybird", "actions": ["scroll"]},
    {"key": "youtube", "name": "YouTube: Big Buck Bunny", "actions": ["video"],
     "play": ".ytp-large-play-button", "pause": ".ytp-play-button"},
    {"key": "mdn", "name": "MDN: JavaScript", "actions": ["scroll"]},
    {"key": "hackernews", "name": "Hacker News", "actions": ["scroll"]},
    {"key": "duckduckgo", "name": "DuckDuckGo", "actions": ["type"], "field": "#searchbox_input, textarea[name=q], input[name=q]"},
    {"key": "python", "name": "Python docs", "actions": ["scroll"]},
    {"key": "rust", "name": "Rust Book", "actions": ["scroll"]},
    {"key": "archwiki", "name": "Arch Wiki", "actions": ["scroll"]},
]
# The probe page: all three, in this order (the panel is fixed, so clicking and typing never scroll).
USED_PROBE = {"key": "probe", "probe": "probe", "actions": ["scroll", "type", "video"],
              "play": "#play", "pause": "#pause", "field": "#text"}


def load(path: Path) -> list[dict]:
    out = []
    for line in path.read_text().splitlines():
        if not line.strip() or line.startswith("#"):
            continue
        cat, name, url = line.split("\t")
        out.append({"category": cat, "name": name, "url": url})
    return out


def domains(sites: list[dict]) -> list[str]:
    """Registrable-ish domains (last two labels; three for co.uk-style names) for Ravel's
    automation allow-list."""
    out = set()
    for s in sites:
        host = s["url"].split("/")[2]
        parts = host.split(".")
        n = 3 if len(parts) >= 3 and parts[-2] in ("co", "com", "go", "net", "org", "gov", "edu", "ac", "or", "ne") and len(parts[-1]) == 2 else 2
        out.add(".".join(parts[-n:]))
    return sorted(out)


def used_tabs(sites: list[dict], probe_urls: dict[str, str]) -> list[dict]:
    by_name = {s["name"]: s for s in sites}
    used = [dict(u, url=by_name[u["name"]]["url"]) for u in USED_REAL if u["name"] in by_name]
    used.append(dict(USED_PROBE, url=probe_urls["probe"]))
    return used
