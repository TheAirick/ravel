#!/usr/bin/env python3
"""RAV-62 round 2 mockup generator: the player card funnels into its Space's dot (B + C hybrid).

Design tool only, not product code. Writes static HTML sheets into docs/design/rav-62/; render.sh
turns them into 2x PNGs with a headless browser. Geometry and colours come from shell/qml/Theme.qml,
MiniMediaPlayer.qml and SpaceSwitcher.qml at default density: sidebar 308, padding 8, rows 34,
player 40 / 124 (radius 12), tray spacing 5, strip 28, dots 6 (active 16 x 6 in a 22 slot, others
in 14 slots, slot spacing 4, centred). Round 1 lives in round-1/ with its own generator.
"""
import html
import os

OUT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
esc = html.escape

# ---------------------------------------------------------------- icons (Lucide, ISC)
LUCIDE = {
    "x": '<path d="M18 6 6 18"/><path d="m6 6 12 12"/>',
    "play": '<path d="M6 4.8a1 1 0 0 1 1.5-.86l11.2 6.9a1.4 1.4 0 0 1 0 2.4L7.5 20.06A1 1 0 0 1 6 19.2z" fill="currentColor" stroke="none"/>',
    "pause": '<rect x="6" y="4.5" width="4" height="15" rx="1.2" fill="currentColor" stroke="none"/><rect x="14" y="4.5" width="4" height="15" rx="1.2" fill="currentColor" stroke="none"/>',
    "pip": '<path d="M21 9V6a2 2 0 0 0-2-2H4a2 2 0 0 0-2 2v10c0 1.1.9 2 2 2h4"/><rect width="10" height="7" x="12" y="13" rx="2"/>',
    "vol": '<path d="M11 4.702a.705.705 0 0 0-1.203-.498L6.413 7.587A1.4 1.4 0 0 1 5.416 8H3a1 1 0 0 0-1 1v6a1 1 0 0 0 1 1h2.416a1.4 1.4 0 0 1 .997.413l3.383 3.384A.705.705 0 0 0 11 19.298z"/><path d="M16 9a5 5 0 0 1 0 6"/><path d="M19.364 18.364a9 9 0 0 0 0-12.728"/>',
    "vollow": '<path d="M11 4.702a.705.705 0 0 0-1.203-.498L6.413 7.587A1.4 1.4 0 0 1 5.416 8H3a1 1 0 0 0-1 1v6a1 1 0 0 0 1 1h2.416a1.4 1.4 0 0 1 .997.413l3.383 3.384A.705.705 0 0 0 11 19.298z"/>',
    "chevd": '<path d="m6 9 6 6 6-6"/>',
    "check": '<path d="M20 6 9 17l-5-5"/>',
}


def ic(name, size=16):
    return (f'<svg class="ic" width="{size}" height="{size}" viewBox="0 0 24 24" fill="none" stroke="currentColor" '
            f'stroke-width="1.9" stroke-linecap="round" stroke-linejoin="round">{LUCIDE[name]}</svg>')


# ---------------------------------------------------------------- Spaces, media, theme numbers
SPACES4 = ["Personal", "Test", "Work", "Reading"]
SPACES9 = ["Personal", "Test", "Work", "Reading", "Music", "Travel", "Home", "Games", "Studio"]
ACCENT = {
    "dark": {"Personal": "#7AA2F7", "Test": "#BB9AF7", "Work": "#9ECE6A", "Reading": "#E0AF68",
             "Music": "#F7768E", "Travel": "#2AC3DE", "Home": "#FF9E64", "Games": "#73DACA", "Studio": "#E0AF68"},
    "light": {"Personal": "#3D6FE0", "Test": "#8A5CD6", "Work": "#4E8A1E", "Reading": "#B7791F",
              "Music": "#D0435F", "Travel": "#1586A0", "Home": "#D9692A", "Games": "#2A9A86", "Studio": "#B7791F"},
}
CARD_FILL = {"dark": (255, 255, 255, .095), "light": (0, 0, 0, .065)}
STROKE = {"dark": (255, 255, 255, .13), "light": (0, 0, 0, .13)}
STROKE_HOVER = {"dark": (255, 255, 255, .16), "light": (0, 0, 0, .16)}

MEDIA = {
    "video": dict(title="Ladybird engine deep dive: how LibWeb paints", artist="Web Engines Weekly", space="Test",
                  art="linear-gradient(135deg,#4b3a7a 0%,#1d2440 55%,#d0603f 100%)", pos=842, dur=2290),
    "music": dict(title="Slow Tides", artist="Neon Coast", space="Personal",
                  art="radial-gradient(circle at 32% 30%,#ffd08a 0%,#f25c54 42%,#4a1942 100%)", pos=96, dur=241),
    "talk": dict(title="Shipping a Wayland compositor in Rust", artist="Linux Plumbers", space="Work",
                 art="linear-gradient(160deg,#2f8f6f 0%,#123a3f 60%,#0c1a22 100%)", pos=611, dur=3105),
    "far": dict(title="Lo-fi for focus, 3 hours", artist="Quiet Rooms", space="Studio",
                art="linear-gradient(150deg,#e0af68 0%,#7a4b2a 55%,#1f1a2a 100%)", pos=1802, dur=10800),
}


def fmt(sec):
    sec = int(sec)
    h, m, s = sec // 3600, (sec % 3600) // 60, sec % 60
    return f"{h}:{m:02d}:{s:02d}" if h else f"{m}:{s:02d}"


def rgba(t):
    return f"rgba({t[0]},{t[1]},{t[2]},{t[3]})"


def hexa(hx, a):
    hx = hx.lstrip("#")
    return f"rgba({int(hx[0:2],16)},{int(hx[2:4],16)},{int(hx[4:6],16)},{a})"


