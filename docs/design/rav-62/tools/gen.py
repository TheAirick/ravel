#!/usr/bin/env python3
"""RAV-62 round 3 mockup generator: the subtle funnel (card-radius fillets) only while media plays,
Space chips and coloured strip dots for the stack.

Design tool only, not product code. Writes static HTML sheets into docs/design/rav-62/; render.sh
turns them into 2x PNGs with a headless browser. Geometry and colours come from shell/qml/Theme.qml,
MiniMediaPlayer.qml and SpaceSwitcher.qml at default density: sidebar 308, padding 8, rows 34,
player 40 / 124 (radius 12), tray spacing 5, strip 28, dots 6 (active 16 x 6 in a 22 slot, others
in 14 slots, slot spacing 4, centred). Rounds 1 and 2 live in round-1/ and round-2/ with their own generators.
"""
import html
import math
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



# ---------------------------------------------------------------- the funnel (round 3: Erik picked SUBTLE)
# The shoulders are concave fillets with the card's own corner radius R (Theme: the player card's 12, the
# card corner turned inside out): a quarter circle from the bottom edge down into a thin stem, which then
# tapers to a round tip. stem: neck width where the fillets end; neck: width at the tip; rest_gap: how far
# the tip stops above the dot's top edge at rest (hover reaches the dot's centre); tint / rim: accent alpha
# the glass and the 1 px rim reach at the tip (at rest they run at 70 % / 75 %).
FUNNEL = dict(stem=4.0, neck=2.5, sweep=90.0, rest_gap=7, tint=.28, rim=.40)
W = 292           # card width (sidebar 308 - 2 x 8)
R = 12            # card radius, and the fillet radius
GAP_PLAIN = 6     # tray -> strip, today
GAP_FUNNEL = 12   # tray -> strip while the front card is from another Space (the card lifts 6 px)
DOT_Y = 14        # dot centre inside the 28 px strip
MOUTH = FUNNEL["stem"] + 2 * R   # 28 px of the card's edge at full width

_uid = [0]


def uid():
    _uid[0] += 1
    return f"g{_uid[0]}"


def bezier(x1, y1, x2, y2):
    """CSS / QML cubic-bezier easing as a function of t in [0, 1]."""
    def at(t, a, b):
        return 3 * a * t * (1 - t) ** 2 + 3 * b * t * t * (1 - t) + t ** 3
    def f(x):
        if x <= 0:
            return 0.0
        if x >= 1:
            return 1.0
        lo, hi = 0.0, 1.0
        for _ in range(40):
            mid = (lo + hi) / 2
            if at(mid, x1, x2) < x:
                lo = mid
            else:
                hi = mid
        return at((lo + hi) / 2, y1, y2)
    return f


EASE = {
    "emilEaseOut": bezier(0.22, 1.0, 0.36, 1.0), "drawerCurve": bezier(0.32, 0.72, 0.0, 1.0),
    "hideCurve": bezier(0.14, 0.0, 0.53, 1.0), "easeInOutCurve": bezier(0.4, 0.0, 0.2, 1.0),
    "leaveCurve": bezier(0.0, 0.0, 0.58, 1.0),
}


def seg(t, start, dur, curve):
    return EASE[curve](min(max((t - start) / dur, 0.0), 1.0))


def funnel_geom(h, d, dot_x, reach="rest", mouth=1.0, neck=1.0, mouth_x=None):
    """Control points. h = card height, d = card bottom -> dot centre; mouth / neck = growth 0..1."""
    F = FUNNEL
    phi = math.radians(F["sweep"] * max(mouth, 0.001))
    half = F["stem"] / 2
    sx, sy = R * math.sin(phi), R * (1 - math.cos(phi))
    lo = R + half + R + 2          # the mouth never reaches into the card's own corners
    mx = dot_x if mouth_x is None else mouth_x
    cx = min(max(mx, lo), W - lo)
    ey = h + sy
    full = h + d if reach == "hover" else h + d - 3 - F["rest_gap"]
    ht = half + (F["neck"] / 2 - half) * neck          # tip half width: stem -> neck as it pours
    bottom = ey + max(full - ey, 0.0) * neck
    ty = max(ey, bottom - ht)
    tx = cx + (dot_x - cx) * neck
    return dict(cx=cx, half=half, sx=sx, ey=ey, phi=phi, tx=tx, ty=ty, ht=ht, h=h)


def funnel_curves(g):
    """From the right fillet's start, down the right side, round tip, up the left side, to the left fillet's end."""
    cx, half, sx, ey, phi, tx, ty, ht, h = (g[k] for k in ("cx", "half", "sx", "ey", "phi", "tx", "ty", "ht", "h"))
    k = max(ty - ey, 0.0) * 0.5
    c, s = math.cos(phi), math.sin(phi)
    rx, lx = cx + half, cx - half
    return (f"L{rx+sx:.2f},{h} A{R},{R} 0 0 0 {rx:.2f},{ey:.2f} "
            f"C{rx-c*k:.2f},{ey+s*k:.2f} {tx+ht:.2f},{ty-k:.2f} {tx+ht:.2f},{ty:.2f} "
            f"A{ht:.2f},{ht:.2f} 0 0 1 {tx-ht:.2f},{ty:.2f} "
            f"C{tx-ht:.2f},{ty-k:.2f} {lx+c*k:.2f},{ey+s*k:.2f} {lx:.2f},{ey:.2f} "
            f"A{R},{R} 0 0 0 {lx-sx:.2f},{h} ")


