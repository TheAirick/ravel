#!/usr/bin/env python3
"""RAV-62 mockup generator. Design tool only, not product code.

Writes static HTML sheets next to this folder (docs/design/rav-62/*.html). render.sh turns them
into 2x PNGs with a headless browser. Geometry and colours come from shell/qml/Theme.qml,
MiniMediaPlayer.qml and SpaceSwitcher.qml at default density (sidebar 308, pad 8, rows 34,
player 40 / 124, strip 28, dots 6 / active 16x6 in a 22 slot, slot spacing 4).
"""
import html
import os

OUT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# ---------------------------------------------------------------- icons (Lucide, ISC)
LUCIDE = {
    "x": '<path d="M18 6 6 18"/><path d="m6 6 12 12"/>',
    "play": '<path d="M6 4.8a1 1 0 0 1 1.5-.86l11.2 6.9a1.4 1.4 0 0 1 0 2.4L7.5 20.06A1 1 0 0 1 6 19.2z" fill="currentColor" stroke="none"/>',
    "pause": '<rect x="6" y="4.5" width="4" height="15" rx="1.2" fill="currentColor" stroke="none"/><rect x="14" y="4.5" width="4" height="15" rx="1.2" fill="currentColor" stroke="none"/>',
    "pip": '<path d="M21 9V6a2 2 0 0 0-2-2H4a2 2 0 0 0-2 2v10c0 1.1.9 2 2 2h4"/><rect width="10" height="7" x="12" y="13" rx="2"/>',
    "vol": '<path d="M11 4.702a.705.705 0 0 0-1.203-.498L6.413 7.587A1.4 1.4 0 0 1 5.416 8H3a1 1 0 0 0-1 1v6a1 1 0 0 0 1 1h2.416a1.4 1.4 0 0 1 .997.413l3.383 3.384A.705.705 0 0 0 11 19.298z"/><path d="M16 9a5 5 0 0 1 0 6"/><path d="M19.364 18.364a9 9 0 0 0 0-12.728"/>',
    "vollow": '<path d="M11 4.702a.705.705 0 0 0-1.203-.498L6.413 7.587A1.4 1.4 0 0 1 5.416 8H3a1 1 0 0 0-1 1v6a1 1 0 0 0 1 1h2.416a1.4 1.4 0 0 1 .997.413l3.383 3.384A.705.705 0 0 0 11 19.298z"/>',
    "bars": '<path d="M4 10v4"/><path d="M8 7v10"/><path d="M12 4v16"/><path d="M16 8v8"/><path d="M20 10v4"/>',
    "folder": '<path d="M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z"/>',
    "chev": '<path d="m9 18 6-6-6-6"/>',
    "chevd": '<path d="m6 9 6 6 6-6"/>',
    "check": '<path d="M20 6 9 17l-5-5"/>',
    "plus": '<path d="M5 12h14"/><path d="M12 5v14"/>',
}


def ic(name, size=16, cls=""):
    return (f'<svg class="ic {cls}" width="{size}" height="{size}" viewBox="0 0 24 24" fill="none" '
            f'stroke="currentColor" stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round">'
            f'{LUCIDE[name]}</svg>')


esc = html.escape

# ---------------------------------------------------------------- Spaces and media
SPACES = ["Personal", "Test", "Work", "Reading"]
ACCENT = {
    "dark": {"Personal": "#7AA2F7", "Test": "#BB9AF7", "Work": "#9ECE6A", "Reading": "#E0AF68"},
    "light": {"Personal": "#3D6FE0", "Test": "#8A5CD6", "Work": "#4E8A1E", "Reading": "#B7791F"},
}

MEDIA = {
    "video": dict(title="Ladybird engine deep dive: how LibWeb paints", artist="Web Engines Weekly",
                  space="Test", art="linear-gradient(135deg,#4b3a7a 0%,#1d2440 55%,#d0603f 100%)",
                  pos=842, dur=2290, video=True),
    "music": dict(title="Slow Tides", artist="Neon Coast", space="Personal",
                  art="radial-gradient(circle at 32% 30%,#ffd08a 0%,#f25c54 42%,#4a1942 100%)",
                  pos=96, dur=241, video=False),
}


def fmt(sec):
    sec = int(sec)
    h, m, s = sec // 3600, (sec % 3600) // 60, sec % 60
    return f"{h}:{m:02d}:{s:02d}" if h else f"{m}:{s:02d}"