# ---------------------------------------------------------------- funnel variants
# open: width of the mouth along the card's bottom edge; fillet: the soft shoulder where the edge turns
# down; neck: width at the tip; rest_gap: how far the tip stops above the dot at rest (hover touches);
# tint: accent alpha the glass reaches at the tip; rim: accent alpha the 1 px rim reaches; glow: hover glow.
VARIANTS = {
    "subtle": dict(open=30, fillet=8, neck=2.5, rest_gap=7, tint=.28, rim=.40, glow=.0, label="Subtle"),
    "medium": dict(open=58, fillet=13, neck=5, rest_gap=3, tint=.36, rim=.70, glow=.42, label="Medium"),
    "bold": dict(open=150, fillet=18, neck=7, rest_gap=0, tint=.50, rim=.90, glow=.60, label="Bold"),
    "strand": dict(open=6, fillet=5, neck=1.6, rest_gap=0, tint=.80, rim=.0, glow=.0, label="Strand"),
}
W = 292           # card width (sidebar 308 - 2 x 8)
R = 12            # card radius
GAP_PLAIN = 6     # tray -> strip, today
GAP_FUNNEL = 12   # tray -> strip while a funnel shows (the card lifts 6 px to give the neck room)
DOT_Y = 14        # dot centre inside the 28 px strip

_uid = [0]


def uid():
    _uid[0] += 1
    return f"g{_uid[0]}"


def funnel_geom(v, h, d, dot_x, reach):
    """Return the funnel's control points. h = card height, d = card bottom -> dot centre."""
    tip_bottom = h + d if reach == "hover" else h + d - 3 - v["rest_gap"]
    n = v["neck"]
    ty = tip_bottom - n / 2
    lo = R + v["open"] / 2 + v["fillet"] + 2
    cx = min(max(dot_x, lo), W - lo)
    return dict(xa=cx - v["open"] / 2, xb=cx + v["open"] / 2, f=v["fillet"], tx=dot_x, ty=ty, n=n, h=h, dy=ty - h)


def funnel_curves(g):
    """Right side down, round tip, left side up (used inside the card outline and alone for glow)."""
    xa, xb, f, tx, ty, n, h, dy = g["xa"], g["xb"], g["f"], g["tx"], g["ty"], g["n"], g["h"], g["dy"]
    k = 0.42
    return (f"L{xb+f:.2f},{h} C{xb:.2f},{h} {tx+n/2:.2f},{h+dy*k:.2f} {tx+n/2:.2f},{ty:.2f} "
            f"A{n/2:.2f},{n/2:.2f} 0 0 1 {tx-n/2:.2f},{ty:.2f} "
            f"C{tx-n/2:.2f},{h+dy*k:.2f} {xa:.2f},{h} {xa-f:.2f},{h} ")


def card_outline(h, g=None):
    p = f"M{R},0 H{W-R} A{R},{R} 0 0 1 {W},{R} V{h-R} A{R},{R} 0 0 1 {W-R},{h} "
    if g:
        p += funnel_curves(g)
    p += f"L{R},{h} A{R},{R} 0 0 1 0,{h-R} V{R} A{R},{R} 0 0 1 {R},0 Z"
    return p


def funnel_svg(theme, h, d, dot_x, space, variant="medium", reach="rest", hovered=False, strands=()):
    """The card's glass as one SVG shape: rounded rect + funnel neck, plus optional thin strands."""
    v = VARIANTS[variant]
    acc = ACCENT[theme][space] if space else None
    g = funnel_geom(v, h, d, dot_x, reach) if space else None
    fill, stroke = CARD_FILL[theme], (STROKE_HOVER if hovered else STROKE)[theme]
    tip = (g["ty"] + g["n"] / 2) if g else h
    total = max(h + d + 8, tip + 8)
    tint = v["tint"] * (1.0 if reach == "hover" else 0.7)
    rim = v["rim"] * (1.0 if reach == "hover" else 0.75)
    a, b, c, s = uid(), uid(), uid(), uid()
    out = [f'<svg class="glass" width="{W}" height="{total:.0f}" viewBox="0 0 {W} {total:.0f}"><defs>']
    if g:
        edge = h / tip
        out.append(f'<linearGradient id="{a}" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="0" y2="{tip:.2f}">'
                   f'<stop offset="0" stop-color="{rgba(fill)}"/><stop offset="{edge:.4f}" stop-color="{rgba(fill)}"/>'
                   f'<stop offset="1" stop-color="{hexa(acc, tint)}"/></linearGradient>')
        top_rim = 0.55 if variant == "bold" else 1.0  # bold tints the card's own bottom edge as well
        out.append(f'<linearGradient id="{b}" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="0" y2="{tip:.2f}">'
                   f'<stop offset="0" stop-color="{rgba(stroke)}"/><stop offset="{edge*top_rim:.4f}" stop-color="{rgba(stroke)}"/>'
                   f'<stop offset="1" stop-color="{hexa(acc, rim)}"/></linearGradient>')
        out.append(f'<linearGradient id="{c}" gradientUnits="userSpaceOnUse" x1="0" y1="{h}" x2="0" y2="{tip:.2f}">'
                   f'<stop offset="0" stop-color="{hexa(acc, 0)}"/><stop offset="1" stop-color="{hexa(acc, v["glow"])}"/></linearGradient>')
        out.append(f'<filter id="{s}" x="-50%" y="-50%" width="200%" height="200%"><feGaussianBlur stdDeviation="3.2"/></filter>')
    out.append("</defs>")
    # thin strands (fanned stack): separate necks from the stack's bottom edge to other Spaces' dots
    for (sx, sspace) in strands:
        sv = VARIANTS["strand"]
        sg = funnel_geom(sv, h, d, sx, "hover")
        sacc = ACCENT[theme][sspace]
        sid = uid()
        out.append(f'<defs><linearGradient id="{sid}" gradientUnits="userSpaceOnUse" x1="0" y1="{h}" x2="0" y2="{sg["ty"]:.2f}">'
                   f'<stop offset="0" stop-color="{hexa(sacc, 0)}"/><stop offset=".35" stop-color="{hexa(sacc, .25)}"/><stop offset="1" stop-color="{hexa(sacc, sv["tint"])}"/></linearGradient></defs>')
        out.append(f'<path d="M{sg["xa"]-sg["f"]:.2f},{h-0.5} {funnel_curves(sg)} Z" fill="url(#{sid})"/>')
    if g and reach == "hover" and v["glow"] > 0:
        out.append(f'<path d="M{g["xa"]-g["f"]:.2f},{h} {funnel_curves(g)} Z" fill="url(#{c})" filter="url(#{s})"/>')
    if g:
        out.append(f'<path d="{card_outline(h, g)}" fill="url(#{a})" stroke="url(#{b})" stroke-width="1" transform="translate(.5 .5) scale({(W-1)/W:.5f} 1)"/>')
    else:
        out.append(f'<path d="{card_outline(h)}" fill="{rgba(fill)}" stroke="{rgba(stroke)}" stroke-width="1" transform="translate(.5 .5) scale({(W-1)/W:.5f} {(h-1)/h:.5f})"/>')
    out.append("</svg>")
    return "".join(out)