def card_outline(h, g=None):
    p = f"M{R},0 H{W-R} A{R},{R} 0 0 1 {W},{R} V{h-R} A{R},{R} 0 0 1 {W-R},{h} "
    if g:
        p += funnel_curves(g)
    p += f"L{R},{h} A{R},{R} 0 0 1 0,{h-R} V{R} A{R},{R} 0 0 1 {R},0 Z"
    return p


def funnel_svg(theme, h, f=None, hovered=False, fill_rgba=None):
    """The card's glass as one SVG shape: rounded rect, plus the funnel neck when f is given.
    f = dict(d, dot_x, space, reach, mouth, neck, mouth_x, alpha)."""
    fill = fill_rgba or CARD_FILL[theme]
    stroke = (STROKE_HOVER if hovered else STROKE)[theme]
    if not f or f.get("mouth", 1) <= 0:
        return (f'<svg class="glass" width="{W}" height="{h}" viewBox="0 0 {W} {h}"><path d="{card_outline(h)}" fill="{rgba(fill)}" '
                f'stroke="{rgba(stroke)}" stroke-width="1" transform="translate(.5 .5) scale({(W-1)/W:.5f} {(h-1)/h:.5f})"/></svg>')
    acc = ACCENT[theme][f["space"]]
    g = funnel_geom(h, f["d"], f["dot_x"], f.get("reach", "rest"), f.get("mouth", 1.0), f.get("neck", 1.0), f.get("mouth_x"))
    hover = f.get("reach") == "hover"
    grown = f.get("neck", 1.0) * f.get("alpha", 1.0)
    tint = FUNNEL["tint"] * (1.0 if hover else 0.7) * grown
    rim = FUNNEL["rim"] * (1.0 if hover else 0.75) * grown
    tip = g["ty"] + g["ht"]
    total = max(h + f["d"] + 8, tip + 8)
    a, b = uid(), uid()
    edge = h / tip
    if f.get("alpha", 1.0) < 1.0:   # reduced motion: the flat card, with the full-length neck faded over it
        neck_only = "M" + funnel_curves(g)[1:] + "Z"
        return (f'<svg class="glass" width="{W}" height="{total:.0f}" viewBox="0 0 {W} {total:.0f}"><defs>'
                f'<linearGradient id="{a}" gradientUnits="userSpaceOnUse" x1="0" y1="{h}" x2="0" y2="{tip:.2f}">'
                f'<stop offset="0" stop-color="{rgba(fill)}"/><stop offset="1" stop-color="{hexa(acc, FUNNEL["tint"]*.7)}"/></linearGradient></defs>'
                f'<path d="{card_outline(h)}" fill="{rgba(fill)}" stroke="{rgba(stroke)}" stroke-width="1" '
                f'transform="translate(.5 .5) scale({(W-1)/W:.5f} {(h-1)/h:.5f})"/>'
                f'<g opacity="{f["alpha"]:.2f}"><path d="{neck_only}" fill="url(#{a})" transform="translate(.5 0)"/>'
                f'<path d="{neck_only[:-1]}" fill="none" stroke="{hexa(acc, FUNNEL["rim"]*.75)}" stroke-width="1" transform="translate(.5 .5)"/></g></svg>')
    return (f'<svg class="glass" width="{W}" height="{total:.0f}" viewBox="0 0 {W} {total:.0f}"><defs>'
            f'<linearGradient id="{a}" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="0" y2="{tip:.2f}">'
            f'<stop offset="0" stop-color="{rgba(fill)}"/><stop offset="{edge:.4f}" stop-color="{rgba(fill)}"/>'
            f'<stop offset="1" stop-color="{hexa(acc, tint)}"/></linearGradient>'
            f'<linearGradient id="{b}" gradientUnits="userSpaceOnUse" x1="0" y1="0" x2="0" y2="{tip:.2f}">'
            f'<stop offset="0" stop-color="{rgba(stroke)}"/><stop offset="{edge:.4f}" stop-color="{rgba(stroke)}"/>'
            f'<stop offset="1" stop-color="{hexa(acc, max(rim, stroke[3]))}"/></linearGradient></defs>'
            f'<path d="{card_outline(h, g)}" fill="url(#{a})" stroke="url(#{b})" stroke-width="1" '
            f'transform="translate(.5 .5) scale({(W-1)/W:.5f} 1)"/></svg>')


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
/* round 3 */
.chip { height: 18px; border-radius: 9px; padding: 0 7px 0 6px; display: inline-flex; align-items: center; gap: 5px; flex: none;
  background: rgba(var(--ink),.07); font-size: 10.5px; font-weight: 600; color: var(--t2); max-width: 96px; white-space: nowrap; overflow: hidden; }
.chip i { width: 6px; height: 6px; border-radius: 3px; background: var(--sa); flex: none; }
.chip.c { padding: 0; width: 18px; justify-content: center; }
.ucard { height: 34px; border-radius: 10px; display: flex; align-items: center; gap: 8px; padding: 0 7px 0 6px; flex: none; position: relative;
  background: var(--cardLo); box-shadow: inset 0 0 0 1px var(--stroke); overflow: hidden; }
.ucard.hov { background: rgba(var(--ink),.11); box-shadow: inset 0 0 0 1px var(--strokeHover); }
.ucard .art { width: 22px; height: 22px; border-radius: 5px; }
.ucard .title { font-size: 11.5px; font-weight: 500; flex: 1; min-width: 0; }
.ucard .eq { color: var(--t3); display: grid; place-items: center; flex: none; }
.ucard.paused .title { color: var(--t2); }
.ucard.paused .art { opacity: .7; }
.layer { display: flex; align-items: center; gap: 8px; flex: 1; min-width: 0; height: 100%; }
.ghost { position: absolute; left: 6px; right: 7px; top: 0; bottom: 0; }
.cghost { position: absolute; left: 0; right: 0; top: 0; }
.mini { position: relative; width: 308px; border-radius: 12px; overflow: hidden; background: var(--wall);
  box-shadow: 0 0 0 1px rgba(255,255,255,.06), 0 14px 34px rgba(0,0,0,.45); }