# ---------------------------------------------------------------- CSS
CSS = r"""
* { box-sizing: border-box; margin: 0; padding: 0; }
html, body { background: #0a0b0f; }
body { display: inline-block; font-family: "Inter", sans-serif; font-feature-settings: "cv11" 1;
  -webkit-font-smoothing: antialiased; color: rgba(255,255,255,.92); font-size: 13px; padding: 28px 32px 30px; }
.ic { display: inline-block; flex: none; overflow: visible; }
.tnum { font-variant-numeric: tabular-nums; }
.sheethead { display: flex; align-items: baseline; gap: 12px; margin: 0 0 6px 2px; }
.sheethead .k { font-size: 11px; font-weight: 600; letter-spacing: .3px; color: #7AA2F7; }
.sheethead .t { font-size: 17px; font-weight: 600; }
.sheetsub { font-size: 12px; color: rgba(255,255,255,.55); margin: 0 0 20px 2px; max-width: 1380px; line-height: 1.5; }
.sheetsub b { color: rgba(255,255,255,.8); font-weight: 600; }
.band { font-size: 11px; font-weight: 600; letter-spacing: .4px; color: rgba(255,255,255,.45);
  text-transform: uppercase; margin: 8px 0 10px 2px; }
.grid { display: grid; grid-template-columns: repeat(3, 448px); gap: 22px 28px; margin-bottom: 26px; }
.grid.g4 { grid-template-columns: repeat(4, 448px); }
.panel .cap { margin: 0 0 8px 2px; font-size: 13px; font-weight: 600; color: rgba(255,255,255,.92); }
.panel .cap span { font-weight: 400; color: rgba(255,255,255,.5); margin-left: 6px; font-size: 12px; }
.panel .note { margin: 9px 2px 0; font-size: 11.5px; line-height: 1.5; color: rgba(255,255,255,.55); }
.panel .note b { color: rgba(255,255,255,.8); font-weight: 600; }
.motion { font-size: 11.5px; line-height: 1.6; color: rgba(255,255,255,.55); max-width: 1400px; margin-top: 4px;
  border-top: 1px solid rgba(255,255,255,.08); padding-top: 12px; }
.motion b { color: rgba(255,255,255,.82); font-weight: 600; }
.motion code { font-family: "JetBrains Mono","DejaVu Sans Mono",monospace; font-size: 10.5px; color: #9ECE6A; }

/* ---- theme variables ---- */
.t-dark { --ink: 255,255,255; --glass: rgba(30,29,34,.78); --canvas: #111318; --canvasRim: rgba(255,255,255,.07);
  --card: rgba(255,255,255,.095); --cardLo: rgba(255,255,255,.065); --stroke: rgba(255,255,255,.13); --strokeHover: rgba(255,255,255,.16);
  --fillMuted: rgba(255,255,255,.09); --fillRowHover: rgba(255,255,255,.088); --fillBtn: rgba(255,255,255,.08);
  --tabActiveFill: rgba(255,255,255,.12); --tabActiveBorder: rgba(255,255,255,.22);
  --t1: rgba(255,255,255,.92); --tA: rgba(255,255,255,.95); --tRow: rgba(255,255,255,.86); --t2: rgba(255,255,255,.62);
  --t3: rgba(255,255,255,.42); --icon1: rgba(255,255,255,.78); --icon2: rgba(255,255,255,.58); --icon3: rgba(255,255,255,.45);
  --dot: rgba(255,255,255,.35); --popover: rgba(38,38,39,.985); --popStroke: rgba(255,255,255,.12);
  --wall: radial-gradient(520px 380px at 10% 8%, #23324a 0%, transparent 62%), radial-gradient(460px 420px at 40% 100%, #2c2238 0%, transparent 60%), linear-gradient(160deg,#161a24,#0d0f15);
  color: rgba(255,255,255,.92); }
.t-light { --ink: 0,0,0; --glass: rgba(243,242,245,.80); --canvas: #FFFFFF; --canvasRim: rgba(0,0,0,.08);
  --card: rgba(0,0,0,.065); --cardLo: rgba(0,0,0,.045); --stroke: rgba(0,0,0,.13); --strokeHover: rgba(0,0,0,.16);
  --fillMuted: rgba(0,0,0,.09); --fillRowHover: rgba(0,0,0,.065); --fillBtn: rgba(0,0,0,.08);
  --tabActiveFill: rgba(255,255,255,.84); --tabActiveBorder: rgba(0,0,0,.12);
  --t1: rgba(0,0,0,.88); --tA: rgba(0,0,0,.94); --tRow: rgba(0,0,0,.82); --t2: rgba(0,0,0,.60);
  --t3: rgba(0,0,0,.42); --icon1: rgba(0,0,0,.78); --icon2: rgba(0,0,0,.58); --icon3: rgba(0,0,0,.45);
  --dot: rgba(0,0,0,.35); --popover: rgba(251,251,252,.99); --popStroke: rgba(0,0,0,.12);
  --wall: radial-gradient(520px 380px at 10% 8%, #c9d7f2 0%, transparent 62%), radial-gradient(460px 420px at 40% 100%, #ead7ec 0%, transparent 60%), linear-gradient(160deg,#e9ecf3,#dfe3ec);
  color: rgba(0,0,0,.88); }

/* ---- window: wallpaper + glass sidebar + canvas slice ---- */
.win { position: relative; width: 448px; height: 400px; overflow: hidden; border-radius: 12px; background: var(--wall);
  box-shadow: 0 0 0 1px rgba(255,255,255,.06), 0 24px 60px rgba(0,0,0,.5); }
.sb { position: absolute; left: 0; top: 0; bottom: 0; width: 308px; background: var(--glass); backdrop-filter: blur(28px) saturate(1.15);
  display: flex; flex-direction: column; padding: 8px; }
.cv { position: absolute; left: 316px; top: 8px; right: 8px; bottom: 8px; border-radius: 10px; background: var(--canvas);
  box-shadow: inset 0 0 0 1px var(--canvasRim); overflow: hidden; }
.cv .bar { height: 9px; border-radius: 5px; background: rgba(var(--ink),.06); margin: 0 0 11px; }
.cv .pg { position: absolute; inset: 0; padding: 30px 16px; }
.cv .hero { height: 70px; border-radius: 8px; background: rgba(var(--ink),.05); margin: 16px 0; }

/* sidebar list context (top, fades out) */
.ctx { flex: 1; min-height: 0; overflow: hidden; display: flex; flex-direction: column; justify-content: flex-end; gap: 3px;
  -webkit-mask-image: linear-gradient(180deg, transparent 0, #000 46px); }
.row { height: 34px; border-radius: 8px; display: flex; align-items: center; padding-left: 9px; gap: 7px; color: var(--tRow);
  font-weight: 500; white-space: nowrap; overflow: hidden; flex: none; }
.row .ttl { flex: 1; overflow: hidden; -webkit-mask-image: linear-gradient(90deg,#000 calc(100% - 24px),transparent); }
.row.active { background: var(--tabActiveFill); box-shadow: inset 0 0 0 1px var(--tabActiveBorder); color: var(--tA); }
.row.folder { font-weight: 600; color: var(--t1); }
.row.dim .ttl { color: var(--t2); } .row.dim .fav { opacity: .55; }
.fav { width: 16px; height: 16px; border-radius: 4px; display: inline-grid; place-items: center; font-size: 10px; font-weight: 700;
  color: #fff; flex: none; }

/* bottom block: tray + strip */
.bottom { position: relative; margin-top: 6px; flex: none; }
.tray { display: flex; flex-direction: column; gap: 5px; position: relative; }
.strip { height: 28px; margin-top: 6px; position: relative; }
.dot { position: absolute; top: 11px; height: 6px; border-radius: 3px; background: var(--dot); }
.dot.on { background: var(--sa); }
.dot.lit { top: 10px; height: 8px; border-radius: 4px; background: var(--sa);
  box-shadow: 0 0 0 3px color-mix(in srgb, var(--sa) 20%, transparent), 0 0 12px color-mix(in srgb, var(--sa) 55%, transparent); }
.dot.hov { background: rgba(var(--ink),.60); }

/* ---- the player card (MiniMediaPlayer.qml) ---- */
.card { position: relative; border-radius: 12px; background: var(--card); box-shadow: inset 0 0 0 1px var(--stroke); flex: none; }
.card.exp { box-shadow: inset 0 0 0 1px var(--strokeHover); }
.hdr { height: 40px; display: flex; align-items: center; padding: 0 8px 0 6px; gap: 8px; }
.card.exp .hdr { height: 42px; }
.art { width: 28px; height: 28px; border-radius: 6px; flex: none; position: relative;
  box-shadow: inset 0 0 0 1px rgba(var(--ink),.14); }
.art.sm { width: 22px; height: 22px; border-radius: 5px; }
.dim .art, .dim .chipart { opacity: .55; filter: saturate(.7); }
.dim .title { color: var(--t2) !important; }
.tt { flex: 1; min-width: 0; display: flex; flex-direction: column; gap: 1px; }
.title { font-size: 12px; font-weight: 600; color: var(--tA); white-space: nowrap; overflow: hidden; line-height: 16px;
  -webkit-mask-image: linear-gradient(90deg,#000 calc(100% - 20px),transparent); }
.artist { font-size: 11px; color: var(--t2); white-space: nowrap; overflow: hidden; line-height: 14px; display: flex; align-items: center; gap: 5px;
  -webkit-mask-image: linear-gradient(90deg,#000 calc(100% - 18px),transparent); }
.artist i { width: 6px; height: 6px; border-radius: 3px; background: var(--sa); flex: none; }
.artist .sp { color: var(--t1); font-weight: 500; }
.time { font-size: 11px; font-weight: 500; color: var(--t2); font-variant-numeric: tabular-nums; flex: none; }
.xbtn { width: 24px; height: 24px; border-radius: 6px; display: grid; place-items: center; color: var(--icon2); flex: none; }
.seek { height: 20px; margin: 0 8px; display: flex; align-items: center; gap: 6px; }
.seek .tm { font-size: 10px; font-weight: 500; color: var(--t2); font-variant-numeric: tabular-nums; min-width: 28px; }
.seek .tm.r { text-align: right; }
.track { flex: 1; height: 4px; border-radius: 2px; background: rgba(var(--ink),.18); position: relative; }
.track i { position: absolute; left: 0; top: 0; bottom: 0; border-radius: 2px; background: rgba(var(--ink),.78); }
.track b { position: absolute; top: 50%; width: 6px; height: 6px; margin: -3px 0 0 -3px; border-radius: 3px; background: var(--tA); }
.ctl { height: 32px; margin: 0 8px; position: relative; display: flex; align-items: center; justify-content: center; gap: 10px; }
.ctl .b { width: 26px; height: 26px; border-radius: 6px; display: grid; place-items: center; color: var(--icon1);
  font-size: 10px; font-weight: 600; font-variant-numeric: tabular-nums; }
.ctl .pp { width: 28px; height: 28px; border-radius: 14px; display: grid; place-items: center; color: var(--tA); }
.ctl .l { position: absolute; left: 0; top: 3px; } .ctl .r { position: absolute; right: 0; top: 3px; color: var(--icon2); }
.ctl .r.on { background: color-mix(in srgb, var(--wa) 24%, transparent); box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--wa) 55%, transparent); color: var(--wa); }
.volr { height: 24px; margin: 0 10px; display: flex; align-items: center; gap: 8px; color: var(--icon3); }
.volr .track { height: 5px; } .volr .track i { background: rgba(var(--ink),.76); }

/* Option A: Space chip */
.schip { height: 18px; border-radius: 9px; padding: 0 7px 0 6px; display: inline-flex; align-items: center; gap: 5px; flex: none;
  background: rgba(var(--ink),.08); font-size: 10.5px; font-weight: 600; color: var(--t1); }
.schip i { width: 6px; height: 6px; border-radius: 3px; background: var(--sa); }
.rowwrap { display: flex; gap: 8px; align-items: flex-end; }
.rowwrap .card { flex: 1; min-width: 0; }
.mchip { width: 40px; height: 40px; border-radius: 20px; background: var(--card); box-shadow: inset 0 0 0 1px var(--stroke);
  display: grid; place-items: center; position: relative; flex: none; }
.mchip .chipart { width: 28px; height: 28px; border-radius: 14px; }
.mchip .bd { position: absolute; right: 3px; bottom: 3px; width: 10px; height: 10px; border-radius: 5px; background: var(--sa);
  box-shadow: 0 0 0 2px var(--glassSolid, rgba(30,29,34,1)); }
.t-light .mchip .bd { box-shadow: 0 0 0 2px #EEEDF1; }
.chiprow { display: flex; gap: 8px; justify-content: flex-end; }

/* Option B: droplet + thread */
.drop { position: absolute; width: 8px; height: 8px; background: var(--sa); border-radius: 50% 50% 50% 0;
  transform: rotate(-45deg); opacity: .92; }
.edge { position: absolute; height: 1px; background: linear-gradient(90deg, transparent, color-mix(in srgb, var(--sa) 85%, transparent), transparent); }
.thread { position: absolute; width: 2px; border-radius: 1px;
  background: linear-gradient(180deg, color-mix(in srgb, var(--sa) 95%, transparent), var(--sa));
  box-shadow: 0 0 6px 1px color-mix(in srgb, var(--sa) 50%, transparent); }
.neck { position: absolute; width: 22px; height: 8px; border-radius: 50%;
  background: radial-gradient(ellipse at 50% 0%, color-mix(in srgb, var(--sa) 55%, transparent), transparent 70%); }
.peek { height: 4px; margin: 0 9px -5px; border-radius: 6px 6px 0 0; background: var(--cardLo);
  box-shadow: inset 0 1px 0 0 var(--stroke), inset 1px 0 0 0 var(--stroke), inset -1px 0 0 0 var(--stroke); flex: none; }
.peek.p2 { margin: 0 18px -5px; opacity: .7; }
.srow { height: 34px; border-radius: 10px; background: var(--cardLo); box-shadow: inset 0 0 0 1px var(--stroke); display: flex;
  align-items: center; gap: 8px; padding: 0 8px 0 6px; flex: none; position: relative; }
.srow.hov { background: var(--card); box-shadow: inset 0 0 0 1px var(--strokeHover); }
.srow .tt { gap: 0; }
.srow .title { font-size: 11.5px; font-weight: 500; line-height: 14px; color: var(--t1); }
.srow .sub { font-size: 10px; color: var(--t3); line-height: 12px; display: flex; align-items: center; gap: 4px; }
.srow .sub i { width: 5px; height: 5px; border-radius: 3px; background: var(--sa); }
.srow .st { color: var(--icon3); }

/* Option C: stripe + count */
.stripe { position: absolute; left: 0; top: 9px; bottom: 9px; width: 3px; border-radius: 0 2px 2px 0; background: var(--sa); }
.card.exp .stripe { top: 12px; bottom: auto; height: 18px; }
.count { height: 18px; min-width: 22px; border-radius: 9px; padding: 0 6px; display: inline-grid; place-items: center; flex: none;
  background: rgba(var(--ink),.08); font-size: 10.5px; font-weight: 600; color: var(--t2); font-variant-numeric: tabular-nums; }
.cname { font-size: 10.5px; font-weight: 600; color: var(--t2); display: inline-flex; align-items: center; gap: 4px; flex: none; }
.cname i { width: 6px; height: 6px; border-radius: 3px; background: var(--sa); }

/* PiP window over the canvas */
.pipw { position: absolute; right: 10px; bottom: 12px; width: 100px; height: 58px; border-radius: 9px;
  box-shadow: 0 0 0 1px rgba(255,255,255,.14), 0 10px 30px rgba(0,0,0,.45); overflow: hidden; }

/* settings sheet */
.sframe { width: 640px; border-radius: 12px; padding: 22px 24px 24px; background: var(--canvas); box-shadow: 0 0 0 1px rgba(255,255,255,.06), 0 24px 60px rgba(0,0,0,.5); position: relative; }
.sframe h2 { font-size: 15px; font-weight: 600; color: var(--t1); margin: 0 0 4px; }
.sframe .lead { font-size: 12px; color: var(--t2); margin-bottom: 16px; }
.glabel { font-size: 12px; font-weight: 600; color: var(--t2); margin: 0 0 6px 2px; }
.scard { border-radius: 12px; background: rgba(var(--ink),.045); box-shadow: inset 0 0 0 1px rgba(var(--ink),.07); }
.t-light .scard { background: rgba(0,0,0,.03); box-shadow: inset 0 0 0 1px rgba(0,0,0,.08); }
.srw { min-height: 44px; display: flex; align-items: center; gap: 12px; padding: 10px 14px; border-top: 1px solid rgba(var(--ink),.07); }
.srw:first-child { border-top: 0; }
.srw.child { padding-left: 34px; }
.srw .tx { flex: 1; }
.srw .h { font-size: 13px; font-weight: 500; color: var(--t1); }
.srw .d { font-size: 12px; color: var(--t2); margin-top: 2px; line-height: 1.4; }
.srw.new .h::after { content: "NEW"; margin-left: 8px; font-size: 9.5px; font-weight: 700; letter-spacing: .4px; color: var(--wa);
  background: color-mix(in srgb, var(--wa) 16%, transparent); padding: 2px 5px; border-radius: 4px; vertical-align: 1px; }
.tog { width: 36px; height: 20px; border-radius: 10px; background: var(--wa); position: relative; flex: none; }
.tog::after { content: ""; position: absolute; right: 2px; top: 2px; width: 16px; height: 16px; border-radius: 8px; background: #fff; }
.dd { height: 26px; border-radius: 7px; padding: 0 8px 0 10px; display: inline-flex; align-items: center; gap: 6px; flex: none;
  background: rgba(var(--ink),.08); box-shadow: inset 0 0 0 1px rgba(var(--ink),.09); font-size: 12px; font-weight: 500; color: var(--t1); }
.dd .ic { color: var(--icon2); }
.menu { position: absolute; background: var(--popover); backdrop-filter: blur(24px) saturate(1.2); border-radius: 10px; padding: 4px; width: 296px; z-index: 5;
  box-shadow: inset 0 0 0 1px var(--popStroke), 0 8px 30px rgba(0,0,0,.45); }
.mi { border-radius: 6px; padding: 7px 10px 7px 30px; position: relative; }
.mi.sel { background: rgba(var(--ink),.07); }
.mi .ic { position: absolute; left: 9px; top: 9px; color: var(--wa); }
.mi .h { font-size: 12px; font-weight: 500; color: var(--t1); }
.mi .d { font-size: 11px; color: var(--t3); margin-top: 1px; }
"""