# ---------------------------------------------------------------- CSS
CSS = r"""
* { box-sizing: border-box; margin: 0; padding: 0; }
html, body { background: #0a0b0f; }
body { display: inline-block; font-family: "Inter", sans-serif; font-feature-settings: "cv11" 1;
  -webkit-font-smoothing: antialiased; color: rgba(255,255,255,.92); font-size: 13px; padding: 28px 32px 30px; }
.ic { display: inline-block; flex: none; overflow: visible; }
.sheethead { display: flex; align-items: baseline; gap: 12px; margin: 0 0 6px 2px; }
.sheethead .k { font-size: 11px; font-weight: 600; letter-spacing: .3px; color: #7AA2F7; }
.sheethead .t { font-size: 17px; font-weight: 600; }
.sheetsub { font-size: 12px; color: rgba(255,255,255,.55); margin: 0 0 20px 2px; max-width: 1400px; line-height: 1.5; }
.sheetsub b { color: rgba(255,255,255,.82); font-weight: 600; }
.band { font-size: 11px; font-weight: 600; letter-spacing: .4px; color: rgba(255,255,255,.45); text-transform: uppercase; margin: 8px 0 10px 2px; }
.grid { display: grid; grid-template-columns: repeat(3, 448px); gap: 22px 28px; margin-bottom: 26px; }
.panel .cap { margin: 0 0 8px 2px; font-size: 13px; font-weight: 600; color: rgba(255,255,255,.92); }
.panel .cap span { font-weight: 400; color: rgba(255,255,255,.5); margin-left: 6px; font-size: 12px; }
.panel .cap .star { color: #E0AF68; margin-left: 6px; font-size: 12px; }
.panel .note { margin: 9px 2px 0; font-size: 11.5px; line-height: 1.5; color: rgba(255,255,255,.55); }
.panel .note b { color: rgba(255,255,255,.82); font-weight: 600; }
.motion { font-size: 11.5px; line-height: 1.6; color: rgba(255,255,255,.55); max-width: 1400px; margin-top: 4px;
  border-top: 1px solid rgba(255,255,255,.08); padding-top: 12px; }
.motion b { color: rgba(255,255,255,.82); font-weight: 600; }
.motion code { font-family: "JetBrains Mono","DejaVu Sans Mono",monospace; font-size: 10.5px; color: #9ECE6A; }

.t-dark { --ink: 255,255,255; --glass: rgba(30,29,34,.78); --canvas: #111318; --canvasRim: rgba(255,255,255,.07);
  --cardLo: rgba(255,255,255,.065); --stroke: rgba(255,255,255,.13); --strokeHover: rgba(255,255,255,.16);
  --tabActiveFill: rgba(255,255,255,.12); --tabActiveBorder: rgba(255,255,255,.22);
  --t1: rgba(255,255,255,.92); --tA: rgba(255,255,255,.95); --tRow: rgba(255,255,255,.86); --t2: rgba(255,255,255,.62);
  --t3: rgba(255,255,255,.42); --icon1: rgba(255,255,255,.78); --icon2: rgba(255,255,255,.58); --icon3: rgba(255,255,255,.45);
  --dot: rgba(255,255,255,.35); --popover: rgba(38,38,39,.985); --popStroke: rgba(255,255,255,.12);
  --wall: radial-gradient(520px 380px at 10% 8%, #23324a 0%, transparent 62%), radial-gradient(460px 420px at 40% 100%, #2c2238 0%, transparent 60%), linear-gradient(160deg,#161a24,#0d0f15);
  color: rgba(255,255,255,.92); }
.t-light { --ink: 0,0,0; --glass: rgba(243,242,245,.80); --canvas: #FFFFFF; --canvasRim: rgba(0,0,0,.08);
  --cardLo: rgba(0,0,0,.045); --stroke: rgba(0,0,0,.13); --strokeHover: rgba(0,0,0,.16);
  --tabActiveFill: rgba(255,255,255,.84); --tabActiveBorder: rgba(0,0,0,.12);
  --t1: rgba(0,0,0,.88); --tA: rgba(0,0,0,.94); --tRow: rgba(0,0,0,.82); --t2: rgba(0,0,0,.60);
  --t3: rgba(0,0,0,.42); --icon1: rgba(0,0,0,.78); --icon2: rgba(0,0,0,.58); --icon3: rgba(0,0,0,.45);
  --dot: rgba(0,0,0,.35); --popover: rgba(251,251,252,.99); --popStroke: rgba(0,0,0,.12);
  --wall: radial-gradient(520px 380px at 10% 8%, #c9d7f2 0%, transparent 62%), radial-gradient(460px 420px at 40% 100%, #ead7ec 0%, transparent 60%), linear-gradient(160deg,#e9ecf3,#dfe3ec);
  color: rgba(0,0,0,.88); }

.win { position: relative; width: 448px; overflow: hidden; border-radius: 12px; background: var(--wall);
  box-shadow: 0 0 0 1px rgba(255,255,255,.06), 0 24px 60px rgba(0,0,0,.5); }
.sb { position: absolute; left: 0; top: 0; bottom: 0; width: 308px; background: var(--glass); backdrop-filter: blur(28px) saturate(1.15);
  display: flex; flex-direction: column; padding: 8px; }
.cv { position: absolute; left: 316px; top: 8px; right: 8px; bottom: 8px; border-radius: 10px; background: var(--canvas);
  box-shadow: inset 0 0 0 1px var(--canvasRim); overflow: hidden; }
.cv .bar { height: 9px; border-radius: 5px; background: rgba(var(--ink),.06); margin: 0 0 11px; }
.cv .pg { position: absolute; inset: 0; padding: 30px 16px; }
.cv .hero { height: 70px; border-radius: 8px; background: rgba(var(--ink),.05); margin: 16px 0; }
.ctx { flex: 1; min-height: 0; overflow: hidden; display: flex; flex-direction: column; justify-content: flex-end; gap: 3px;
  -webkit-mask-image: linear-gradient(180deg, transparent 0, #000 46px); }
.row { height: 34px; border-radius: 8px; display: flex; align-items: center; padding-left: 9px; gap: 7px; color: var(--tRow);
  font-weight: 500; white-space: nowrap; overflow: hidden; flex: none; }
.row .ttl { flex: 1; overflow: hidden; -webkit-mask-image: linear-gradient(90deg,#000 calc(100% - 24px),transparent); }
.row.active { background: var(--tabActiveFill); box-shadow: inset 0 0 0 1px var(--tabActiveBorder); color: var(--tA); }
.fav { width: 16px; height: 16px; border-radius: 4px; display: inline-grid; place-items: center; font-size: 10px; font-weight: 700; color: #fff; flex: none; }
.bottom { position: relative; margin-top: 6px; flex: none; }
.tray { display: flex; flex-direction: column; gap: 5px; position: relative; }
.strip { height: 28px; position: relative; }
.dot { position: absolute; top: 11px; height: 6px; border-radius: 3px; background: var(--dot); z-index: 3; }
.dot.on { background: var(--sa); }
.dot.lit { top: 10px; height: 8px; border-radius: 4px; background: var(--sa);
  box-shadow: 0 0 0 3px color-mix(in srgb, var(--sa) 20%, transparent), 0 0 12px color-mix(in srgb, var(--sa) 55%, transparent); }

/* card: glass drawn by the SVG so the card and its neck are one shape */
.card { position: relative; z-index: 0; flex: none; height: 40px; }
.card.exp { height: 124px; }
.card > svg.glass { position: absolute; left: 0; top: 0; z-index: -1; overflow: visible; pointer-events: none; }
.hdr { height: 40px; display: flex; align-items: center; padding: 0 8px 0 6px; gap: 8px; }
.card.exp .hdr { height: 42px; }
.art { width: 28px; height: 28px; border-radius: 6px; flex: none; box-shadow: inset 0 0 0 1px rgba(var(--ink),.14); }
.dim .art { opacity: .55; filter: saturate(.7); }
.dim .title { color: var(--t2) !important; }
.dim > svg.glass { opacity: .7; }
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
.ctl .b { width: 26px; height: 26px; border-radius: 6px; display: grid; place-items: center; color: var(--icon1); font-size: 10px; font-weight: 600; font-variant-numeric: tabular-nums; }
.ctl .pp { width: 28px; height: 28px; border-radius: 14px; display: grid; place-items: center; color: var(--tA); }
.ctl .l { position: absolute; left: 0; top: 3px; } .ctl .r { position: absolute; right: 0; top: 3px; color: var(--icon2); }
.ctl .r.on { background: color-mix(in srgb, var(--wa) 24%, transparent); box-shadow: inset 0 0 0 1px color-mix(in srgb, var(--wa) 55%, transparent); color: var(--wa); }
.volr { height: 24px; margin: 0 10px; display: flex; align-items: center; gap: 8px; color: var(--icon3); }
.volr .track { height: 5px; } .volr .track i { background: rgba(var(--ink),.76); }
.count { height: 18px; min-width: 20px; border-radius: 9px; padding: 0 6px; display: inline-grid; place-items: center; flex: none;
  background: rgba(var(--ink),.08); font-size: 10.5px; font-weight: 600; color: var(--t2); font-variant-numeric: tabular-nums; }
.cname { font-size: 10.5px; font-weight: 600; color: var(--t2); display: inline-flex; align-items: center; gap: 4px; flex: none; }
.cname i { width: 6px; height: 6px; border-radius: 3px; background: var(--sa); }
.peek { height: 4px; margin: 0 9px -5px; border-radius: 6px 6px 0 0; background: var(--cardLo); flex: none;
  box-shadow: inset 0 1px 0 0 var(--stroke), inset 1px 0 0 0 var(--stroke), inset -1px 0 0 0 var(--stroke); }
.peek.p2 { margin: 0 18px -5px; opacity: .7; }
.pipw { position: absolute; right: 10px; bottom: 12px; width: 100px; height: 58px; border-radius: 9px;
  box-shadow: 0 0 0 1px rgba(255,255,255,.14), 0 10px 30px rgba(0,0,0,.45); overflow: hidden; }

/* settings */
.sframe { width: 660px; border-radius: 12px; padding: 22px 24px 24px; background: var(--canvas); box-shadow: 0 0 0 1px rgba(255,255,255,.06), 0 24px 60px rgba(0,0,0,.5); position: relative; }
.sframe h2 { font-size: 15px; font-weight: 600; color: var(--t1); margin: 0 0 4px; }
.sframe .lead { font-size: 12px; color: var(--t2); margin-bottom: 16px; }
.glabel { font-size: 12px; font-weight: 600; color: var(--t2); margin: 16px 0 6px 2px; }
.glabel:first-of-type { margin-top: 0; }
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
.seg { height: 26px; border-radius: 7px; padding: 2px; display: inline-flex; gap: 2px; flex: none; background: rgba(var(--ink),.06);
  box-shadow: inset 0 0 0 1px rgba(var(--ink),.09); }
.seg span { padding: 0 9px; border-radius: 5px; display: grid; place-items: center; font-size: 12px; font-weight: 500; color: var(--t2); }
.seg span.on { background: rgba(var(--ink),.12); color: var(--t1); box-shadow: 0 1px 2px rgba(0,0,0,.18); }
.t-light .seg span.on { background: #fff; }
.menu { position: absolute; background: var(--popover); border-radius: 10px; padding: 4px; width: 300px; z-index: 5;
  backdrop-filter: blur(24px); box-shadow: inset 0 0 0 1px var(--popStroke), 0 8px 30px rgba(0,0,0,.45); }
.mi { border-radius: 6px; padding: 7px 10px 7px 30px; position: relative; }
.mi.sel { background: rgba(var(--ink),.07); }
.mi .ic { position: absolute; left: 9px; top: 9px; color: var(--wa); }
.mi .h { font-size: 12px; font-weight: 500; color: var(--t1); }
.mi .d { font-size: 11px; color: var(--t3); margin-top: 1px; }
"""