.mini .sbm { background: var(--glass); padding: 14px 8px 4px; }
.frames { display: grid; gap: 14px 18px; margin-bottom: 22px; }
.frame .lab { font-size: 11.5px; font-weight: 600; margin: 0 0 6px 2px; color: rgba(255,255,255,.88); }
.frame .lab span { font-weight: 400; color: rgba(255,255,255,.5); margin-left: 5px; }
.frame .sub { font-size: 10.5px; color: rgba(255,255,255,.5); margin: 6px 2px 0; line-height: 1.45; }
.gantt { position: relative; width: 1000px; margin: 2px 0 26px 2px; font-size: 10.5px; color: rgba(255,255,255,.6); }
.gantt .ln { position: relative; height: 22px; }
.gantt .ln .nm { position: absolute; left: 0; top: 4px; width: 150px; color: rgba(255,255,255,.75); }
.gantt .ln .bar { position: absolute; top: 3px; height: 15px; border-radius: 4px; padding: 0 6px; line-height: 15px; white-space: nowrap;
  font-family: "JetBrains Mono","DejaVu Sans Mono",monospace; font-size: 9.5px; color: #0b0c10; }
.gantt .axis { position: relative; height: 16px; border-top: 1px solid rgba(255,255,255,.12); margin-left: 150px; }
.gantt .axis span { position: absolute; top: 3px; transform: translateX(-50%); font-variant-numeric: tabular-nums; color: rgba(255,255,255,.4); }
.legend { display: grid; grid-template-columns: repeat(2, 1fr); gap: 18px 28px; margin: 4px 0 22px; }
.lg { border-radius: 12px; padding: 14px 16px 12px; }
.lg .sw { display: flex; gap: 14px; }
.lg .it { width: 150px; }
.lg .box { height: 64px; border-radius: 10px; background: var(--glass); position: relative; box-shadow: inset 0 0 0 1px var(--canvasRim); }
.lg .box .z { position: absolute; left: 50%; top: 50%; width: 30px; height: 20px; margin: -10px 0 0 -15px; zoom: 3; }
.lg .nm { font-size: 11.5px; font-weight: 600; margin-top: 7px; color: var(--t1); }
.lg .ds { font-size: 10.5px; color: var(--t2); margin-top: 2px; line-height: 1.4; }
.lg .z .dot { top: 7px; }
.lg .z .dot.lit { top: 6px; }
.ring { position: absolute; width: 12px; height: 12px; border-radius: 6px; border: 1.5px solid; box-sizing: border-box; }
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


# ---------------------------------------------------------------- strip: dot states


def media_tint(theme, acc):
    """Round 3: a Space with media playing in it. The Space's colour on the plain 6 px dot: no ring, no pulse."""
    return hexa(acc, .75 if theme == "dark" else .80)


def strip_html(theme, spaces, active, lit=(), tint=()):
    c = dot_layout(spaces, active)
    out = ['<div class="strip">']
    for s in spaces:
        acc = ACCENT[theme][s]
        if s == active:
            out.append(f'<div class="dot on" style="--sa:{acc};left:{c[s]-8}px;width:16px"></div>')
        elif s in lit:
            out.append(f'<div class="dot lit" style="--sa:{acc};left:{c[s]-4}px;width:8px"></div>')
        elif s in tint:
            out.append(f'<div class="dot" style="background:{media_tint(theme, acc)};left:{c[s]-3}px;width:6px"></div>')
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


def mini(theme, tray, strip, gap):
    """Just the sidebar's bottom (tray + strip), for motion frames."""
    return (f'<div class="mini t-{theme}"><div class="sbm"><div class="bottom" style="margin:0">'
            f'<div class="tray">{tray}</div><div style="height:{gap}px"></div>{strip}</div></div></div>')


def panel(title, sub, body, note):
    return (f'<div class="panel"><div class="cap">{esc(title)}<span>{esc(sub)}</span></div>{body}'
            f'<div class="note">{note}</div></div>')


# ---------------------------------------------------------------- cards

LUCIDE["eq"] = ('<path d="M2 10v3"/><path d="M6 6v11"/><path d="M10 3v18"/><path d="M14 8v7"/>'
                '<path d="M18 5v13"/><path d="M22 10v3"/>')


def chip(theme, m, compact=False, op=1.0):
    st = f'--sa:{ACCENT[theme][m["space"]]}' + (f';opacity:{op:.2f}' if op < 1 else "")
    if compact:
        return f'<span class="chip c" style="{st}" title="{esc(m["space"])}"><i></i></span>'
    return f'<span class="chip" style="{st}"><i></i>{esc(m["space"])}</span>'


def time_of(m):
    return f'<div class="time">-{fmt(m["dur"]-m["pos"])}</div>'


def card_inner(theme, m, expanded, playing, pip, trailing, space_line):
    out = [f'<div class="hdr"><div class="art" style="background:{m["art"]}"></div><div class="tt"><div class="title">{esc(m["title"])}</div>']
    if expanded:
        if space_line:
            out.append(f'<div class="artist"><i></i><span class="sp">{esc(m["space"])}</span><span>·</span><span>{esc(m["artist"])}</span></div>')
        else:
            out.append(f'<div class="artist">{esc(m["artist"])}</div>')
    out.append("</div>")
    out.append(f'<div class="xbtn">{ic("x")}</div>' if expanded else (trailing if trailing is not None else time_of(m)))
    out.append("</div>")
    if expanded:
        frac = m["pos"] / m["dur"] * 100
        out.append(f'<div class="seek"><span class="tm">{fmt(m["pos"])}</span><div class="track"><i style="width:{frac:.1f}%"></i>'
                   f'<b style="left:{frac:.1f}%"></b></div><span class="tm r">{fmt(m["dur"])}</span></div>')
        out.append(f'<div class="ctl"><div class="b l">{ic("vol")}</div><div class="b">-15</div><div class="pp">{ic("pause" if playing else "play")}</div>'
                   f'<div class="b">+15</div><div class="{"b r on" if pip else "b r"}">{ic("pip")}</div></div>')
        out.append(f'<div class="volr">{ic("vollow")}<div class="track"><i style="width:72%"></i></div>{ic("vol")}</div>')
    return "".join(out)


def card(theme, m, *, expanded=False, dim=False, playing=True, pip=False, trailing=None, space_line=False,
         funnel=None, wa=None, ghost=None):
    """The front card. funnel = dict(d, dot_x, space, reach, mouth, neck, mouth_x, alpha) or None.
    ghost = (m2, a, trailing2): m2's content cross-fading in over m's (a = 0..1), for swap frames."""
    acc = ACCENT[theme][m["space"]]
    wa = wa or ACCENT[theme]["Personal"]
    h = 124 if expanded else 40
    svg = funnel_svg(theme, h, funnel, hovered=expanded)
    cls = "card" + (" exp" if expanded else "") + (" dim" if dim else "")
    inner = card_inner(theme, m, expanded, playing, pip, trailing, space_line)
    if ghost:
        m2, a, tr2 = ghost
        inner = (f'<div style="opacity:{1-a:.2f};transform:translateY({-5*a:.1f}px)">{inner}</div>'
                 f'<div class="cghost" style="--sa:{ACCENT[theme][m2["space"]]};opacity:{a:.2f};transform:translateY({5*(1-a):.1f}px)">'
                 f'{card_inner(theme, m2, expanded, True, False, tr2, space_line)}</div>')
    return f'<div class="{cls}" style="--sa:{acc};--wa:{wa}">{svg}{inner}</div>'


def ucard_inner(theme, m, playing, compact_chip=False):
    eq = f'<span class="eq">{ic("eq", 12)}</span>' if playing else ""
    return (f'<div class="art" style="background:{m["art"]}"></div><div class="title">{esc(m["title"])}</div>'
            f'{eq}{chip(theme, m, compact_chip)}')


def ucard(theme, m, playing=True, hov=False, ghost=None):
    """An upper card of the fanned stack: 34 px, art 22, title, a playing glyph, the Space chip. Never a funnel."""
    cls = "ucard" + (" hov" if hov else "") + ("" if playing else " paused")
    inner = ucard_inner(theme, m, playing)
    if ghost:
        m2, a, p2 = ghost
        cls2 = "" if p2 else " paused"
        return (f'<div class="{cls}"><div class="layer" style="opacity:{1-a:.2f};transform:translateY({5*a:.1f}px)">{inner}</div>'
                f'<div class="ghost layer{cls2}" style="opacity:{a:.2f};transform:translateY({-5*(1-a):.1f}px)">{ucard_inner(theme, m2, p2)}</div></div>')
    return f'<div class="{cls}">{inner}</div>'


def peeks():
    return '<div class="peek p2"></div><div class="peek"></div>'


def count(n):
    return f'<span class="count">{n}</span>'


V, M, T, F = MEDIA["video"], MEDIA["music"], MEDIA["talk"], MEDIA["far"]
D_FUNNEL = GAP_FUNNEL + DOT_Y   # front card bottom -> dot centre while the card is lifted


def fun(spaces, active, m, reach="rest", **kw):
    c = dot_layout(spaces, active)
    return dict(d=D_FUNNEL, dot_x=c[m["space"]], space=m["space"], reach=reach, **kw)


# ---------------------------------------------------------------- sheet 1: the design


def design_panels(theme):
    P = []
    S4, Pn = SPACES4, "Personal"
    P.append(panel("1 · Rest", "music from this Space, playing",
        window(theme, card(theme, M), strip_html(theme, S4, Pn), GAP_PLAIN),
        "Media from the Space you're in looks exactly like today's player. <b>No funnel, no chip</b>, the strip untouched."))
    P.append(panel("2 · Other Space, playing", "a video plays in Test",
        window(theme, card(theme, V, funnel=fun(S4, Pn, V)), strip_html(theme, S4, Pn, tint=("Test",)), GAP_FUNNEL),
        "The card's bottom edge curves down into a <b>thin glass neck</b> through two fillets with the card's own 12 px corner radius. "
        "It stops 7 px above Test's dot, which wears <b>Test's colour</b> while something plays there."))
    P.append(panel("3 · Other Space, hover", "the neck reaches the dot",
        window(theme, card(theme, V, expanded=True, space_line=True, funnel=fun(S4, Pn, V, "hover")),
               strip_html(theme, S4, Pn, lit=("Test",)), GAP_FUNNEL),
        "On hover the card opens and the neck reaches down into the dot, which grows to 8 px with a soft glow. The second line names the Space."))
    P.append(panel("4 · Other Space, paused", "you paused it from the player",
        window(theme, card(theme, V, playing=False, trailing=chip(theme, V) + time_of(V)), strip_html(theme, S4, Pn), GAP_FUNNEL),
        "<b>No funnel while paused.</b> A Space chip says where it's from, and Test's dot goes back to plain. "
        "Press play and the funnel grows back out of the card (see funnel-motion.png)."))
    P.append(panel("5 · A dot far to the side", "nine Spaces, the video lives in Studio",
        window(theme, card(theme, F, expanded=True, space_line=True, funnel=fun(SPACES9, Pn, F, "hover")),
               strip_html(theme, SPACES9, Pn, lit=("Studio",)), GAP_FUNNEL),
        "The mouth slides along the card's edge until it sits over the dot. Only a dot beyond the card's rounded corner "
        "makes the neck <b>lean</b> (the mouth never enters the corner)."))
    P.append(panel("6 · Two or more: the stack", "three things playing or paused",
        window(theme, peeks() + card(theme, V, trailing=count(3) + time_of(V), funnel=fun(S4, Pn, V)),
               strip_html(theme, S4, Pn, tint=("Test", "Work")), GAP_FUNNEL),
        "Only the front card funnels. The others peek behind it, with a count. Work's dot is coloured too: "
        "a talk is playing there. Every stacked state is in <b>stacked.png</b>."))
    P.append(panel("7 · Sleeping", "back in Test an hour later (default)",
        window(theme, card(theme, V, expanded=True, dim=True, playing=False, wa=ACCENT[theme]["Test"]), strip_html(theme, S4, "Test"), GAP_PLAIN),
        "Paused media <b>waits in its own Space</b>: dimmed (no sleep marker), spot saved. Play wakes the tab and carries on from 14:02. It's home, so no funnel and no chip."))
    P.append(panel("8 · Sleeping, \"Paused media: follows me\"", "the same video, seen from Personal",
        window(theme, card(theme, V, dim=True, playing=False, trailing=chip(theme, V) + time_of(V)), strip_html(theme, S4, Pn), GAP_FUNNEL),
        "With that setting, paused and sleeping media follow you too. Not playing, so <b>no funnel</b>: the dimmed card carries the chip."))
    P.append(panel("9 · Picture-in-Picture", "the video is popped out, you stay in Personal",
        window(theme, card(theme, V, expanded=True, space_line=True, pip=True, funnel=fun(S4, Pn, V, "hover")),
               strip_html(theme, S4, Pn, lit=("Test",)), GAP_FUNNEL, pip=V),
        "PiP is lit while the video is out. It's playing, so the funnel shows where it lives. <b>Pauses</b> for Space switches never pauses PiP."))
    return P


MOTION_DESIGN = """<b>Motion in short</b> (every frame and the timing chart are in <b>funnel-motion.png</b>).
<b>Grows</b> when the front card's media starts playing in another Space: the chip fades out (<code>Motion.rowFadeOut</code>, 120) while the <b>mouth opens first</b>: the two fillets sink from the flat edge into their full 12 px curve on <code>Motion.quick</code> (140, <code>emilEaseOut</code>).
After <code>Motion.rowFadeDelay</code> (50) the <b>neck pours</b> down to its rest point on <code>Motion.peekGrow</code> (205, <code>drawerCurve</code>) and the Space's tint fades in on <code>Motion.rowFadeIn</code> (140). Done at 255 ms.
<b>Retracts</b> 300 ms after a pause (so a seek or track change never flickers it): the <b>neck draws up first</b> on <code>Motion.rowFold</code> (200, <code>hideCurve</code>), the mouth flattens from 120 ms on <code>Motion.quick</code> (<code>easeInOutCurve</code>), the chip fades in after it on <code>Motion.rowFadeIn</code>. Done at 260 ms (chip at 400).
<b>Reaches</b> on hover: the tip travels into the dot on <code>Motion.quick</code>; the dot grows 6 → 8 px. <b>Swaps</b> in a stack: the tip glides to the new dot on <code>Motion.tabHoverGlide</code> (95, <code>emilEaseOut</code>), the mouth one <code>Motion.staggerStep</code> (14) behind.
<b>Dots</b> change colour on <code>Motion.fade(240)</code>. The card's 6 px lift happens only when other-Space media becomes the front card (<code>Motion.rowGrow</code>), never on play or pause, so nothing above it moves.
<b>Reduced motion</b>: the neck appears and disappears at full length with a fade (<code>Motion.fade(150)</code>), no growth, no glide. <b>Off</b>: instant."""


def sheet_design():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · ROUND 3</span><span class="t">The player funnels into its Space, only while it plays</span></div>',
             '<div class="sheetsub">Erik\'s picks: the <b>subtle</b> funnel, with shoulders that are the card\'s own <b>12 px corner turned inside out</b>, '
             'and a funnel <b>only while media plays</b> in another Space. Paused media from another Space carries a <b>Space chip</b> instead. '
             'A Space\'s dot in the strip wears its colour while something plays there. Default density, sidebar 308 px, 1×.</div>']
    for theme in ("dark", "light"):
        P = design_panels(theme)
        parts.append(f'<div class="band">{theme}</div>')
        parts.append(f'<div class="grid">{"".join(P[0:3])}</div><div class="grid">{"".join(P[3:6])}</div><div class="grid">{"".join(P[6:9])}</div>')
    parts.append(f'<div class="motion">{MOTION_DESIGN}</div>')
    return page("RAV-62 round 3 design", "".join(parts))