# ---------------------------------------------------------------- building blocks
CONTENT_W = 292  # sidebar 308 - 2 * padX 8


def dot_layout(active):
    """Centres of the Space dots inside the 292 px strip (SpaceSwitcher.qml)."""
    widths = [22 if s == active else 14 for s in SPACES]
    total = sum(widths) + 4 * (len(widths) - 1)
    x = (CONTENT_W - total) / 2
    centres = {}
    for s, w in zip(SPACES, widths):
        centres[s] = x + w / 2
        x += w + 4
    return centres


def strip(theme, active, lit=None, hov=None):
    c = dot_layout(active)
    out = ['<div class="strip">']
    for s in SPACES:
        acc = ACCENT[theme][s]
        if s == active:
            out.append(f'<div class="dot on" style="--sa:{acc};left:{c[s]-8}px;width:16px"></div>')
        elif s == lit:
            out.append(f'<div class="dot lit" style="--sa:{acc};left:{c[s]-4}px;width:8px"></div>')
        else:
            cls = "dot hov" if s == hov else "dot"
            out.append(f'<div class="{cls}" style="left:{c[s]-3}px;width:6px"></div>')
    out.append("</div>")
    return "".join(out)


def ctx_rows(n=9):
    rows = [
        ('<span class="fav" style="background:#5b6b8c">L</span>', "Ladybird engine status · LibWeb", ""),
        ('<span class="fav" style="background:#e0a33a">K</span>', "cgroup memory.reclaim - Kagi Search", ""),
        ('<span class="fav" style="background:#2f9e8f">H</span>', "Hyprland wiki — Window rules", "active"),
        ('<span class="fav" style="background:#24292f">G</span>', "TheAirick/ravel: Composed for Linux", ""),
        ('<span class="fav" style="background:#d4493f">▶</span>', "Neon Coast — Slow Tides (live session)", ""),
        ('<span class="fav" style="background:#7a5cc4">N</span>', "NullBee · ravel", "dim"),
        ('<span class="fav" style="background:#3c7bd9">A</span>', "Arch Linux - News", ""),
        ('<span class="fav" style="background:#c0563d">R</span>', "r/unixporn — weekly ricing thread", ""),
        ('<span class="fav" style="background:#556">W</span>', "Wayland protocols explorer", ""),
    ]
    out = ['<div class="ctx">']
    for fav, t, cls in rows[:n]:
        out.append(f'<div class="row {cls}">{fav}<span class="ttl">{esc(t)}</span></div>')
    out.append("</div>")
    return "".join(out)


