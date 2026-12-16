// RAV-53 Q7: one Space-switch scenario, two styles, so the A/B clips differ only in the motion.
//   style "short": the proposed short page slide (Wren-like): the picked Space comes 47.5 % of a page,
//                  lists fade by distance, critically damped spring 0.23 s (Motion.springSpace).
//   style "pager": Arc's full-width pager as measured by Cra: every Space is a sidebar-wide page edge to
//                  edge (308 px: the 292 px content column plus its 8 px insets), the strip moves a whole page per Space (a jump passes through the pages between),
//                  no fade, critically damped spring with response 0.205 s (ω ≈ 30.6 rad/s).
// Both: the same three Spaces, the same picks at the same times, Essentials still (one profile), the tint
// and the Space dot follow the same spring as the lists, and the page swaps halfway.
(function () {
  "use strict";
  window.spaceSwitch = function ({ style, num, title, lines, badge }) {
    const D = DEMO.favs;
    const SPACES = [
      { accent: "#7aa2f7", page: "ravel", host: "ravelbrowser.com", path: "/docs/architecture", list: [
        { key: "a1", kind: "folder", title: "Linux Stack" }, { key: "a2", kind: "folder", title: "Reading" }, { key: "ad", kind: "divider" },
        { key: "a3", title: "Composed for Linux", fav: D.ravel }, { key: "a4", title: "Ravel Documentation", fav: D.docs },
        { key: "a5", title: "Ladybird Release Notes", fav: D.ladybird }, { key: "an", kind: "newtab" }], active: "a3" },
      { accent: "#9ece6a", page: "nix", host: "nixos.org", path: "/manual/flakes", list: [
        { key: "b1", kind: "folder", title: "Infra" }, { key: "bd", kind: "divider" },
        { key: "b2", title: "NixOS Manual · Flakes", fav: D.nix }, { key: "b3", title: "GitHub · ravel pull requests", fav: D.gh },
        { key: "b4", title: "Linux cgroup v2", fav: D.cgroup }, { key: "b5", title: "Hacker News", fav: D.hn }, { key: "bn", kind: "newtab" }], active: "b2" },
      { accent: "#bb9af7", page: "wayland", host: "wayland.app", path: "/protocols", list: [
        { key: "c1", kind: "folder", title: "Media" }, { key: "cd", kind: "divider" },
        { key: "c2", title: "Wayland Protocols", fav: D.wayland }, { key: "c3", title: "Lo-fi beats to compile to", fav: D.yt },
        { key: "c4", title: "MDN · View Transitions", fav: D.mdn }, { key: "cn", kind: "newtab" }], active: "c2" },
    ];
    const pager = style === "pager";
    const F = RF.build({ essentials: DEMO.essentials, list: [], spaces: 3, activeSpace: 0 });
    F.list.remove();
    // The pages' clip is the sidebar's content column (the same 292 px the rows, the URL pill and the
    // Essentials use), with rounded corners, and it never moves. Each page sits exactly on that column
    // at rest. (Until 15 Dec 2026 the pager put its pages 8 px right of the column, so at rest the active
    // pill's right end was cut flat and the previous page's pill end showed as a stub at the left edge.)
    const host = document.createElement("div");
    host.style.cssText = "position:absolute;left:0;top:124px;width:292px;height:610px;overflow:hidden;border-radius:8px;";
    F.sb.appendChild(host);
    const L = SPACES.map((s) => {
      const list = document.createElement("div"); list.className = "list";
      list.style.top = "0"; list.style.left = "0"; list.style.overflow = "visible"; host.appendChild(list);
      const pill = document.createElement("div"); pill.className = "pill"; list.appendChild(pill);
      const G = { items: {}, list, pill };
      s.list.forEach((it) => RF.addItem(list, G.items, it));
      const tops = RF.layout(G, s.list.map((i) => i.key));
      pill.style.transform = `translateY(${tops[s.active]}px)`;
      return G;
    });
    if (badge) {
      const b = document.createElement("div");
      b.textContent = badge;
      b.style.cssText = "position:absolute;left:322px;top:20px;width:40px;height:40px;border-radius:10px;background:#E6E6EA;" +
        "color:#111318;font:700 24px/40px Inter,sans-serif;text-align:center;z-index:50;box-shadow:0 4px 16px rgba(0,0,0,.4);";
      F.win.appendChild(b);
    }
    const SHORT_SPACING = 292 + 24;    // a sidebar's width and Wren's 24 px gap
    const TRAVEL = 0.475;              // Motion.spaceSlideTravel
    const PAGE = 292 + 16;             // Arc: pages are the sidebar's full width, edge to edge, with the rows inset
                                       // inside each page; here the content column is 292 and the 8 px insets on
                                       // both sides make a 16 px gap, so no neighbour's content ever touches the clip.
    const FEATHER = 16;                // soft clip edge while moving: content fades over the last 16 px before the
                                       // edge instead of being cut flat; it shrinks to 0 as the page settles.
    const arcSpring = RM.spring(0.205, 1.0);
    const PICKS = [[650, 1], [1700, 2], [2750, 0]];  // next, next, then a jump back across the middle Space
    const SPEC = {
      num, title, period: 3900, lines,
      reduced: "120 ms cross-fade, no slide (both styles)",
    };
    function hexMix(a, b, u) {
      const pa = [1, 3, 5].map((i) => parseInt(a.slice(i, i + 2), 16)), pb = [1, 3, 5].map((i) => parseInt(b.slice(i, i + 2), 16));
      return `rgb(${pa.map((v, i) => Math.round(RM.lerp(v, pb[i], u))).join(",")})`;
    }
    let lastPage = null;
    RF.run(F, SPEC, (t) => {
      let from = 0, to = 0, t0 = -1e9;
      for (const [pt, s] of PICKS) if (t >= pt) { from = to; to = s; t0 = pt; }
      const u = RM.reduced ? RM.p(t, t0, 120) : RM.sp(t, t0, pager ? arcSpring : RM.springs.space);
      const dir = to > from ? 1 : -1;
      let lead = 0;                    // how far the arriving page still is from its place, px
      L.forEach((G, i) => {
        let x = 9999, o = 0;
        if (from === to) { if (i === to) { x = 0; o = 1; } }
        else if (RM.reduced) { if (i === from) { x = 0; o = 1 - u; } if (i === to) { x = 0; o = u; } }
        else if (pager) {
          const pos = RM.lerp(from, to, u);          // the strip's position in pages
          x = Math.round((i - pos) * PAGE);          // whole pixels: text and hairlines never shimmer
          // A page with only a sliver inside the column (leaving, or just arriving) fades over its last
          // stretch: hidden below 24 px of visible width, full from 80 px, so no stub of a pill, row or
          // favicon ever peeks in from the edge.
          const visible = 292 - Math.abs(x);
          o = Math.abs(x) < PAGE ? RM.clamp((visible - 24) / 56, 0, 1) : 0;
          if (i === to) lead = Math.abs(x);
        } else {
          const travel = SHORT_SPACING * TRAVEL;
          if (i === from) { x = Math.round(-dir * travel * u); o = 1 - Math.min(1, u * 1.15); }
          if (i === to) { x = Math.round(dir * travel * (1 - u)); o = Math.min(1, u * 1.15); lead = Math.abs(x); }
        }
        G.list.style.transform = `translateX(${x}px)`;
        G.list.style.opacity = o;
        G.list.style.display = o <= 0.001 ? "none" : "";
      });
      const f = RM.reduced ? 0 : Math.min(FEATHER, lead);
      host.style.webkitMaskImage = host.style.maskImage = f >= 1
        ? `linear-gradient(to right, transparent 0, #000 ${f}px, #000 calc(100% - ${f}px), transparent 100%)` : "none";
      const acc = from === to ? SPACES[to].accent : hexMix(SPACES[from].accent, SPACES[to].accent, Math.min(1, u));
      F.tint.style.background = acc;
      const du = RM.reduced ? 1 : RM.p(t, t0, 140, RM.ease.emil);
      F.dotEls.forEach((d, i) => {
        const w = i === to ? RM.lerp(i === from ? 16 : 6, 16, du) : (i === from ? RM.lerp(16, 6, du) : 6);
        d.style.width = w + "px";
        d.style.background = i === to ? SPACES[to].accent : (i === from && du < 1 ? acc : "rgba(255,255,255,0.32)");
        d.classList.remove("on");
      });
      const s = SPACES[u > 0.5 ? to : from];
      if (s.page !== lastPage) { F.setPage(s.page); F.url.querySelector(".host").textContent = s.host; F.url.querySelector(".path").textContent = s.path; lastPage = s.page; }
      const dotX = (i) => 8 + 146 - 19 + i * 14 + (i > 0 ? 10 : 0);
      const keys = [[0, 560, 420]].concat(PICKS.map(([pt, i]) => [pt - 40, dotX(i), 8 + 784 - 18]));
      const p = RF.pointerAt(F, t, keys, 420);
      const last = PICKS.filter(([pt]) => t >= pt).pop();
      RF.click(F, t, last ? last[0] : -1e9, p.x, p.y);
    });
  };
})();