# ---------------------------------------------------------------- sheet 2: stacked cards


def stacked_states(theme):
    S4, Pn = SPACES4, "Personal"
    st = []
    st.append(("A · Rest", "front: Test video, playing",
        window(theme, peeks() + card(theme, V, trailing=count(3) + time_of(V), funnel=fun(S4, Pn, V)),
               strip_html(theme, S4, Pn, tint=("Test", "Work")), GAP_FUNNEL),
        "Only the front card funnels. Test and Work wear their colour in the strip: both have something playing."))
    st.append(("B · Hover", "pointing at the front card",
        window(theme, ucard(theme, M, playing=False) + ucard(theme, T) + card(theme, V, expanded=True, space_line=True, funnel=fun(S4, Pn, V, "hover")),
               strip_html(theme, S4, Pn, lit=("Test",), tint=("Work",)), GAP_FUNNEL),
        "The stack fans upward. Upper cards are 34 px rows with a <b>Space chip</b>, never a funnel. Playing ones show a small sound glyph; paused ones are dimmed."))
    st.append(("C · Pointing at an upper card", "the Work talk",
        window(theme, ucard(theme, M, playing=False) + ucard(theme, T, hov=True) + card(theme, V, expanded=True, space_line=True, funnel=fun(S4, Pn, V)),
               strip_html(theme, S4, Pn, lit=("Work",), tint=("Test",)), GAP_FUNNEL),
        "The card highlights and <b>its Space's dot lights</b> (chip + dot, no line). The front funnel steps back to its rest length so only one dot is lit. Nothing moves until you click."))
    st.append(("D · After the click", "the talk comes to the front",
        window(theme, ucard(theme, M, playing=False) + ucard(theme, V) + card(theme, T, expanded=True, space_line=True, funnel=fun(S4, Pn, T)),
               strip_html(theme, S4, Pn, tint=("Test", "Work")), GAP_FUNNEL),
        "The two swap places: the talk takes the front and its funnel now runs to Work; the Test video moves up with its chip. Frames below."))
    st.append(("E · Front card paused, other Space", "you paused the Test video from the player",
        window(theme, peeks() + card(theme, V, playing=False, trailing=chip(theme, V, compact=True) + count(3) + time_of(V)),
               strip_html(theme, S4, Pn, tint=("Work",)), GAP_FUNNEL),
        "No funnel while paused, so the <b>front card shows the chip</b> (compact: just the dot, since the count is there too). Test's dot goes plain; Work's talk still plays."))
    st.append(("F · Front card from this Space", "your music, with others fanned",
        window(theme, ucard(theme, V) + ucard(theme, T) + card(theme, M, expanded=True),
               strip_html(theme, S4, Pn, tint=("Test", "Work")), GAP_PLAIN),
        "Your own Space's media gets <b>no funnel and no chip</b>; it's home. The others carry chips and their dots are coloured."))
    return st