def artist_line(m, theme, show_space):
    if not show_space:
        return f'<div class="artist">{esc(m["artist"])}</div>'
    acc = ACCENT[theme][m["space"]]
    return (f'<div class="artist" style="--sa:{acc}"><i></i><span class="sp">{esc(m["space"])}</span>'
            f'<span>·</span><span>{esc(m["artist"])}</span></div>')


def card(m, theme, *, expanded=False, dim=False, playing=True, pip=False, trailing=None,
         header_extra="", stripe=False, show_space_line=False, wa=None):
    acc = ACCENT[theme][m["space"]]
    wa = wa or ACCENT[theme]["Personal"]
    cls = "card" + (" exp" if expanded else "") + (" dim" if dim else "")
    left = max(0, m["dur"] - m["pos"])
    out = [f'<div class="{cls}" style="--sa:{acc};--wa:{wa}">']
    if stripe:
        out.append('<div class="stripe"></div>')
    out.append('<div class="hdr">')
    out.append(f'<div class="art" style="background:{m["art"]}"></div>')
    out.append('<div class="tt">')
    out.append(f'<div class="title">{esc(m["title"])}</div>')
    if expanded:
        out.append(artist_line(m, theme, show_space_line))
    out.append("</div>")
    if not expanded:
        if trailing is not None:
            out.append(trailing)
        else:
            out.append(f'<div class="time">-{fmt(left)}</div>')
    else:
        out.append(header_extra)
        out.append(f'<div class="xbtn">{ic("x", 16)}</div>')
    out.append("</div>")
    if expanded:
        frac = m["pos"] / m["dur"] * 100
        out.append(f'<div class="seek"><span class="tm">{fmt(m["pos"])}</span><div class="track">'
                   f'<i style="width:{frac:.1f}%"></i><b style="left:{frac:.1f}%"></b></div>'
                   f'<span class="tm r">{fmt(m["dur"])}</span></div>')
        pp = ic("pause" if playing else "play", 16)
        pipcls = "b r on" if pip else "b r"
        out.append(f'<div class="ctl"><div class="b l">{ic("vol", 16)}</div><div class="b">-15</div>'
                   f'<div class="pp">{pp}</div><div class="b">+15</div><div class="{pipcls}">{ic("pip", 16)}</div></div>')
        out.append(f'<div class="volr">{ic("vollow", 16)}<div class="track"><i style="width:72%"></i></div>{ic("vol", 16)}</div>')
    out.append("</div>")
    return "".join(out)


