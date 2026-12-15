#!/usr/bin/env python3
"""Generates the RAV-54 mockup HTML from the RAV-48 / RAV-51 mockup sources (same CSS and icon sprite)."""
import os, re, sys

D = sys.argv[1]  # docs/design
OUT = os.path.join(D, "rav-54")
os.makedirs(OUT, exist_ok=True)

fm = open(os.path.join(D, "rav-48/folder-menu.html")).read()
css48 = fm[: fm.index("body{width:1270px;}</style>")]
sprite48 = re.search(r'<svg width="0" height="0" style="position:absolute">.*?</svg>', fm, re.S).group(0)

perf = open(os.path.join(D, "rav-51/performance.html")).read()


def ic(name, size=16, style=""):
    return f'<svg class="ic" width="{size}" height="{size}" style="{style}"><use href="#i-{name}"/></svg>'


def fav(ch, bg, fg="#fff"):
    return f'<span class="fav" style="width:16px;height:16px;background:{bg};color:{fg};font-size:10px;">{ch}</span>'


EXTRA48 = """
.spacebar { gap: 8px; }
.spacebar .d { width: 6px; height: 6px; border-radius: 3px; background: rgba(255,255,255,.35); position: relative; }
.spacebar .d.on { width: 16px; }
.spacebar .d.asleep { background: rgba(255,255,255,.16); }
.spacebar .d.ctx::after { content: ""; position: absolute; left: -6px; top: -6px; width: 18px; height: 18px; border-radius: 9px;
  box-shadow: inset 0 0 0 1px rgba(255,255,255,.28); background: rgba(255,255,255,.06); }
.mhdr .sd { width: 8px; height: 8px; border-radius: 4px; margin-right: 7px; }
.mi .tag { font-size: 10px; font-weight: 600; color: var(--t3); background: rgba(255,255,255,.07); border-radius: 4px; padding: 1px 5px; }
.inset { position: absolute; font-size: 11px; font-weight: 600; color: var(--t3); letter-spacing: .3px; }
.tip { position: absolute; height: 24px; border-radius: 6px; background: rgba(38,38,39,.96); padding: 0 9px; display: flex; align-items: center;
  font-size: 11px; color: var(--t1); white-space: nowrap; box-shadow: inset 0 0 0 1px rgba(255,255,255,.12), 0 4px 16px rgba(0,0,0,.45); z-index: 7; }
.tip .m { color: var(--t3); margin: 0 5px; }
.strip { position: relative; width: 308px; height: 64px; border-radius: 10px; overflow: visible;
  background: var(--glass); box-shadow: inset 0 0 0 1px rgba(255,255,255,.06); }
.strip .spacebar { bottom: 10px; }
.panel { display: flex; flex-direction: column; gap: 10px; }
.panel .lbl { font-size: 12px; font-weight: 600; color: var(--t1); }
.panel .lbl { min-height: 34px; }
.panel .lbl span { font-weight: 400; color: var(--t3); margin-left: 6px; }
.panel .cap { font-size: 11px; color: var(--t2); line-height: 1.5; width: 308px; }
.grid { display: grid; grid-template-columns: repeat(3, 308px); gap: 34px 40px; padding: 4px 2px 24px; }
.halo { position: absolute; width: 12px; height: 12px; border-radius: 6px; box-shadow: inset 0 0 0 1.5px rgba(122,162,247,.55); left: -3px; top: -3px; }
"""


def page48(title_k, title_t, title_s, width, body, note):
    return (
        "<!doctype html><html><head><meta charset='utf-8'><title>RAV-54</title><style>"
        + css48[css48.index("@font-face"):]
        + EXTRA48
        + f"body{{width:{width}px;}}</style></head><body>"
        + sprite48
        + f'<div class="caption"><span class="k">{title_k}</span><span class="t">{title_t}</span><span class="s">{title_s}</span></div>'
        + body
        + f'<div class="note">{note}</div></body></html>'
    )