def swap_frames(theme):
    S4, Pn = SPACES4, "Personal"
    c = dot_layout(S4, Pn)
    fr = []
    for t in (0, 20, 160):
        a = seg(t, 0, 160, "emilEaseOut")                  # content cross-fade, Motion.ms(160) = mediaSwitch
        tip = seg(t, 0, 95, "emilEaseOut")                 # tabHoverGlide
        mth = seg(t, 14, 95, "emilEaseOut")                # mouth one staggerStep behind
        tx = c["Test"] + (c["Work"] - c["Test"]) * tip
        mx = c["Test"] + (c["Work"] - c["Test"]) * mth
        f = dict(d=D_FUNNEL, dot_x=tx, mouth_x=mx, space="Work" if tip > .5 else "Test", reach="rest")
        if t == 0:
            tray = ucard(theme, M, playing=False) + ucard(theme, T, hov=True) + card(theme, V, expanded=True, space_line=True, funnel=f)
            strip = strip_html(theme, S4, Pn, lit=("Work",), tint=("Test",))
        elif t >= 160:
            tray = ucard(theme, M, playing=False) + ucard(theme, V) + card(theme, T, expanded=True, space_line=True, funnel=f)
            strip = strip_html(theme, S4, Pn, tint=("Test", "Work"))
        else:
            tray = (ucard(theme, M, playing=False) + ucard(theme, T, ghost=(V, a, True))
                    + card(theme, V, expanded=True, space_line=True, funnel=f, ghost=(T, a, None)))
            strip = strip_html(theme, S4, Pn, tint=("Test", "Work"))
        lab = {0: "click", 20: "20 ms", 160: "160 ms · done"}[t]
        sub = {0: "Pointing at the talk; Work's dot is lit.",
               20: f"Contents cross-fade and slide 5 px past each other ({a*100:.0f} %); the funnel's tip glides toward Work ({tip*100:.0f} %), the mouth just behind.",
               160: "Swapped. The pointer is still over the upper card, now the Test video: no dot lights until the pointer moves."}[t]
        fr.append(f'<div class="frame"><div class="lab">{lab}</div>{mini(theme, tray, strip, GAP_FUNNEL)}<div class="sub">{sub}</div></div>')
    return fr