def srow(m, theme, *, hov=False, playing=True, dim=False):
    acc = ACCENT[theme][m["space"]]
    state = "Playing" if playing else "Paused"
    glyph = ic("bars" if playing else "pause", 14)
    cls = "srow" + (" hov" if hov else "") + (" dim" if dim else "")
    return (f'<div class="{cls}" style="--sa:{acc}"><div class="art sm" style="background:{m["art"]}"></div>'
            f'<div class="tt"><div class="title">{esc(m["title"])}</div>'
            f'<div class="sub"><i></i>{esc(m["space"])} · {state}</div></div><span class="st">{glyph}</span></div>')


def canvas(pip_media=None):
    out = ['<div class="cv"><div class="pg"><div class="bar" style="width:70%"></div><div class="bar" style="width:46%"></div>'
           '<div class="hero"></div><div class="bar"></div><div class="bar" style="width:82%"></div><div class="bar" style="width:60%"></div></div>']
    if pip_media:
        out.append(f'<div class="pipw" style="background:{pip_media["art"]}"></div>')
    out.append("</div>")
    return "".join(out)


def window(theme, tray_html, strip_html, overlay_html="", pip_media=None, ctx=9):
    return (f'<div class="win t-{theme}">' + f'<div class="sb">{ctx_rows(ctx)}'
            + f'<div class="bottom"><div class="tray">{tray_html}</div>{strip_html}{overlay_html}</div></div>'
            + canvas(pip_media) + "</div>")


def panel(title, sub, body, note):
    return (f'<div class="panel"><div class="cap">{esc(title)}<span>{esc(sub)}</span></div>{body}'
            f'<div class="note">{note}</div></div>')


# ---- option B overlays (positions are inside .bottom: strip is the last 28 px, card bottom sits 34 px up)
def droplet(theme, space, active):
    x = dot_layout(active)[space]
    acc = ACCENT[theme][space]
    return (f'<div class="edge" style="--sa:{acc};left:{x-14}px;width:28px;bottom:34px"></div>'
            f'<div class="drop" style="--sa:{acc};left:{x-4}px;bottom:{34-9}px"></div>')


def thread(theme, space, active):
    x = dot_layout(active)[space]
    acc = ACCENT[theme][space]
    return (f'<div class="neck" style="--sa:{acc};left:{x-11}px;bottom:{34-8}px"></div>'
            f'<div class="edge" style="--sa:{acc};left:{x-18}px;width:36px;bottom:34px"></div>'
            f'<div class="thread" style="--sa:{acc};left:{x-1}px;bottom:14px;height:20px"></div>')