# ---------------------------------------------------------------- mockup 1: Space dot menu
def sidebar(spacebar):
    return f"""<div class="sidebar"><div class="util"><div class="b">{ic('more')}</div><div class="b">{ic('sidebar')}</div><div class="sp"></div>
<div class="b">{ic('arrow-left')}</div><div class="b dim">{ic('arrow-right')}</div><div class="b">{ic('refresh')}</div></div>
<div class="url">kagi.com<span class="path">/search</span><span class="more">{ic('more')}</span></div>
<div class="ess"><div class="tile">{fav('&#9654;', '#E5342A')}</div><div class="tile">{fav('D', '#5865F2')}</div><div class="tile">{fav('N', '#F5B342', '#1a1300')}</div></div>
<div class="list">
<div class="row folder">{ic('folder-open', 16, 'color:rgba(255,255,255,.78)')}<span>Daily</span>{ic('chevron-down', 14, '')}</div>
<div class="row indent">{fav('r', '#FF5414')}<span class="ttl">r/linux &middot; Wayland 2.0 is here</span></div>
<div class="row unloaded indent">{fav('X', '#0d0d0d')}<span class="ttl">Home / X</span></div>
<div class="divider"><i></i></div>
<div class="row active">{fav('K', '#FFB319', '#2a1d00')}<span class="ttl">cgroup memory.reclaim - Kagi Search</span></div>
<div class="row">{fav('&#10022;', '#4F7DF3')}<span class="ttl">Gemini &middot; Plan the RAV-54 rollout</span></div>
<div class="row newtab"><span style="width:16px;display:grid;place-items:center">{ic('plus', 12)}</span><span>New Tab</span></div>
</div>{spacebar}</div>"""


canvas = """<div class="canvas"><div class="page"><div class="bar" style="width:30%"></div><div class="h"></div><div class="bar" style="width:90%"></div>
<div class="bar" style="width:84%"></div><div class="bar" style="width:70%"></div><div class="media"></div><div class="bar" style="width:88%"></div></div></div>"""

levels_rows = lambda checked, inh: "".join(
    f'<div class="mi {"hl" if lv==checked else ""}">{ic(g)}<span>{name}</span><span class="r"><span class="slot">'
    + (ic("check", 16, "") .replace('class="ic"', 'class="ic chk"') if lv == checked else ('<span class="inh"></span>' if lv == inh else ""))
    + "</span></span></div>"
    for lv, g, name in [("awake", "sun", "Always awake"), ("doze", "moon", "Doze"), ("freeze", "snowflake", "Freeze"), ("unload", "power", "Unload after")]
)

spacebar1 = """<div class="spacebar"><span class="d on" style="background:#7AA2F7"></span><span class="d ctx"></span><span class="d asleep"></span><span class="d"></span></div>"""

menu_work = f"""<div class="menu" style="left:96px;top:582px;width:236px">
<div class="mhdr"><span class="sd" style="background:#9ECE6A"></span><span style="color:var(--t1)">Work</span></div>
<div class="mi noicon"><span>Edit Space&hellip;</span></div>
<div class="msep"><i></i></div>
<div class="mi open">{ic('moon')}<span>Sleep</span><span class="r"><span class="det">Freeze</span>{ic('chevron-right').replace('class="ic"', 'class="ic chev"')}</span></div>
<div class="mi">{ic('snowflake')}<span>Sleep Space now</span><span class="r"><span class="det">11 tabs</span></span></div>
</div>"""

sub_work = f"""<div class="menu" style="left:330px;top:332px;width:292px">
<div class="mhdr">Tabs in this Space</div>
<div class="mi"><span><span style="width:16px;display:inline-block"></span>Use default</span><span class="r"><span class="det">Each tab&rsquo;s own level</span></span></div>
<div class="msep"><i></i></div>
{levels_rows('freeze', None)}
<div class="chips"><span class="chip">15m</span><span class="chip">30m</span><span class="chip">1h</span><span class="chip">2h</span><span class="chip">4h</span><span class="chip">&hellip;</span></div>
<div class="msep"><i></i></div>
<div class="mcap">Essentials keep their own setting</div>
<div class="mcap" style="padding-top:0">Folders and tabs with their own level keep it</div>
</div>"""