# ---------------------------------------------------------------- layout helpers


def dot_layout(spaces, active):
    widths = [22 if s == active else 14 for s in spaces]
    total = sum(widths) + 4 * (len(widths) - 1)
    x = (W - total) / 2
    centres = {}
    for s, w in zip(spaces, widths):
        centres[s] = x + w / 2
        x += w + 4
    return centres


def strip_html(theme, spaces, active, lit=(), tint=()):
    c = dot_layout(spaces, active)
    out = ['<div class="strip">']
    for s in spaces:
        acc = ACCENT[theme][s]
        if s == active:
            out.append(f'<div class="dot on" style="--sa:{acc};left:{c[s]-8}px;width:16px"></div>')
        elif s in tint:
            out.append(f'<div class="dot" style="background:{hexa(acc, .85)};left:{c[s]-3}px;width:6px"></div>')
        elif s in lit:
            out.append(f'<div class="dot lit" style="--sa:{acc};left:{c[s]-4}px;width:8px"></div>')
        else:
            out.append(f'<div class="dot" style="left:{c[s]-3}px;width:6px"></div>')
    out.append("</div>")
    return "".join(out)


ROWS = [
    ("#5b6b8c", "L", "Ladybird engine status · LibWeb", ""), ("#e0a33a", "K", "cgroup memory.reclaim - Kagi Search", ""),
    ("#2f9e8f", "H", "Hyprland wiki — Window rules", "active"), ("#24292f", "G", "TheAirick/ravel: Composed for Linux", ""),
    ("#d4493f", "▶", "Neon Coast — Slow Tides (live session)", ""), ("#7a5cc4", "N", "NullBee · ravel", ""),
    ("#3c7bd9", "A", "Arch Linux - News", ""), ("#c0563d", "R", "r/unixporn — weekly ricing thread", ""),
    ("#556677", "W", "Wayland protocols explorer", ""),
]