def dot_legend(theme):
    acc, acc2 = ACCENT[theme]["Test"], ACCENT[theme]["Work"]
    agent = f"color-mix(in srgb, {acc2} 78%, #38BDF8)"
    items = [
        ("Idle", "Today's dot: ink α0.35.", '<div class="dot" style="left:12px;width:6px"></div>'),
        ("Media playing", f"The Space's colour, α{0.75 if theme == 'dark' else 0.80:.2f}. Same 6 px, no ring, no pulse.",
         f'<div class="dot" style="background:{media_tint(theme, acc)};left:12px;width:6px"></div>'),
        ("Pointed at", "Hover a card or its funnel: 8 px, full colour, soft glow. Hover only.",
         f'<div class="dot lit" style="--sa:{acc};left:11px;width:8px"></div>'),
        ("Current Space", "The 16 × 6 pill in its colour, as today. Never tinted further.",
         f'<div class="dot on" style="--sa:{ACCENT[theme]["Personal"]};left:7px;width:16px"></div>'),
        ("Assistant working (today)", "For contrast: tinted dot plus a pulsing 12 px ring. Wins over the media tint.",
         f'<div class="ring" style="border-color:{agent};opacity:.55;left:9px;top:4px"></div><div class="dot" style="background:{agent};left:12px;width:6px"></div>'),
    ]
    cells = "".join(f'<div class="it"><div class="box"><div class="z">{z}</div></div><div class="nm">{n}</div><div class="ds">{d}</div></div>'
                    for n, d, z in items)
    return f'<div class="lg t-{theme}" style="background:var(--wall)"><div class="sw">{cells}</div></div>'


