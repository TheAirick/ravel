// RAV-53 mockup frame: builds the Ravel window (sidebar + web canvas) and
// runs a mockup's render(t) on a loop. Headless capture calls __render(t).
(function () {
  "use strict";

  // Lucide (ISC) icon paths on the 24 px grid, as Ravel ships them.
  const ICONS = {
    panel: '<rect x="3" y="3" width="18" height="18" rx="2"/><path d="M9 3v18"/>',
    left: '<path d="m15 18-6-6 6-6"/>',
    right: '<path d="m9 18 6-6-6-6"/>',
    reload: '<path d="M21 12a9 9 0 1 1-9-9c2.52 0 4.93 1 6.74 2.74L21 8"/><path d="M21 3v5h-5"/>',
    folder: '<path d="M20 20a2 2 0 0 0 2-2V8a2 2 0 0 0-2-2h-7.9a2 2 0 0 1-1.69-.9L9.6 3.9A2 2 0 0 0 7.93 3H4a2 2 0 0 0-2 2v13a2 2 0 0 0 2 2Z"/>',
    plus: '<path d="M5 12h14"/><path d="M12 5v14"/>',
    download: '<path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4"/><path d="m7 10 5 5 5-5"/><path d="M12 15V3"/>',
    x: '<path d="M18 6 6 18"/><path d="m6 6 12 12"/>',
    search: '<circle cx="11" cy="11" r="8"/><path d="m21 21-4.3-4.3"/>',
    more: '<circle cx="5" cy="12" r="1"/><circle cx="12" cy="12" r="1"/><circle cx="19" cy="12" r="1"/>',
    open: '<path d="M7 7h10v10"/><path d="M7 17 17 7"/>',
    split: '<rect x="3" y="3" width="18" height="18" rx="2"/><path d="M12 3v18"/>',
    pin: '<path d="M12 17v5"/><path d="M9 10.76a2 2 0 0 1-1.11 1.79l-1.78.9A2 2 0 0 0 5 15.24V16a1 1 0 0 0 1 1h12a1 1 0 0 0 1-1v-.76a2 2 0 0 0-1.11-1.79l-1.78-.9A2 2 0 0 1 15 10.76V7a1 1 0 0 1 1-1 2 2 0 0 0 0-4H8a2 2 0 0 0 0 4 1 1 0 0 1 1 1z"/>',
    file: '<path d="M15 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V7Z"/><path d="M14 2v4a2 2 0 0 0 2 2h4"/>',
    globe: '<circle cx="12" cy="12" r="10"/><path d="M12 2a14.5 14.5 0 0 0 0 20 14.5 14.5 0 0 0 0-20"/><path d="M2 12h20"/>',
  };
  function icon(name, cls) { return `<svg class="ic ${cls || ""}" viewBox="0 0 24 24">${ICONS[name]}</svg>`; }
  function el(tag, cls, html, parent) {
    const e = document.createElement(tag);
    if (cls) e.className = cls;
    if (html != null) e.innerHTML = html;
    if (parent) parent.appendChild(e);
    return e;
  }
  function fav(f) {
    return `<div class="fav" style="background:${f.c}">${f.l || ""}</div>`;
  }

  // Faux pages shown in the canvas, one per tab "variant".
  const PAGES = {
    ravel: { dot: "#7aa2f7", name: "Ravel Engineering Notes", chip: ["ARCHITECTURE · WAYLAND NATIVE", "#7aa2f7"], h1: "Composed for Linux: Inside Ravel's Native Architecture" },
    ladybird: { dot: "#e0af68", name: "Ladybird Release Notes", chip: ["ENGINE · PUBLIC ALPHA", "#e0af68"], h1: "What's new in the Ladybird public alpha" },
    wayland: { dot: "#9ece6a", name: "Wayland Protocols", chip: ["STAGING · EXT", "#9ece6a"], h1: "ext-background-effect-v1: blur behind surfaces" },
    cgroup: { dot: "#bb9af7", name: "Linux cgroup v2", chip: ["KERNEL · DOCS", "#bb9af7"], h1: "Freezing a cgroup: cgroup.freeze explained" },
    nix: { dot: "#7dcfff", name: "NixOS Manual", chip: ["NIX · FLAKES", "#7dcfff"], h1: "Pinning inputs with flake.lock" },
    blank: null,
  };
  function pageHTML(key) {
    if (key === "blank") return "";
    const p = PAGES[key] || PAGES.ravel;
    return `<div class="nav"><span class="dotc" style="background:${p.dot}"></span>${p.name}<span class="links"><span>Architecture</span><span>Engine</span><span>Wayland</span><span>Dotfiles</span></span></div>
      <span class="chip" style="color:${p.chip[1]};background:${p.chip[1]}1f;box-shadow:inset 0 0 0 1px ${p.chip[1]}55">${p.chip[0]}</span>
      <h1>${p.h1}</h1>
      <div class="meta">Ravel Contributors · December 14, 2026 · 4 min read</div>
      <div class="cards"><div class="card"><b style="color:#7aa2f7">ENGINE LAYER</b><i style="width:80%"></i><i style="width:92%"></i><i style="width:60%"></i></div>
      <div class="card"><b style="color:#9ece6a">SHELL LAYER</b><i style="width:88%"></i><i style="width:70%"></i><i style="width:82%"></i></div>
      <div class="card"><b style="color:#e0af68">CORE &amp; LIFECYCLE</b><i style="width:76%"></i><i style="width:90%"></i><i style="width:55%"></i></div></div>
      <p>Ravel pairs the upstream <a class="link" id="peekLink" href="#">Ladybird engine</a> with a translucent Qt Quick Wayland shell and a lean Rust core, built for keyboard-first workflows and dotfiles ricing.</p>
      <p>Keeping the shell decoupled means engine improvements arrive with a clean pin update while all the Linux desktop craft stays fast and modular.</p>`;
  }

  // Default row heights and the gap after each kind (RAV-4 §2.6–2.9).
  const KIND_H = { tab: 34, child: 34, folder: 34, newtab: 34, divider: 17 };
  const GAP = 3;

  function build(cfg) {
    const win = el("div", "win", null, document.body);
    const tint = el("div", "tint", null, win);
    tint.style.background = cfg.tint || "var(--accent)";
    const sb = el("div", "sb", null, win);
    // Utility row (window buttons hidden): sidebar toggle left, Back/Forward/Reload right.
    const bPanel = el("div", "btn", icon("panel"), sb); bPanel.style.cssText = "left:2px;top:2px";
    const bBack = el("div", "btn", icon("left"), sb); bBack.style.cssText = "left:192px;top:2px";
    const bFwd = el("div", "btn dim", icon("right"), sb); bFwd.style.cssText = "left:227px;top:2px";
    const bReload = el("div", "btn", icon("reload"), sb); bReload.style.cssText = "left:262px;top:2px";
    const url = el("div", "url", `<span class="host">${cfg.host || "ravelbrowser.com"}</span><span class="path">${cfg.path || "/docs/architecture"}</span><span class="more">${icon("more")}</span>`, sb);
    url.querySelector(".more .ic").style.stroke = "rgba(255,255,255,0.45)";
    const ess = el("div", "ess", null, sb);
    const tiles = (cfg.essentials || []).map((f, i) => {
      const t = el("div", "tile" + (f.active ? " active" : ""), fav(f), ess);
      t.style.left = i * (93.33 + 6) + "px";
      return t;
    });
    const list = el("div", "list", null, sb);
    const pill = el("div", "pill", null, list);
    const items = {};
    for (const it of cfg.list || []) addItem(list, items, it);
    const strip = el("div", "strip", null, sb);
    const bDl = el("div", "btn", icon("download"), strip); bDl.style.cssText = "left:2px;top:0";
    const bAdd = el("div", "btn", icon("plus"), strip); bAdd.style.cssText = "right:2px;top:0";
    const dots = el("div", "dots", null, strip);
    const dotEls = [];
    for (let i = 0; i < (cfg.spaces || 3); i++) dotEls.push(el("div", "dot" + (i === (cfg.activeSpace || 0) ? " on" : ""), null, dots));

    const canvas = el("div", "canvas", null, win);
    const page = el("div", "page", pageHTML(cfg.page || "ravel"), canvas);
    const pointer = el("div", "pointer", '<svg viewBox="0 0 14 20" width="14" height="20"><path d="M1 1 L1 16 L5 12.5 L7.8 18.6 L10.2 17.5 L7.5 11.6 L12.6 11.4 Z" fill="#fff" stroke="#000" stroke-width="1.1" stroke-linejoin="round"/></svg>', win);
    const ring = el("div", "clickring", null, win);
    const cap = el("div", "caption", null, win);
    return { win, tint, sb, url, ess, tiles, list, pill, items, strip, dotEls, canvas, page, pointer, ring, cap, bPanel, bReload, bDl, bAdd, setPage: (k) => { if (page._k !== k) { page._k = k; page.innerHTML = pageHTML(k); } } };
  }

  function addItem(list, items, it) {
    const kind = it.kind || "tab";
    const r = el("div", "row " + kind, null, list);
    if (kind === "divider") {
      r.style.height = "17px";
      el("div", "dash", null, r);
    } else {
      el("div", "hover", null, r);
      if (kind === "folder") {
        el("div", "ficon", icon("folder"), r);
        const t = el("div", "title", it.title, r);
        t.style.right = "auto";
        const chev = el("div", "chev", icon("right"), r);
        chev.style.left = 32 + measure(it.title, 600) + 6 + "px";
        r._chev = chev;
      } else if (kind === "newtab") {
        el("div", "plus", icon("plus"), r);
        el("div", "title", "New Tab", r);
      } else {
        const depth = it.depth || 0;
        const f = el("div", null, fav(it.fav || { c: "#555", l: "" }), r);
        f.firstChild.style.position = "absolute";
        f.firstChild.style.left = 9 + 16 * depth + "px";
        f.firstChild.style.top = "9px";
        const t = el("div", "title", it.title, r);
        t.style.left = 32 + 16 * depth + "px";
      }
    }
    r._kind = kind;
    r._h = it.h != null ? it.h : KIND_H[kind];
    items[it.key] = r;
    return r;
  }

  let measureCtx = null;
  function measure(text, weight) {
    measureCtx = measureCtx || document.createElement("canvas").getContext("2d");
    measureCtx.font = `${weight || 500} 13px Inter`;
    return Math.round(measureCtx.measureText(text).width);
  }

  // Lay rows out top to bottom. order: [key, ...]; st[key] = {h, o, dx, dy, s} overrides.
  // Returns tops (layout positions without dy) so a mockup can aim the pill at them.
  function layout(F, order, st) {
    st = st || {};
    let y = 0;
    const tops = {};
    for (const k of order) {
      const r = F.items[k];
      if (!r) continue;
      const s = st[k] || {};
      const h = s.h != null ? s.h : r._h;
      tops[k] = y;
      r.style.height = Math.max(0, Math.min(h, r._h)) + "px";
      r.style.overflow = h < r._h ? "hidden" : "";
      const dx = s.dx || 0, dy = s.dy || 0, sc = s.s != null ? s.s : 1;
      r.style.transform = `translate(${dx}px, ${y + dy}px) scale(${sc})`;
      r.style.opacity = s.o != null ? s.o : 1;
      r.style.display = h <= 0.01 && (s.o == null || s.o <= 0.001) ? "none" : "";
      y += h + (h > 0.5 ? GAP : GAP * (h / 0.5));
    }
    for (const k in F.items) if (!order.includes(k)) F.items[k].style.display = "none";
    return tops;
  }
  // Layout positions only (no DOM writes): where each row would sit.
  function tops(F, order, heights) {
    let y = 0;
    const out = {};
    for (const k of order) {
      const r = F.items[k];
      if (!r) continue;
      const h = heights && heights[k] != null ? heights[k] : r._h;
      out[k] = y;
      y += h + (h > 0.5 ? GAP : GAP * (h / 0.5));
    }
    out._end = y;
    return out;
  }
  // Put one row at y (list px) with optional {o, dx, dy, s, h}.
  function place(F, key, y, s) {
    s = s || {};
    const r = F.items[key];
    if (!r) return;
    const h = s.h != null ? s.h : r._h;
    r.style.height = Math.max(0, Math.min(h, r._h)) + "px";
    r.style.overflow = h < r._h ? "hidden" : "";
    r.style.transform = `translate(${s.dx || 0}px, ${y + (s.dy || 0)}px) scale(${s.s != null ? s.s : 1})`;
    r.style.opacity = s.o != null ? s.o : 1;
    r.style.display = (s.o != null && s.o <= 0.001) || h <= 0.01 ? "none" : "";
  }
  function hover(F, key, amount) {
    const r = F.items[key];
    if (r) { const h = r.querySelector(".hover"); if (h) h.style.opacity = amount; }
  }
  function placePill(F, y, h, o, extra) {
    F.pill.style.transform = `translateY(${y}px)` + (extra || "");
    F.pill.style.height = (h || 34) + "px";
    F.pill.style.opacity = o == null ? 1 : o;
  }
  // Pointer path helper: keyframes [[t, x, y], ...] in window px; glides on emil.
  function pointerAt(F, t, keys, moveMs) {
    moveMs = moveMs || 320;
    let x = keys[0][1], y = keys[0][2];
    for (let i = 1; i < keys.length; i++) {
      const [t0, x1, y1] = keys[i];
      const u = RM.p(t, t0 - moveMs, moveMs, RM.ease.emil);
      x = RM.lerp(x, x1, u); y = RM.lerp(y, y1, u);
    }
    F.pointer.style.transform = `translate(${x}px, ${y}px)`;
    return { x, y };
  }
  function click(F, t, at, x, y) {
    const u = RM.p(t, at, 380, RM.ease.emil);
    const on = t >= at && t < at + 380;
    F.ring.style.opacity = on ? 0.9 * (1 - u) : 0;
    F.ring.style.transform = `translate(${x + 1}px, ${y + 1}px) scale(${0.5 + 0.8 * u})`;
  }

  function caption(F, spec) {
    F.cap.innerHTML = `<div class="hd"><span class="num">${spec.num}</span><span>${spec.title}</span><span class="speed">1×</span></div>` +
      spec.lines.map((l) => `<div class="ln">${l}</div>`).join("") +
      (RM.reduced ? `<div class="ln reduced">Reduced motion: ${spec.reduced}</div>` : "") +
      `<div class="bar"><i></i></div>`;
    F.capBar = F.cap.querySelector(".bar i");
    F.capSpeed = F.cap.querySelector(".speed");
  }

  // Drive a mockup. spec: {num, title, lines[], reduced, period}; render(t).
  function run(F, spec, render) {
    caption(F, spec);
    const draw = (t) => {
      t = ((t % spec.period) + spec.period) % spec.period;
      render(t);
      F.capBar.style.width = (100 * t) / spec.period + "%";
    };
    window.__period = spec.period;
    window.__render = draw;
    window.__setSpeed = (label) => {
      F.capSpeed.textContent = label;
      F.capSpeed.classList.toggle("slow", label !== "1×");
    };
    const q0 = new URLSearchParams(location.search);
    if (q0.get("still") === "1") { draw(Number(q0.get("t") || 0)); return; }
    let paused = false, offset = 0, start = performance.now(), last = 0;
    document.addEventListener("keydown", (e) => {
      if (e.key === " ") { paused = !paused; if (!paused) start = performance.now() - last; e.preventDefault(); }
      if (e.key === "r" || e.key === "R") {
        const q = new URLSearchParams(location.search);
        if (q.get("reduced") === "1") q.delete("reduced"); else q.set("reduced", "1");
        location.search = q.toString();
      }
      if (e.key === "ArrowRight") { paused = true; last += 1000 / 60; draw(last); }
      if (e.key === "ArrowLeft") { paused = true; last -= 1000 / 60; draw(last); }
    });
    const frame = (now) => {
      if (!paused) { last = now - start + offset; draw(last); }
      requestAnimationFrame(frame);
    };
    requestAnimationFrame(frame);
  }

  window.RF = { build, addItem, layout, tops, place, hover, placePill, pointerAt, click, run, icon, measure, pageHTML, GAP };
})();