def ctx_rows():
    return '<div class="ctx">' + "".join(
        f'<div class="row {c}"><span class="fav" style="background:{bg}">{l}</span><span class="ttl">{esc(t)}</span></div>'
        for bg, l, t, c in ROWS) + "</div>"


def canvas(pip=None):
    s = ('<div class="cv"><div class="pg"><div class="bar" style="width:70%"></div><div class="bar" style="width:46%"></div>'
         '<div class="hero"></div><div class="bar"></div><div class="bar" style="width:82%"></div><div class="bar" style="width:60%"></div></div>')
    if pip:
        s += f'<div class="pipw" style="background:{pip["art"]}"></div>'
    return s + "</div>"


def window(theme, tray, strip, gap, height=400, pip=None):
    return (f'<div class="win t-{theme}" style="height:{height}px"><div class="sb">{ctx_rows()}'
            f'<div class="bottom"><div class="tray">{tray}</div><div style="height:{gap}px"></div>{strip}</div></div>'
            f'{canvas(pip)}</div>')


def panel(title, sub, body, note, star=False):
    st = '<span class="star">★ recommended</span>' if star else ""
    return (f'<div class="panel"><div class="cap">{esc(title)}<span>{esc(sub)}</span>{st}</div>{body}'
            f'<div class="note">{note}</div></div>')


# ---------------------------------------------------------------- the card