# ---------------------------------------------------------------- the three options
V, M = MEDIA["video"], MEDIA["music"]


def option_a(theme):
    wa = ACCENT[theme]["Personal"]
    chip = lambda m: f'<span class="schip" style="--sa:{ACCENT[theme][m["space"]]}"><i></i>{esc(m["space"])}</span>'
    time = lambda m: f'<div class="time">-{fmt(m["dur"]-m["pos"])}</div>'
    mchip = lambda m: (f'<div class="mchip" style="--sa:{ACCENT[theme][m["space"]]}"><div class="chipart" style="background:{m["art"]}"></div>'
                       f'<div class="bd"></div></div>')
    P = []
    P.append(panel("1 · Rest", "in Personal, a video plays in Test",
        window(theme, card(V, theme, trailing=chip(V) + time(V)), strip(theme, "Personal")),
        "The chip names the Space the media lives in. It only appears when that isn't the Space you're in. <b>Click it</b> to go there."))
    P.append(panel("2 · Hover", "the player opens",
        window(theme, card(V, theme, expanded=True, header_extra=chip(V), wa=wa), strip(theme, "Personal")),
        "Same Ardia layout as today. The chip moves into the header, beside the <b>×</b>."))
    P.append(panel("3 · Two at once", "music in Personal, video in Test",
        window(theme, f'<div class="rowwrap">{card(M, theme)}{mchip(V)}</div>', strip(theme, "Personal")),
        "Ardia's round chips: every other media item is a 40 px chip with a Space dot. Two chips fit, then <b>+N</b>. Click a chip to swap it in."))
    P.append(panel("4 · Two at once, hover", "",
        window(theme, f'<div class="chiprow">{mchip(V)}</div>' + card(M, theme, expanded=True, wa=wa), strip(theme, "Personal")),
        "The card needs the full width when it opens, so the chips move up into a row above it."))
    P.append(panel("5 · Sleeping", "Erik's case: a Test video, asleep for an hour",
        window(theme, card(V, theme, dim=True, trailing=chip(V) + time(V)), strip(theme, "Personal")),
        "Everything shows, so a sleeping video from Test still sits in Personal, now <b>labelled</b> and dimmed (no sleep marker). It stays until you dismiss it."))
    P.append(panel("6 · Picture-in-Picture", "video popped out, you stay in Personal",
        window(theme, card(V, theme, expanded=True, pip=True, header_extra=chip(V), wa=wa), strip(theme, "Personal"), pip_media=V),
        "The PiP button is lit in the Space's accent while the video is popped out. The chip still tells you where it lives."))
    return P


def option_b(theme):
    wa = ACCENT[theme]["Personal"]
    P = []
    P.append(panel("1 · Rest", "in Personal, a video plays in Test",
        window(theme, card(V, theme), strip(theme, "Personal"), droplet(theme, "Test", "Personal")),
        "A small <b>droplet</b> hangs from the card right above Test's dot. Only when the media is from another Space. The strip itself doesn't change."))
    P.append(panel("2 · Hover", "the droplet runs down to the dot",
        window(theme, card(V, theme, expanded=True, show_space_line=True, wa=wa), strip(theme, "Personal", lit="Test"), thread(theme, "Test", "Personal")),
        "On hover the droplet becomes a soft <b>thread</b> into Test's dot, which lights in Test's colour. The second line now names the Space."))
    P.append(panel("3 · Two at once", "music in Personal, video in Test",
        window(theme, '<div class="peek"></div>' + card(M, theme), strip(theme, "Personal")),
        "Music in this Space comes first. A <b>thin card edge</b> above it says there's one more. No droplet: the music is home."))
    P.append(panel("4 · Two at once, hover", "pointing at the Test row",
        window(theme, srow(V, theme, hov=True) + card(M, theme, expanded=True, wa=wa), strip(theme, "Personal", lit="Test"), thread(theme, "Test", "Personal")),
        "Hover opens a compact row per other item (34 px, up to 3, then <b>N more</b>). The thread follows whichever row you point at. Click a row to swap it in."))
    P.append(panel("5 · Sleeping", "back in Test after an hour",
        window(theme, card(V, theme, expanded=True, dim=True, playing=False, show_space_line=False, wa=ACCENT[theme]["Test"]), strip(theme, "Test")),
        "It waited <b>in its own Space</b>. Dimmed (no sleep marker), with your spot saved. Play wakes the tab and carries on from 14:02. In Personal it didn't show, because you'd paused it before you left."))
    P.append(panel("6 · Picture-in-Picture", "video popped out, you stay in Personal",
        window(theme, card(V, theme, expanded=True, pip=True, show_space_line=True, wa=wa), strip(theme, "Personal", lit="Test"), thread(theme, "Test", "Personal"), pip_media=V),
        "PiP is lit. The thread still says where the video lives. PiP keeps playing even with <b>Pause</b> chosen for Space switches."))
    return P


def option_c(theme):
    wa = ACCENT[theme]["Personal"]
    cname = lambda m: f'<span class="cname" style="--sa:{ACCENT[theme][m["space"]]}"><i></i>{esc(m["space"])}</span>'
    time = lambda m: f'<div class="time">-{fmt(m["dur"]-m["pos"])}</div>'
    P = []
    P.append(panel("1 · Rest", "in Personal, a video plays in Test",
        window(theme, card(V, theme, stripe=True), strip(theme, "Personal")),
        "Every card carries its Space's colour as a <b>stripe</b> on the left edge, including media from the Space you're in."))
    P.append(panel("2 · Hover", "",
        window(theme, card(V, theme, expanded=True, stripe=True, show_space_line=True, wa=wa), strip(theme, "Personal")),
        "The open card names the Space on its second line."))
    P.append(panel("3 · Two at once", "newest on top",
        window(theme, '<div class="peek"></div>' + card(V, theme, stripe=True, trailing='<span class="count">2</span>' + time(V)), strip(theme, "Personal")),
        "Zen-style: the newest media is the front card, older ones peek out behind it. A <b>count</b> says how many."))
    P.append(panel("4 · Two at once, hover", "the stack fans out",
        window(theme, card(M, theme, stripe=True, trailing=cname(M)) + card(V, theme, expanded=True, stripe=True, show_space_line=True, wa=wa), strip(theme, "Personal")),
        "Hover fans the stack into full cards, each showing its Space. The front card opens; hover another card to open that one instead."))
    P.append(panel("5 · Sleeping", "Erik's case, stack fanned out",
        window(theme, card(V, theme, stripe=True, dim=True, trailing=cname(V)) + card(M, theme, stripe=True, trailing=cname(M)), strip(theme, "Personal")),
        "A sleeping video drops to the back of the stack, dimmed (no sleep marker), and <b>clears itself after an hour</b> by default. At rest only the count shows it."))
    P.append(panel("6 · Picture-in-Picture", "",
        window(theme, card(V, theme, expanded=True, pip=True, stripe=True, show_space_line=True, wa=wa), strip(theme, "Personal"), pip_media=V),
        "PiP lit, stripe and Space name as usual."))
    return P