def sheet_stacked():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · ROUND 3</span><span class="t">Two or more at once: the stack, with chips instead of strands</span></div>',
             '<div class="sheetsub">Only the <b>front card</b> funnels, and only while it plays media from another Space. Upper cards carry a <b>Space chip</b> '
             '(the Space\'s colour dot and name). In the strip, a Space\'s dot wears its colour while media plays there, so chip and dot point at the same place. '
             'Pointing at a card lights its dot; clicking it swaps it to the front. Dark on the left of each pair, light on the right.</div>']
    D, L = stacked_states("dark"), stacked_states("light")
    for i in range(0, 6, 2):
        parts.append('<div class="grid" style="grid-template-columns:repeat(4,448px)">')
        for k in (i, i + 1):
            for (cap, sub, body, note) in (D[k], L[k]):
                parts.append(panel(cap, sub, body, note))
        parts.append("</div>")
    parts.append('<div class="band">Swap: click an upper card (C → D)</div>')
    parts.append('<div class="frames" style="grid-template-columns:repeat(6,308px)">' + "".join(swap_frames("dark") + swap_frames("light")) + "</div>")
    parts.append('<div class="band">The strip\'s dot states, 3× (left dark, right light)</div>')
    parts.append(f'<div class="legend">{dot_legend("dark")}{dot_legend("light")}</div>')
    parts.append('<div class="motion"><b>Rules.</b> Front card: funnel when it\'s from another Space <i>and</i> playing; chip when it\'s from another Space and paused or asleep '
                 '(compact dot-only chip when the count is shown); neither when it\'s from your Space or an Essential. Upper cards: always a chip (also for your own Space, so the column reads evenly), '
                 'never a funnel. Chip: 18 px, ink α0.07, 6 px dot, name 10.5/600, at most 96 px wide (the name elides); just the dot when the card is narrower than 240 px. '
                 'Dot colour: only while something in that Space is <b>playing</b> (not paused, not asleep), never for a Sandboxed or the Automation Space, never for the Space you\'re in (its pill already has the colour). '
                 '<b>Motion:</b> fan-out <code>Motion.listMove</code> (220, <code>snappyCurve</code>) + <code>Motion.staggerStep</code>; pointed card fill <code>Motion.quick</code>; '
                 'dot lights on <code>Motion.quick</code>, colour changes on <code>Motion.fade(240)</code>; swap: content cross-fade with a 5 px slide on <code>Motion.ms(160)</code> '
                 '<code>emilEaseOut</code>, funnel tip glides on <code>Motion.tabHoverGlide</code> (95), mouth one <code>staggerStep</code> behind. '
                 'If the new front card has no funnel (paused, or your Space), the old one retracts instead; if the old had none, the new one grows (funnel-motion.png). Reduced motion: cross-fade only, no slide, no glide.</div>')
    return page("RAV-62 round 3 stacked", "".join(parts))


# ---------------------------------------------------------------- sheet 3: funnel motion


def grow_state(t):
    return dict(mouth=seg(t, 0, 140, "emilEaseOut"), neck=seg(t, 50, 205, "drawerCurve"),
                chip=1 - seg(t, 0, 120, "leaveCurve"))


def retract_state(t):
    return dict(neck=1 - seg(t, 0, 200, "hideCurve"), mouth=1 - seg(t, 120, 140, "easeInOutCurve"),
                chip=seg(t, 260, 140, "emilEaseOut"))


def motion_frame(theme, t, s, label, sub, playing):
    S4, Pn = SPACES4, "Personal"
    f = fun(S4, Pn, V, mouth=s["mouth"], neck=s["neck"]) if s["mouth"] > 0.001 else None
    tr = (chip(theme, V, op=s["chip"]) if s["chip"] > 0.01 else "") + time_of(V)
    lit = s["neck"] > 0.5 if playing else s["neck"] > 0.5
    tint_on = ("Test",) if lit else ()
    body = mini(theme, card(theme, V, funnel=f, trailing=tr, playing=playing), strip_html(theme, S4, Pn, tint=tint_on), GAP_FUNNEL)
    return (f'<div class="frame"><div class="lab">{label}<span>{sub}</span></div>{body}'
            f'<div class="sub">mouth {s["mouth"]*100:.0f} % · neck {s["neck"]*100:.0f} % · chip {s["chip"]*100:.0f} %</div></div>')


def gantt(rows, total):
    px = 850 / total
    out = ['<div class="gantt">']
    for nm, start, dur, label, col in rows:
        out.append(f'<div class="ln"><span class="nm">{nm}</span><span class="bar" style="left:{150+start*px:.0f}px;width:{dur*px:.0f}px;background:{col}">{label}</span></div>')
    out.append('<div class="axis">' + "".join(f'<span style="left:{t*px:.0f}px">{t}</span>' for t in range(0, total + 1, 50)) + "</div></div>")
    return "".join(out)