def card(theme, m, *, expanded=False, dim=False, playing=True, pip=False, trailing=None, space_line=False,
         funnel=None, wa=None):
    """funnel = dict(d, dot_x, space, variant, reach, strands) or None."""
    acc = ACCENT[theme][m["space"]]
    wa = wa or ACCENT[theme]["Personal"]
    h = 124 if expanded else 40
    hovered = expanded
    if funnel:
        svg = funnel_svg(theme, h, funnel["d"], funnel["dot_x"], funnel.get("space"), funnel.get("variant", "medium"),
                         funnel.get("reach", "rest"), hovered, funnel.get("strands", ()))
    else:
        svg = funnel_svg(theme, h, 0, 0, None, hovered=hovered)
    cls = "card" + (" exp" if expanded else "") + (" dim" if dim else "")
    out = [f'<div class="{cls}" style="--sa:{acc};--wa:{wa}">{svg}<div class="hdr">',
           f'<div class="art" style="background:{m["art"]}"></div><div class="tt"><div class="title">{esc(m["title"])}</div>']
    if expanded:
        if space_line:
            out.append(f'<div class="artist"><i></i><span class="sp">{esc(m["space"])}</span><span>·</span><span>{esc(m["artist"])}</span></div>')
        else:
            out.append(f'<div class="artist">{esc(m["artist"])}</div>')
    out.append("</div>")
    if expanded:
        out.append(f'<div class="xbtn">{ic("x")}</div>')
    else:
        out.append(trailing if trailing is not None else f'<div class="time">-{fmt(m["dur"]-m["pos"])}</div>')
    out.append("</div>")
    if expanded:
        frac = m["pos"] / m["dur"] * 100
        out.append(f'<div class="seek"><span class="tm">{fmt(m["pos"])}</span><div class="track"><i style="width:{frac:.1f}%"></i>'
                   f'<b style="left:{frac:.1f}%"></b></div><span class="tm r">{fmt(m["dur"])}</span></div>')
        out.append(f'<div class="ctl"><div class="b l">{ic("vol")}</div><div class="b">-15</div><div class="pp">{ic("pause" if playing else "play")}</div>'
                   f'<div class="b">+15</div><div class="{"b r on" if pip else "b r"}">{ic("pip")}</div></div>')
        out.append(f'<div class="volr">{ic("vollow")}<div class="track"><i style="width:72%"></i></div>{ic("vol")}</div>')
    out.append("</div>")
    return "".join(out)


def cname(theme, m):
    return f'<span class="cname" style="--sa:{ACCENT[theme][m["space"]]}"><i></i>{esc(m["space"])}</span>'


def time_of(m):
    return f'<div class="time">-{fmt(m["dur"]-m["pos"])}</div>'


V, M, T, F = MEDIA["video"], MEDIA["music"], MEDIA["talk"], MEDIA["far"]
D_FUNNEL = GAP_FUNNEL + DOT_Y   # front card bottom -> dot centre while a funnel shows


def other_space_rest(theme, variant="medium", m=V, spaces=SPACES4, active="Personal", height=400):
    c = dot_layout(spaces, active)
    f = dict(d=D_FUNNEL, dot_x=c[m["space"]], space=m["space"], variant=variant, reach="rest")
    return window(theme, card(theme, m, funnel=f), strip_html(theme, spaces, active), GAP_FUNNEL, height)


def other_space_hover(theme, variant="medium", m=V, spaces=SPACES4, active="Personal", height=400, pip=False):
    c = dot_layout(spaces, active)
    f = dict(d=D_FUNNEL, dot_x=c[m["space"]], space=m["space"], variant=variant, reach="hover")
    return window(theme, card(theme, m, expanded=True, space_line=True, funnel=f, pip=pip),
                  strip_html(theme, spaces, active, lit=(m["space"],)), GAP_FUNNEL, height, pip=m if pip else None)


# ---------------------------------------------------------------- sheet 1: the design (medium funnel)


def design_panels(theme):
    c = dot_layout(SPACES4, "Personal")
    P = []
    P.append(panel("1 · Rest", "music from this Space",
        window(theme, card(theme, M), strip_html(theme, SPACES4, "Personal"), GAP_PLAIN),
        "Media from the Space you're in looks exactly like today's player. <b>No funnel</b>, the strip untouched."))
    P.append(panel("2 · Other Space, at rest", "a video plays in Test", other_space_rest(theme),
        "The card's bottom edge <b>tapers into a glass neck</b> that stops just above Test's dot. The card lifts 6 px to give it room. The dot itself doesn't change."))
    P.append(panel("3 · Other Space, hover", "the neck reaches the dot", other_space_hover(theme),
        "On hover the card opens, the neck reaches down and <b>plugs into the dot</b>, which lights in Test's colour with a soft glow. The second line names the Space."))
    c9 = dot_layout(SPACES9, "Personal")
    P.append(panel("4 · Leans toward a far dot", "nine Spaces, the video lives in Studio",
        other_space_hover(theme, m=F, spaces=SPACES9),
        "The mouth of the funnel slides along the card's edge toward the dot and the neck <b>leans</b> the rest of the way. It never leaves the card's straight edge, so the corners stay round."))
    stack_rest = ('<div class="peek p2"></div><div class="peek"></div>'
                  + card(theme, V, trailing='<span class="count">3</span>' + time_of(V),
                         funnel=dict(d=D_FUNNEL, dot_x=c["Test"], space="Test", reach="rest")))
    P.append(panel("5 · Two or more: the stack", "three things playing or paused", window(theme, stack_rest, strip_html(theme, SPACES4, "Personal"), GAP_FUNNEL),
        "C's stack: the newest is the front card, the others <b>peek</b> behind it, and a count says how many. Only the front card funnels."))
    fanned = (card(theme, M, trailing=cname(theme, M)) + card(theme, T, trailing=cname(theme, T))
              + card(theme, V, expanded=True, space_line=True,
                     funnel=dict(d=D_FUNNEL, dot_x=c["Test"], space="Test", reach="hover", strands=[(c["Work"], "Work")])))
    P.append(panel("6 · The stack, fanned on hover", "pointing at the Test video", window(theme, fanned, strip_html(theme, SPACES4, "Personal", lit=("Test",), tint=("Work",)), GAP_FUNNEL),
        "Hover fans the stack into cards, each naming its Space. The stack's funnel serves the card you point at; every other card from another Space gets a <b>thin strand</b> to its dot. Music from this Space has none."))
    P.append(panel("7 · Sleeping", "back in Test an hour later (default)",
        window(theme, card(theme, V, expanded=True, dim=True, playing=False, wa=ACCENT[theme]["Test"]), strip_html(theme, SPACES4, "Test"), GAP_PLAIN),
        "Paused media <b>waits in its own Space</b>: dimmed (no sleep marker), spot saved. Play wakes the tab and carries on from 14:02. It's home, so no funnel."))
    f = dict(d=D_FUNNEL, dot_x=c["Test"], space="Test", reach="rest")
    P.append(panel("8 · Sleeping, \"Paused media: follows me\"", "the same video, seen from Personal",
        window(theme, card(theme, V, dim=True, funnel=f), strip_html(theme, SPACES4, "Personal"), GAP_FUNNEL),
        "With that setting on, paused and sleeping media follow you too. Card and funnel are <b>dimmed together</b>, so it reads as \"waiting over there\"."))
    P.append(panel("9 · Picture-in-Picture", "the video is popped out, you stay in Personal", other_space_hover(theme, pip=True),
        "PiP is lit while the video is out. The funnel still says where it lives. Choosing <b>Pauses</b> for Space switches never pauses PiP."))
    return P