menu_shop = f"""<div class="menu" style="left:660px;top:150px;width:236px">
<div class="mhdr"><span class="sd" style="background:#E0AF68;opacity:.5"></span><span style="color:var(--t1)">Shopping</span><span style="margin-left:6px;font-weight:400">&middot; Asleep since 14:02</span></div>
<div class="mi noicon"><span>Edit Space&hellip;</span></div>
<div class="msep"><i></i></div>
<div class="mi">{ic('moon')}<span>Sleep</span><span class="r"><span class="det">Unload 30m</span>{ic('chevron-right').replace('class="ic"', 'class="ic chev"')}</span></div>
<div class="mi hl">{ic('sun')}<span>Wake Space</span><span class="r"><span class="det">0 MB now</span></span></div>
</div>"""

body1 = f"""<div style="position:relative;width:1240px;height:820px"><div class="window" style="width:940px;height:780px">{sidebar(spacebar1)}{canvas}
{menu_work}{sub_work}
<div class="inset" style="left:662px;top:128px">RIGHT-CLICK A SLEEPING SPACE</div>{menu_shop}
<svg class="pointer" style="left:476px;top:466px" viewBox="0 0 14 20"><path d="M1 1 L1 16 L5 12.5 L7.8 18.6 L10.2 17.5 L7.5 11.6 L12.6 11.4 Z" fill="#fff" stroke="#000" stroke-width="1.1" stroke-linejoin="round"/></svg>
</div>
<div class="callout" style="left:628px;top:368px"><i style="width:22px"></i><b>Space level</b>&nbsp;below folders, above notifications &amp; kind defaults</div>
<div class="callout" style="left:628px;top:470px"><i style="width:22px"></i><b>Check</b>&nbsp;= set on this Space (saved in session.json)</div>
<div class="callout" style="left:628px;top:668px"><i style="width:22px"></i><b>Sleep Space now</b>&nbsp;every hidden tab, Doze too; dot dims</div>
<div class="callout" style="left:902px;top:244px"><i style="width:22px"></i><b>Wake Space</b>&nbsp;back to each tab&rsquo;s level; nothing reloads</div>
<div class="callout" style="left:170px;top:784px"><i style="width:22px"></i><b>Space dots</b>&nbsp;Personal (here) &middot; Work (menu) &middot; Shopping (asleep, dimmed) &middot; Automation</div>
</div>"""

note1 = ("<b>Right-click a Space dot</b> now opens this small menu instead of going straight to the editor: <b>Edit Space&hellip;</b> opens "
         "today&rsquo;s editor (name, icon, color, Delete). The <b>Sleep</b> submenu is the RAV-48 folder submenu (SleepMenu.js) with the header "
         "&ldquo;Tabs in this Space&rdquo;. <b>Sleep Space now</b> and <b>Wake Space</b> swap in place. The Space you are in never shows "
         "&ldquo;Sleep Space now&rdquo;; it shows the level row only. The Automation Space gets the same menu, with its level set in Settings &rarr; Performance.")

open(os.path.join(OUT, "space-menu.html"), "w").write(
    page48("RAV-54 &middot; MOCKUP 1", "Space dot menu &rarr; Sleep", "&ldquo;Work&rdquo; set to Freeze; &ldquo;Shopping&rdquo; is asleep (dimmed dot)", 1240, body1, note1))


# ---------------------------------------------------------------- mockup 2: Space dot states + Automation quiet state
def strip(dots, extra=""):
    return f'<div class="strip"><div class="spacebar">{dots}</div>{extra}</div>'