def sheet_motion():
    parts = ['<div class="sheethead"><span class="k">RAV-62 · ROUND 3</span><span class="t">Funnel motion: grows when it plays, retracts when it pauses</span></div>',
             '<div class="sheetsub">A video in Test, seen from Personal, compact card. <b>Grow:</b> the mouth opens first (the fillets sink into the card\'s 12 px curve), '
             'then the neck pours down toward Test\'s dot, and the Space\'s tint comes with it. <b>Retract:</b> the reverse, neck first, then the mouth flattens and the chip returns. '
             'Real sizes, frames at the times shown.</div>']
    grow_t = [0, 40, 70, 100, 140, 255]
    ret_t = [0, 60, 120, 170, 220, 400]
    for theme in ("dark", "light"):
        parts.append(f'<div class="band">{theme} · grow (press play)</div><div class="frames" style="grid-template-columns:repeat(6,308px)">')
        for t in grow_t:
            parts.append(motion_frame(theme, t, grow_state(t), f"{t} ms", "paused" if t == 0 else ("done" if t == 255 else ""), True))
        parts.append("</div>")
        parts.append(f'<div class="band">{theme} · retract (pause, then a 300 ms hold)</div><div class="frames" style="grid-template-columns:repeat(6,308px)">')
        for t in ret_t:
            parts.append(motion_frame(theme, t, retract_state(t), f"{t} ms", "after the hold" if t == 0 else ("chip back" if t == 400 else ""), False))
        parts.append("</div>")
        if theme == "dark":
            parts.append(gantt([
                ("Grow · chip", 0, 120, "rowFadeOut 120", "#8a93a6"),
                ("Grow · mouth", 0, 140, "quick 140 emilEaseOut", "#7AA2F7"),
                ("Grow · neck", 50, 205, "rowFadeDelay 50 → peekGrow 205 drawerCurve", "#BB9AF7"),
                ("Grow · tint", 50, 140, "rowFadeIn 140", "#9ECE6A"),
                ("Retract · neck + tint", 0, 200, "rowFold 200 hideCurve", "#BB9AF7"),
                ("Retract · mouth", 120, 140, "quick 140 easeInOutCurve", "#7AA2F7"),
                ("Retract · chip", 260, 140, "rowFadeIn 140", "#8a93a6"),
            ], 400))
    parts.append('<div class="band">reduced motion (dark): no growth, a fade at full length</div><div class="frames" style="grid-template-columns:repeat(6,308px)">')
    for t, al in ((0, 0.0), (75, 0.5), (150, 1.0)):
        f = fun(SPACES4, "Personal", V, alpha=max(al, 0.001))
        body = mini("dark", card("dark", V, funnel=f if al > 0 else None, trailing=(chip("dark", V, op=1 - al) if al < 1 else "") + time_of(V)),
                    strip_html("dark", SPACES4, "Personal", tint=("Test",) if al >= .5 else ()), GAP_FUNNEL)
        parts.append(f'<div class="frame"><div class="lab">{t} ms<span>Motion.fade(150)</span></div>{body}<div class="sub">neck opacity {al*100:.0f} % · chip {100-al*100:.0f} %</div></div>')
    parts.append("</div>")
    parts.append('<div class="motion"><b>Spec.</b> <b>Grow</b> (media in another Space starts playing, or other-Space playing media becomes the front card): chip out on <code>Motion.rowFadeOut</code> (120); '
                 'mouth 0 → 1 on <code>Motion.quick</code> (140, <code>emilEaseOut</code>): the fillets turn from 0° to 90° of the card\'s 12 px radius, so the mouth widens from 4 to 28 px; '
                 'neck 0 → 1 after <code>Motion.rowFadeDelay</code> (50) on <code>Motion.peekGrow</code> (205, <code>drawerCurve</code>): the tip travels from the fillets\' ends to 7 px above the dot while it narrows from 4 to 2.5 px; '
                 'tint on <code>Motion.rowFadeIn</code> (140) with the neck; the dot takes its colour on <code>Motion.fade(240)</code>. '
                 '<b>Retract</b> (paused for 300 ms; a new named delay <code>mediaFunnelPauseHold</code>, not scaled, like the other dwell timers; buffering counts as playing): '
                 'neck and tint 1 → 0 on <code>Motion.rowFold</code> (200, <code>hideCurve</code>); mouth 1 → 0 from 120 ms on <code>Motion.quick</code> (<code>easeInOutCurve</code>); '
                 'chip in from 260 ms on <code>Motion.rowFadeIn</code>; dot back to plain on <code>Motion.fade(240)</code>. Playing again mid-retract reverses from where it is (one progress value per part, animated, never restarted). '
                 '<b>Hover</b> while playing: the tip reaches into the dot on <code>Motion.quick</code>. <b>Reduced motion</b>: neck at full length, opacity on <code>Motion.fade(150)</code> (≤ 150 ms), chip cross-fades with it. <b>Off</b>: instant.</div>')
    return page("RAV-62 round 3 funnel motion", "".join(parts))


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
    files = {"design.html": sheet_design(), "stacked.html": sheet_stacked(), "funnel-motion.html": sheet_motion(),
             "settings.html": sheet_settings()}
    for name, text in files.items():
        with open(os.path.join(OUT, name), "w") as fh:
            fh.write(text)
        print("wrote", name)


if __name__ == "__main__":
    main()