MOTION_DESIGN = """<b>Motion: the funnel (Motion.qml tokens).</b>
<b>Grows</b> when the front card becomes media from another Space: the card lifts 6 px (tray-to-strip gap 6 → 12) on <code>Motion.rowGrow</code> (180, <code>snappyCurve</code>);
then, delayed by <code>Motion.rowFadeDelay</code> (50), the mouth widens from 0 to its width and the tip pours down to its rest point on <code>Motion.peekGrow</code> (205, <code>drawerCurve</code>), the same curve as Peek's growth. The accent tint fades in on <code>Motion.rowFadeIn</code> (140).
<b>Reaches</b> on hover, as the card opens (<code>Motion.ms(220)</code> <code>emilEaseOut</code>): the tip travels the last 3 px into the dot over <code>Motion.quick</code> (140, <code>emilEaseOut</code>); the dot grows 6 → 8 px and takes the Space's colour on <code>Motion.quick</code>; the neck glow fades in on <code>Motion.fade(140)</code>.
<b>Retracts</b> on leave after the 160 ms collapse delay: tip back to rest on <code>Motion.hoverOut</code> (200, <code>leaveCurve</code>), dot back on <code>Motion.quick</code>. When the media goes home, stops or is dismissed, the neck draws back up into the card on <code>Motion.rowFold</code> (200, <code>hideCurve</code>) and the gap closes after it.
<b>Leans</b>: the tip's x is bound to the live dot centre, so when the Space pager slides or the active pill changes width (<code>Motion.quick</code>), the tip simply follows. A new target (the card you point at in a fanned stack, or a tab moved to another Space) glides the mouth and tip sideways on <code>Motion.hoverGlide</code> (95, <code>emilEaseOut</code>), the tab hover pill's glide. The mouth trails the tip by one <code>Motion.staggerStep</code> (14), so the neck bends, then straightens.
<b>Stack</b>: fan-out on <code>Motion.listMove</code> (220, <code>snappyCurve</code>) with <code>staggerStep</code> 14 per card; strands grow after the cards land, <code>Motion.rowGrow</code> + <code>staggerStep</code> per strand; the pointed-at strand thickens 1.6 → 5 px on <code>Motion.quick</code>. Fold back on <code>Motion.rowFold</code>.
<b>Sleeping</b> dims card and funnel together on <code>Motion.fade(240)</code>. <b>Reduced motion</b>: the funnel fades in and out at full length (<code>fade()</code>, ≤150 ms), no growth, no lean glide; the dot only changes colour. <b>Off</b>: instant."""


def sheet_design():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · ROUND 2</span><span class="t">The player funnels into its Space (B + C)</span></div>',
             '<div class="sheetsub">When the player shows media from another Space, its <b>glass bottom edge tapers into a neck</b> that ends at that Space\'s dot. '
             'At rest it stops just short of the dot; on hover it plugs in and the dot lights up. Two or more media sit in <b>C\'s stack</b>. Shown with the <b>medium</b> funnel; '
             'see funnel-variations.png for subtle and bold. Default density, sidebar 308 px, 1×.</div>']
    for theme in ("dark", "light"):
        P = design_panels(theme)
        parts.append(f'<div class="band">{theme}</div>')
        parts.append(f'<div class="grid">{"".join(P[0:3])}</div><div class="grid">{"".join(P[3:6])}</div><div class="grid">{"".join(P[6:9])}</div>')
    parts.append(f'<div class="motion">{MOTION_DESIGN}</div>')
    return page("RAV-62 round 2 design", "".join(parts))


# ---------------------------------------------------------------- sheet 2: funnel variations side by side


def sheet_variations():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · PICK ONE</span><span class="t">Funnel variations: subtle, medium, bold</span></div>',
             '<div class="sheetsub">Same moment in each column: you\'re in Personal and a video plays in Test (last row: in Studio, the 9th Space, to show the lean). '
             '<b>Subtle</b>: a narrow 30 px mouth and a hairline neck that stops 7 px above the dot at rest. '
             '<b>Medium</b> (recommended): a 58 px mouth with soft shoulders, a 5 px neck, a faint tint of the Space\'s colour, 3 px short of the dot at rest. '
             '<b>Bold</b>: the mouth spans half the card, the card\'s own bottom rim takes the colour, and the neck touches the dot even at rest.</div>']
    rows = [
        ("dark", "Rest", lambda v: other_space_rest("dark", v, height=250)),
        ("dark", "Hover", lambda v: other_space_hover("dark", v, height=330)),
        ("dark", "Hover, far dot (leans)", lambda v: other_space_hover("dark", v, m=F, spaces=SPACES9, height=330)),
        ("light", "Rest", lambda v: other_space_rest("light", v, height=250)),
        ("light", "Hover", lambda v: other_space_hover("light", v, height=330)),
    ]
    notes = {
        "subtle": "Quietest. Reads as a hint more than a shape; at a glance it can be missed.",
        "medium": "Clearly one glass shape flowing into the dot, still calm at rest. <b>My pick.</b>",
        "bold": "Unmissable and most \"funnel\". Touches the strip even at rest, which bends the clean-strip rule.",
    }
    for theme, label, fn in rows:
        parts.append(f'<div class="band">{theme} · {label}</div><div class="grid">')
        for v in ("subtle", "medium", "bold"):
            parts.append(panel(VARIANTS[v]["label"], f"{label.lower()}", fn(v), notes[v] if (theme, label) == ("dark", "Rest") else "", star=(v == "medium")))
        parts.append("</div>")
    parts.append('<div class="motion"><b>Numbers.</b> Subtle: mouth 30, shoulder 8, neck 2.5, rest gap 7, tint α0.28, rim α0.40, no glow. '
                 'Medium: mouth 58, shoulder 13, neck 5, rest gap 3, tint α0.36, rim α0.70, glow α0.42. '
                 'Bold: mouth 150, shoulder 18, neck 7, rest gap 0, tint α0.50, rim α0.90 (from 55 % of the card\'s height down), glow α0.60. '
                 'At rest tint and rim run at 70–75 % and there is no glow. All three use the same motion (see design.png).</div>')
    return page("RAV-62 funnel variations", "".join(parts))