P = '<span class="d on" style="background:#7AA2F7"></span>'
W = '<span class="d"></span>'
WS = '<span class="d asleep"></span>'
panels = [
    ("Awake", "today", strip(P + W + W + W), "Inactive dots at ink &alpha;0.35, unchanged. Hover &alpha;0.60."),
    ("A Space is asleep", "you chose Sleep Space now", strip(P + W + WS + W), "The dot drops to ink &alpha;0.16 over Motion.quick (140 ms). Nothing else in the sidebar changes. Hover still lifts it to &alpha;0.60."),
    ("Asleep, on hover", "tooltip says it plainly", strip(P + W + '<span class="d asleep" style="background:rgba(255,255,255,.6)"></span>' + W,
        '<div class="tip" style="left:96px;top:-30px">Shopping<span class="m">&middot;</span>Asleep<span class="m">&middot;</span>Right-click to wake</div>'),
     "Existing Space tooltip (300 ms delay) gains one word."),
    ("Automation, at zero", "no assistant session, no read", strip(P + W + W + WS,
        '<div class="tip" style="left:120px;top:-30px">Automation<span class="m">&middot;</span>Asleep<span class="m">&middot;</span>0 MB</div>'),
     "Its tabs are unloaded and nothing runs for it. Same dimmed dot as any sleeping Space; the tooltip adds the memory number."),
    ("Automation, working", "an assistant is reading or driving a tab", strip(P + W + W + '<span class="d" style="background:rgba(122,162,247,.85)"><i class="halo"></i></span>',
        '<div class="tip" style="left:120px;top:-30px">Automation<span class="m">&middot;</span>Working</div>'),
     "The RAV-42 busy halo, unchanged. A read that wakes the Space looks exactly like this; there is no separate &ldquo;waking&rdquo; state."),
    ("Automation, frozen", "the 2 minutes after the assistant is done", strip(P + W + W + W,
        '<div class="tip" style="left:96px;top:-30px">Automation<span class="m">&middot;</span>Frozen<span class="m">&middot;</span>unloads in 2 min</div>'),
     "Normal dot. Agent tabs are frozen (0% CPU, compressed), so a follow-up command is instant. Then they unload and the dot dims."),
]
body2 = '<div class="grid">' + "".join(
    f'<div class="panel"><div class="lbl">{t}<span>{s}</span></div><div style="height:30px"></div>{st}<div class="cap">{c}</div></div>' for t, s, st, c in panels) + "</div>"
note2 = ("Space bar shown at 1&times; on the glass sidebar (Personal is the current Space; the last dot is the Automation Space). "
         "<b>No new indicators:</b> a sleeping Space is only dimmer, the Automation Space reuses the RAV-42 busy halo, and every word lives in the tooltip. "
         "Tooltip copy: &ldquo;&lt;Space&gt; &middot; Asleep &middot; Right-click to wake&rdquo;; Automation adds the memory number (&ldquo;0 MB&rdquo;) or the next step (&ldquo;unloads in 2 min&rdquo;).")
open(os.path.join(OUT, "space-states.html"), "w").write(
    page48("RAV-54 &middot; MOCKUP 2", "Space dots: asleep, and the Automation Space&rsquo;s quiet state", "", 1100, body2, note2))


# ---------------------------------------------------------------- mockup 3: Settings → Performance (RAV-51 frame)
def row(t, d, ctl, extra_cls=""):
    return f'<div class="r {extra_cls}"><div class="lbl"><span class="t">{t}</span><span class="d">{d}</span></div><div class="ctl">{ctl}</div></div>'


def pop(text):
    return f'<span class="pop">{text}{ic("chevron-down", 12)}</span>'


def act(text):
    return f'<span class="act" style="margin-left:10px">{text}</span>'


def sdot(c, dim=False):
    return f'<i class="dot" style="background:{c};display:inline-block;width:8px;height:8px;border-radius:4px;margin-right:8px;{"opacity:.45;" if dim else ""}"></i>'


spaces_card = (
    '<div class="grp"><div class="glabel">Spaces<span class="gr"><span style="font-size:11px;font-weight:400;letter-spacing:0;text-transform:none;color:var(--t3,rgba(160,168,192,.6))">Essentials keep their own setting</span></span></div><div class="card">'
    + row(sdot("#7AA2F7") + "Personal", "You are here &middot; 9 tabs &middot; 412 MB", pop("Use defaults"))
    + row(sdot("#9ECE6A") + "Work", "11 tabs &middot; 38 MB &middot; frozen", pop("Freeze") + act("Sleep"))
    + row(sdot("#E0AF68", True) + "Shopping", "Asleep since 14:02 &middot; 6 tabs &middot; 0 MB", pop("Unload after 30 minutes") + act("Wake"))
    + row("Spaces you&rsquo;re not in", "Tabs set to &ldquo;Unload after&rdquo; unload sooner there. Essentials, Freeze and Doze tabs are not affected.", pop("Unload after 1 hour"))
    + "</div></div>"
)