MOTION = {
    "a": """<b>Motion (Motion.qml tokens).</b> Card open/close unchanged: height 40→124 over <code>Motion.ms(220)</code> <code>emilEaseOut</code>, back over <code>Motion.ms(180)</code> <code>easeInOutCurve</code>, rows fade <code>Motion.ms(150)</code>.
Chip arrives with a fade <code>Motion.rowFadeIn</code> (140) and width grow <code>Motion.rowGrow</code> (180, <code>snappyCurve</code>); it leaves on <code>Motion.rowFadeOut</code>.
Round chips: hover lifts the fill (<code>Motion.hoverIn</code>/<code>hoverOut</code>); press uses <code>pressScaleControl</code> 0.97 with <code>springPress</code>. Swapping chip ↔ card cross-fades over <code>Motion.ms(160)</code> (Ardia SWITCH_MS 160).
On hover the chips move up into the row above with <code>Motion.listMove</code> (220, <code>snappyCurve</code>). Reduced motion: fades only (<code>fade()</code>, ≤150 ms).""",
    "b": """<b>Motion (Motion.qml tokens).</b> Card open/close unchanged (<code>Motion.ms(220)</code> <code>emilEaseOut</code> / <code>Motion.ms(180)</code> <code>easeInOutCurve</code>).
<b>Droplet</b> appears when other-Space media becomes the player: scale 0.4→1 on <code>Motion.springPop</code> + <code>springPopCurve</code>, opacity <code>Motion.rowFadeIn</code>; leaves on <code>Motion.rowFadeOut</code>.
<b>Thread</b> on hover, after the card starts opening: wait <code>Motion.rowFadeDelay</code> (50), then the line grows down from the droplet over <code>Motion.base</code> (200, <code>snappyCurve</code>). The dot lights as the line arrives: width 6→8 and colour ink→Space accent over <code>Motion.quick</code> (140), halo fades in on <code>Motion.fade(140)</code>.
On leave the thread fades up and out over <code>Motion.hoverOut</code> (200, <code>leaveCurve</code>) and the dot goes back over <code>Motion.quick</code>. Moving between rows slides the thread sideways over <code>Motion.hoverGlide</code> (95, <code>emilEaseOut</code>), the same glide as the tab hover pill.
<b>Rows</b> (several media) grow in with <code>Motion.rowGrow</code> (180) + <code>Motion.staggerStep</code> 14 ms per row, max <code>staggerMax</code> 84, fade <code>rowFadeIn</code> after <code>rowFadeDelay</code>; fold away on <code>Motion.rowFold</code> (200). The card-edge peek slides 4 px on <code>Motion.quick</code>. Swapping a row into the card cross-fades over <code>Motion.ms(160)</code>.
<b>Sleeping</b>: artwork opacity 1→0.55 on <code>Motion.fade(240)</code> (<code>loadingFade</code> length) so it never blinks. Reduced motion: no growth or scale; droplet, thread and rows fade in place (≤150 ms). Off: instant.""",
    "c": """<b>Motion (Motion.qml tokens).</b> At rest the back cards peek 4 px. Hover fans them upward: each card's y on <code>Motion.listMove</code> (220, <code>snappyCurve</code>) with <code>Motion.staggerStep</code> 14 ms between cards; the front card opens with the usual <code>Motion.ms(220)</code> <code>emilEaseOut</code>.
Moving to another card closes one and opens the next over the same timings; the stack folds back on <code>Motion.rowFold</code> (200) after the 160 ms collapse delay. New media arriving on top: drops in from y −8 on <code>Motion.springPop</code>, the count changes with <code>Motion.meterSwap</code> (90).
Stripe colour change (a tab moved Space) <code>Motion.quick</code>. Reduced motion: no fanning movement; cards fade between stacked and listed (≤150 ms).""",
}


SHEET_TEXT = {
    "a": ("RAV-62 · OPTION A", "Follow me, with a Space chip",
          "Like Arc: <b>everything shows in every Space</b>, playing, paused or asleep. A small chip with the Space's colour and name sits on the player whenever the media isn't from the Space you're in. Several media: Ardia's round chips beside the player. One setting: <b>Show media from other Spaces</b> (on)."),
    "b": ("RAV-62 · OPTION B (RECOMMENDED)", "A thread to the Space's dot",
          "Erik's droplet idea, made quiet. <b>Playing media follows you; paused media stays home.</b> When the player shows media from another Space, a small droplet hangs over that Space's dot; on hover it runs down into the dot and lights it. Several media: a thin card edge at rest, compact rows on hover (C's fan, made smaller). Sleeping media waits in its own Space so you can pick up where you left off."),
    "c": ("RAV-62 · OPTION C", "A Zen-style stack",
          "<b>Every media item is a card in one stack</b>, newest in front, with a count. Hover fans the stack out and each card shows its Space with a colour stripe and name. Sleeping media falls to the back and clears itself after an hour."),
}