# ---------------------------------------------------------------- sheet 3: settings


def sheet_settings():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · SETTINGS</span><span class="t">Settings → Media: a "Sidebar player" card</span></div>',
             '<div class="sheetsub">Everything about the sidebar player in one card, with smart defaults. New: <b>Hide while you\'re watching it</b>, <b>Playing media</b> (when you switch Spaces), '
             '<b>Paused media</b> (stays in its Space / follows me) and <b>Keep paused media</b>. The <b>×</b> on the player needs no setting. Right: the Playing media dropdown open.</div>']
    grid = []
    for theme in ("dark", "light"):
        wa = ACCENT[theme]["Personal"]
        for open_menu in (False, True):
            menu = ""
            if open_menu:
                menu = (f'<div class="menu" style="right:24px;top:334px">'
                        f'<div class="mi sel">{ic("check", 14)}<div class="h">Follows me</div><div class="d">Keeps playing. The player shows it everywhere and funnels to its Space.</div></div>'
                        f'<div class="mi"><div class="h">Stays in its Space</div><div class="d">Keeps playing. The player shows it only in its own Space.</div></div>'
                        f'<div class="mi"><div class="h">Pauses</div><div class="d">Leaving the Space pauses it. Picture-in-Picture keeps playing.</div></div></div>')
            body = (f'<div class="sframe t-{theme}" style="--wa:{wa}">'
                    '<h2>Media</h2><div class="lead">Video and music, the sidebar player and Picture-in-Picture.</div>'
                    '<div class="glabel">Media</div><div class="scard">'
                    '<div class="srw"><div class="tx"><div class="h">Auto picture-in-picture</div><div class="d">Pop playing video out when you switch tabs.</div></div><div class="tog"></div></div>'
                    '<div class="srw"><div class="tx"><div class="h">System media controls</div><div class="d">Use media keys and your desktop\'s player controls.</div></div><div class="tog"></div></div>'
                    '</div><div class="glabel">Sidebar player</div><div class="scard">'
                    '<div class="srw"><div class="tx"><div class="h">Mini player in sidebar</div><div class="d">Show what\'s playing at the bottom of the sidebar.</div></div><div class="tog"></div></div>'
                    '<div class="srw child new"><div class="tx"><div class="h">Hide while you\'re watching it</div><div class="d">Tuck the player away while its tab is on screen.</div></div><div class="tog"></div></div>'
                    f'<div class="srw child new"><div class="tx"><div class="h">Playing media</div><div class="d">When you switch to another Space.</div></div><div class="dd">Follows me {ic("chevd", 14)}</div></div>'
                    '<div class="srw child new"><div class="tx"><div class="h">Paused media</div><div class="d">Videos you paused, even after their tab goes to sleep.</div></div>'
                    '<div class="seg"><span class="on">Stays in its Space</span><span>Follows me</span></div></div>'
                    f'<div class="srw child new"><div class="tx"><div class="h">Keep paused media</div><div class="d">So you can pick up where you left off.</div></div><div class="dd">Until dismissed {ic("chevd", 14)}</div></div>'
                    f'</div>{menu}</div>')
            grid.append(f"<div>{body}</div>")
    parts.append('<div style="display:grid;grid-template-columns:repeat(2,660px);gap:26px 28px">' + "".join(grid) + "</div>")
    parts.append('<div class="motion"><b>Keep paused media:</b> Until dismissed (default) · For 1 hour · For 1 day · Don\'t keep. '
                 '<b>Config keys:</b> <code>media.hide_when_watching = true</code>, <code>media.playing_elsewhere = "follow" | "stay" | "pause"</code>, '
                 '<code>media.paused_elsewhere = "stay" | "follow"</code>, <code>media.keep_paused = "dismissed" | "1h" | "1d" | "off"</code>. '
                 'The four child rows dim when the mini player is off, except <b>Playing media</b>, whose Pauses still matters then. '
                 '<b>Paused media</b> dims when Keep paused media is Don\'t keep (nothing paused stays to place).</div>')
    return page("RAV-62 settings", "".join(parts))


def page(title, body):
    return (f"<!doctype html><html><head><meta charset='utf-8'><title>{esc(title)}</title><style>{CSS}</style></head>"
            f"<body>{body}<script>document.documentElement.dataset.size=document.body.offsetWidth+'x'+document.body.offsetHeight</script></body></html>")


def main():
    files = {"design.html": sheet_design(), "funnel-variations.html": sheet_variations(), "settings.html": sheet_settings()}
    for name, text in files.items():
        with open(os.path.join(OUT, name), "w") as fh:
            fh.write(text)
        print("wrote", name)


if __name__ == "__main__":
    main()