auto_card = (
    '<div class="grp"><div class="glabel">Automation Space<span class="gr"><span class="sbadge">' + sdot("#7AA2F7", True)
    + 'Asleep &middot; 0 MB &middot; last used 14:41</span></span></div><div class="card">'
    + row("When an assistant is done", "Its tabs freeze right away, then unload. Signed-in reads never keep anything running.", pop("Stay frozen 2 minutes, then unload"))
    + row("Wake-up time", "Signed-in reads: under 0.15 s, asleep or not. A tab the assistant returns to reloads in about 0.7 s.", '<span class="ro">measured</span>')
    + "</div></div>"
)

new_css = """
.r .lbl .t { display: flex; align-items: center; }
.sbadge { display: flex; align-items: center; font-size: 11px; font-weight: 400; color: var(--t3); letter-spacing: 0; }
.ro { font-size: 11px; color: var(--t3); }
.act { height: 24px; border-radius: 6px; box-shadow: inset 0 0 0 1px var(--stroke); padding: 0 10px; display: grid; place-items: center; font-size: 12px; color: var(--t2); }
.newtag { font-size: 10px; font-weight: 600; color: var(--accent); background: rgba(122,162,247,.12); padding: 1px 6px; border-radius: 4px; margin-left: 8px; letter-spacing: 0; }
"""

i0 = perf.index('<div class="pscroll">')
i1 = perf.index('<div class="grp"><div class="glabel">Tabs<')
head = perf[:i0]
pscroll_start = perf[i0:perf.index('<div class="grp"><div class="glabel">Overview')]
overview = perf[perf.index('<div class="grp"><div class="glabel">Overview'):perf.index('<div class="grp"><div class="glabel">Defaults')]
defaults = perf[perf.index('<div class="grp"><div class="glabel">Defaults'):i1]
tabs_rest = perf[i1:]
# Tabs table: keep header + Essentials, add a sleeping Space header with Wake, trim the rest.
tabs_start = tabs_rest[: tabs_rest.index('<div class="sph"><i class="dot"')]
tail = tabs_rest[tabs_rest.index('</div></div></div></div></div></div></div></div></div><div class="note">'):]
tabs_mid = (
    '<div class="sph"><i class="dot" style="background:#9ECE6A"></i>Work <span style="font-weight:400;margin-left:6px">&middot; Freeze &middot; 11 tabs &middot; 38 MB</span></div>'
    '<div class="sph"><i class="dot" style="background:#E0AF68;opacity:.45"></i>Shopping <span style="font-weight:400;margin-left:6px">&middot; Asleep &middot; 6 tabs &middot; 0 MB</span></div>'
    '<div class="sph"><i class="dot" style="background:#7AA2F7;opacity:.45"></i>Automation <span style="font-weight:400;margin-left:6px">&middot; Asleep &middot; 3 tabs &middot; 0 MB</span></div>'
)
tail = tail.replace(re.search(r'<div class="note">.*?</div>', tail, re.S).group(0),
    '<div class="note"><b>New on this page:</b> the <b>Spaces</b> card (a default level per Space, the Space&rsquo;s state, and Sleep / Wake) and the '
    '<b>Automation Space</b> card (only when automation is on). Both use the RAV-51 row, dropdown and ghost-button styles. In the Tabs table, '
    'Space headers gain the level and state; a sleeping Space&rsquo;s rows stay collapsed until you open it. Numbers are illustrative; the Automation '
    'wake-up times are the ones measured for RAV-54.</div>')
html3 = (head.replace("RAV-51 · MOCKUP 5", "RAV-54 · MOCKUP 3").replace("Settings → Performance (RAV-48) in the new layout", "Settings → Performance: Spaces and the Automation Space")
         .replace("Same content as rav-48/settings-performance.png; only the frame, tokens and cards change.", "Two new cards between Defaults and Tabs")
         .replace("</style>", new_css + "</style>", 1)
         + pscroll_start + overview + defaults + spaces_card + auto_card + tabs_start + tabs_mid + tail)
html3 = html3.replace('style="width:1600px;height:1000px"', 'style="width:1600px;height:1420px"')
open(os.path.join(OUT, "settings-performance.html"), "w").write(html3)
print("ok")