def sheet(key, builder, cols=3):
    head, title, sub = SHEET_TEXT[key]
    parts = [f'<div class="sheethead"><span class="k">{head}</span><span class="t">{esc(title)}</span></div>',
             f'<div class="sheetsub">{sub}</div>']
    for theme in ("dark", "light"):
        P = builder(theme)
        parts.append(f'<div class="band">{theme} · default density · sidebar 308 px · 1×</div>')
        parts.append(f'<div class="grid">{"".join(P[:3])}</div><div class="grid">{"".join(P[3:])}</div>')
    parts.append(f'<div class="motion">{MOTION[key]}</div>')
    return page(f"RAV-62 option {key.upper()}", "".join(parts))


def page(title, body):
    return (f"<!doctype html><html><head><meta charset='utf-8'><title>{esc(title)}</title><style>{CSS}</style></head>"
            f"<body>{body}<script>document.documentElement.dataset.size=document.body.offsetWidth+'x'+document.body.offsetHeight</script></body></html>")


def compare():
    theme = "dark"
    acc = ACCENT[theme]
    chipA = f'<span class="schip" style="--sa:{acc["Test"]}"><i></i>Test</span><div class="time">-{fmt(V["dur"]-V["pos"])}</div>'
    P = [
        panel("A · Space chip", "",
              window(theme, card(V, theme, trailing=chipA), strip(theme, "Personal")),
              "Says it in words. Costs width in the resting row and adds a label to the calm sidebar."),
        panel("B · Thread to the dot (recommended)", "",
              window(theme, card(V, theme), strip(theme, "Personal"), droplet(theme, "Test", "Personal")),
              "A droplet over Test's dot at rest; hover runs it into the dot. Nothing added to the strip."),
        panel("C · Stack", "",
              window(theme, card(V, theme, stripe=True), strip(theme, "Personal")),
              "A colour stripe on every card. Clear once you learn the colours, but the colour alone isn't the Space's name."),
        panel("Erik's exact case under B", "a video in Test went to sleep paused",
              window(theme, "", strip(theme, "Personal")),
              "In Personal the player stays <b>empty</b>: the video was paused when you left Test, so it waits there. Switch to Test and it's there to pick up."),
    ]
    body = ('<div class="sheethead"><span class="k">RAV-62 · AT A GLANCE</span><span class="t">You\'re in Personal. A video is playing in your Test Space.</span></div>'
            '<div class="sheetsub">The same moment in each option, dark theme, at rest (not hovered). Full state sheets: option-a.png, option-b.png, option-c.png.</div>'
            f'<div class="grid g4">{"".join(P)}</div>')
    return page("RAV-62 compare", body)


def settings():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · SETTINGS</span><span class="t">Settings → Media, with the two new choices</span></div>',
             '<div class="sheetsub">Two new rows, set under <b>Mini player in sidebar</b>. Both are dropdowns, so there is no switch that only matters when another one is off. '
             'The <b>×</b> on the player needs no setting. Left: the page. Right: the first dropdown open.</div>']
    grid = []
    for theme in ("dark", "light"):
        wa = ACCENT[theme]["Personal"]
        for open_menu in (False, True):
            menu = ""
            if open_menu:
                menu = (f'<div class="menu" style="right:24px;top:252px">'
                        f'<div class="mi sel">{ic("check", 14)}<div class="h">Keep playing, follow me</div><div class="d">The player shows it in every Space, pointing at its home.</div></div>'
                        f'<div class="mi"><div class="h">Keep playing, stay in its Space</div><div class="d">You hear it everywhere; the player shows it only at home.</div></div>'
                        f'<div class="mi"><div class="h">Pause</div><div class="d">Leaving the Space pauses it. Picture-in-Picture keeps playing.</div></div></div>')
            body = (f'<div class="sframe t-{theme}" style="--wa:{wa}">'
                    '<h2>Media</h2><div class="lead">Video and music, the sidebar player and Picture-in-Picture.</div>'
                    '<div class="glabel">Media</div><div class="scard">'
                    '<div class="srw"><div class="tx"><div class="h">Auto picture-in-picture</div><div class="d">Pop playing video out when you switch tabs.</div></div><div class="tog"></div></div>'
                    '<div class="srw"><div class="tx"><div class="h">Mini player in sidebar</div><div class="d">Show what\'s playing at the bottom of the sidebar.</div></div><div class="tog"></div></div>'
                    f'<div class="srw child new"><div class="tx"><div class="h">When you switch Spaces</div><div class="d">What a playing video or song does when you leave its Space.</div></div><div class="dd">Keep playing, follow me {ic("chevd", 14)}</div></div>'
                    f'<div class="srw child new"><div class="tx"><div class="h">Keep paused media in the player</div><div class="d">So you can pick up where you left off, even after its tab<br>goes to sleep. It waits in its own Space.</div></div><div class="dd">Until dismissed {ic("chevd", 14)}</div></div>'
                    '<div class="srw"><div class="tx"><div class="h">System media controls</div><div class="d">Use media keys and your desktop\'s player controls.</div></div><div class="tog"></div></div>'
                    f'</div>{menu}</div>')
            grid.append(f'<div>{body}</div>')
    parts.append('<div style="display:grid;grid-template-columns:repeat(2,640px);gap:26px 28px">' + "".join(grid) + "</div>")
    parts.append('<div class="motion"><b>Second dropdown:</b> Until dismissed (default) · For 1 hour · For 1 day · Don\'t keep. '
                 '<b>Config keys:</b> <code>[media] other_spaces = "follow" | "stay" | "pause"</code> (default "follow"), '
                 '<code>[media] keep_paused = "dismissed" | "1h" | "1d" | "off"</code> (default "dismissed"). '
                 '"Keep paused media" dims with <code>rowEnabled: RavelConfig.mediaMiniPlayer</code>, like the Mini Ravel child row. "When you switch Spaces" stays live with the player off, because Pause still matters then.</div>')
    return page("RAV-62 settings", "".join(parts))


def main():
    files = {
        "option-a.html": sheet("a", option_a),
        "option-b.html": sheet("b", option_b),
        "option-c.html": sheet("c", option_c),
        "compare.html": compare(),
        "settings.html": settings(),
    }
    for name, text in files.items():
        with open(os.path.join(OUT, name), "w") as fh:
            fh.write(text)
        print("wrote", name)


if __name__ == "__main__":
    main()
