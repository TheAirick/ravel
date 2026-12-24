#!/usr/bin/env node
// RAV-264: checks the mockup and renders its pictures in a headless browser with a throwaway profile.
// Pointer events are made inside the page itself; nothing reaches the desktop.
//   node docs/design/rav-264/tools/shots.mjs [--check | --pictures] [words in a name]     (BROWSER_BIN overrides the browser)
// The two halves don't depend on each other, so they can run side by side.
import { spawn } from "node:child_process";
import { mkdtempSync, readFileSync, writeFileSync, rmSync, mkdirSync, existsSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const out = process.env.SHOTS_DIR || join(root, "pictures"); mkdirSync(out, { recursive: true });
const profile = mkdtempSync(join(tmpdir(), "rav264-"));
const env = { ...process.env }; delete env.DISPLAY; delete env.WAYLAND_DISPLAY;
const chrome = spawn(process.env.BROWSER_BIN || "helium", ["--headless=new", "--no-sandbox", "--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--hide-scrollbars", "--mute-audio", "--no-first-run", "--remote-debugging-port=0", `--user-data-dir=${profile}`, "--window-size=1320,900", "about:blank"], { stdio: "ignore", env, detached: true });
const wait = ms => new Promise(r => setTimeout(r, ms));

async function open() {
  const f = join(profile, "DevToolsActivePort"); for (let i = 0; i < 300 && !existsSync(f); i++) await wait(50);
  const port = readFileSync(f, "utf8").split("\n")[0], t = await (await fetch(`http://127.0.0.1:${port}/json/new?about:blank`, { method: "PUT" })).json();
  const ws = new WebSocket(t.webSocketDebuggerUrl); await new Promise(r => ws.onopen = r); let id = 0; const w = new Map(), logs = [];
  ws.onmessage = m => { const d = JSON.parse(m.data); if (d.id) { w.get(d.id)(d); w.delete(d.id); } else if (d.method === "Runtime.exceptionThrown") logs.push(d.params.exceptionDetails.exception?.description || d.params.exceptionDetails.text); };
  const send = (method, params = {}) => new Promise(r => { w.set(++id, r); ws.send(JSON.stringify({ id, method, params })); });
  return { send, logs, async run(js) { const r = await send("Runtime.evaluate", { expression: `(async () => { ${js} })()`, awaitPromise: true, returnByValue: true }); if (r.result.exceptionDetails) throw new Error(r.result.exceptionDetails.exception?.description); return r.result.result.value; } };
}

const helpers = `
  window.W = ms => new Promise(r => setTimeout(r, ms));
  window.until = async f => { for (let i = 0; i < 60 && !f(); i++) await W(50); return !!f(); };
  window.box = e => e.getBoundingClientRect();
  window.mid = e => { const r = box(e); return [r.left + r.width / 2, r.top + r.height / 2]; };
  window.ptr = (type, x, y, o = {}) => (document.elementFromPoint(x, y) || document).dispatchEvent(new PointerEvent(type, { clientX: x, clientY: y, bubbles: true, cancelable: true, pointerId: 1, ...o }));
  window.glideTo = async (a, b, n = 12) => { for (let i = 1; i <= n; i++) { ptr("pointermove", a[0] + (b[0] - a[0]) * i / n, a[1] + (b[1] - a[1]) * i / n); await W(8); } };
  window.q = s => document.querySelector(s); window.words = () => q(".card")?.innerText.replace(/\\s+/g, " ").trim() || "";
  window.tap = s => { const e = q(s); if (!e) throw new Error("no " + s); e.click(); };
  window.order = () => [...document.querySelectorAll(".pane")].filter(e => e.style.display !== "none").sort((a, b) => box(a).left - box(b).left).map(e => e.dataset.pane).join();`;

const fresh = o => `mock.set(${JSON.stringify({ n: "2", card: "a", bar: "shown", side: "left", look: "dark", motion: "full", ...o })}); mock.cursor(null);`;
const drop = `await W(30); mock.settle();`; // finish what is moving, then look
const checks = [
  ["Card opens after a short wait, not at once", fresh() + `win.classList.remove("still"); const m = mid(mock.tabEl("t1")); ptr("pointermove", 700, 300); ptr("pointermove", ...m); await W(250); const early = !!q(".card"); await W(260); return !early && words().includes("Cedar Loop trail guide") && words().includes("trails.example") && words().includes("412 MB");`],
  ["Sliding to the other half swaps the same card", fresh() + `mock.showCard("t2"); const c = q(".card"); ptr("pointermove", ...mid(mock.tabEl("t2"))); await glideTo(mid(mock.tabEl("t2")), mid(mock.tabEl("t1")), 6); await W(150); return q(".card") === c && document.querySelectorAll(".card").length === 1 && mock.cardId === "t1";`],
  ["Crossing the right half on the way to the card keeps the left half's card", fresh() + `mock.showCard("t1"); const a = mid(mock.tabEl("t1")); ptr("pointermove", ...a); const t = mid(q(".card [data-act=swap]")); await glideTo(a, t, 8); await W(300); return mock.cardId === "t1" && !!q(".card");`],
  ["Leaving closes the card", fresh() + `mock.showCard("t1"); ptr("pointermove", ...mid(mock.tabEl("t1"))); ptr("pointermove", 800, 600); return until(() => !q(".card"));`],
  ["Swap sides keeps the card and each page's width", fresh() + `const s = mock.splitOf("t1"); s.w = [.6, .4]; mock.draw(); mock.showCard("t1"); tap("[data-act=swap]"); ${drop} const s2 = mock.splitOf("t1"); return order() === "t2,t1" && s2.w[1] === .6 && mock.cardId === "t1";`],
  ["Even widths shows only when needed, and works", fresh() + `mock.showCard("t1"); if (q("[data-act=even]")) return false; mock.hideCard(true); mock.splitOf("t1").w = [.65, .35]; mock.draw(); mock.showCard("t1"); tap("[data-act=even]"); return mock.splitOf("t1").w[0] === .5 && !q("[data-act=even]");`],
  ["Three pages: Move left and Move right stop at the ends", fresh({ n: "3" }) + `mock.showCard("t1"); const l = q("[data-act=left]").disabled; tap("[data-act=right]"); await W(20); const m = !q("[data-act=left]").disabled && !q("[data-act=right]").disabled; tap("[data-act=right]"); ${drop} return l && m && q("[data-act=right]").disabled && order() === "t2,t3,t1";`],
  ["No Add a tab with three pages", fresh({ n: "3" }) + `mock.showCard("t2"); return !q("[data-act=add]");`],
  ["Add a tab makes three even pages", fresh() + `mock.showCard("t1"); tap("[data-act=add]"); ${drop} const s = mock.splitOf("t1"); return s.ids.length === 3 && s.w.every(x => Math.abs(x - 1/3) < .001) && order().split(",").length === 3;`],
  ["Take out: what is left stays on screen, the tab goes just below", fresh({ n: "3" }) + `mock.showCard("t1"); tap("[data-act=out]"); ${drop} const r = mock.S.today; return order() === "t2,t3" && r[0].split && r[1].id === "t1";`],
  ["Take out from two leaves two plain tabs", fresh() + `mock.showCard("t2"); tap("[data-act=out]"); ${drop} return !mock.splitOf("t1") && order() === "t1" && mock.S.today[0].id === "t1" && mock.S.today[1].id === "t2";`],
  ["Pin split moves the whole split and the button says so", fresh() + `mock.showCard("t1"); if (!words().includes("Pin split")) return false; tap("[data-act=pin]"); ${drop} mock.hideCard(true); mock.showCard("t2"); return mock.S.pinned.some(r => r.split) && words().includes("Unpin split");`],
  ["Close split asks first; a second click in the same spot keeps the tabs", fresh() + `mock.showCard("t1"); const p = mid(q("[data-act=ask]")); document.elementFromPoint(...p).click(); const under = document.elementFromPoint(...p).closest("[data-act]")?.dataset.act; document.elementFromPoint(...p).click(); return under === "keep" && !!mock.splitOf("t1") && !!q("[data-act=ask]");`],
  ["... also with the sidebar on the right", fresh({ side: "right" }) + `mock.showCard("t1"); const p = mid(q("[data-act=ask]")); document.elementFromPoint(...p).click(); return document.elementFromPoint(...p).closest("[data-act]")?.dataset.act === "keep" && box(q(".card")).right < box(side).left;`],
  ["Close both tabs closes them", fresh() + `mock.showCard("t1"); tap("[data-act=ask]"); tap("[data-act=shut]"); ${drop} return !mock.S.tabs.t1 && !mock.S.tabs.t2 && !!order();`],
  ["No Essential on a split card; it is there on a plain tab", fresh() + `mock.showCard("t1"); const a = q("[data-act=ess]"); mock.hideCard(true); mock.showCard("t3"); return !a && !!q("[data-act=ess]") && words().includes("Pin") && !words().includes("split");`],
  ["The handle never covers the page", fresh({ n: "3" }) + `return [...document.querySelectorAll(".pane")].filter(e => e.style.display !== "none").every(p => box(p.querySelector(".strip")).bottom <= box(p.querySelector(".sheet")).top) && [.5, 1, 2, 5, 12].every(d => { const r = box(q("[data-pane=t1] .sheet")); return document.elementFromPoint(r.left + r.width / 2, r.top + d).closest(".sheet"); });`],
  ["A click on the site's own top bar reaches the site", fresh() + `const n = [...document.querySelectorAll("[data-pane=t1] [data-nav]")][1], p = mid(n); ptr("pointermove", ...p); ptr("pointerdown", ...p); ptr("pointerup", ...p); document.elementFromPoint(...p).click(); return n.classList.contains("sel");`],
  ["Handle appears near the top, and goes", fresh() + `const r = box(q("[data-pane=t2]")); ptr("pointermove", r.left + 200, r.top + 20); const a = q("[data-pane=t2]").classList.contains("near"), b = q("[data-pane=t1]").classList.contains("near"); ptr("pointermove", r.left + 200, r.top + 90); return a && !b && !q("[data-pane=t2]").classList.contains("near");`],
  ["Dragging the handle makes room, dropping keeps it", fresh({ n: "3" }) + `const p = mid(q("[data-strip=t1]")); ptr("pointerdown", ...p); const to = [p[0] + 330, p[1] + 60]; await glideTo(p, to, 14); mock.settle(); const during = order(); ptr("pointerup", ...to); ${drop} return during === "t2,t1,t3" && order() === "t2,t1,t3" && mock.S.today[0].ids.join() === "t2,t1,t3" && !q(".dragging");`],
  ["While dragging, the other pages sit exactly where they will stay", fresh({ n: "3" }) + `const at = () => ["t2", "t3"].map(i => Math.round(box(q("[data-pane=" + i + "]")).left)).join(); const p = mid(q("[data-strip=t1]")); ptr("pointerdown", ...p); await glideTo(p, [p[0] + 330, p[1]], 10); mock.settle(); const a = at(); ptr("pointerup", p[0] + 330, p[1]); ${drop} return a === at();`],
  ["Escape puts a dragged page back", fresh() + `const p = mid(q("[data-strip=t1]")); ptr("pointerdown", ...p); await glideTo(p, [p[0] + 600, p[1]], 10); mock.settle(); const during = order(); document.dispatchEvent(new KeyboardEvent("keydown", { key: "Escape", bubbles: true })); ${drop} return during === "t2,t1" && order() === "t1,t2";`],
  ["A wide page can still pass a narrow one", fresh() + `mock.splitOf("t1").w = [.78, .22]; mock.draw(); const p = mid(q("[data-strip=t1]")); ptr("pointerdown", ...p); await glideTo(p, [p[0] + 220, p[1]], 10); ptr("pointerup", p[0] + 220, p[1]); ${drop} return order() === "t2,t1";`],
  ["Dragging a half in the sidebar does the same", fresh({ n: "3", bar: "narrow" }) + `const p = mid(mock.tabEl("t1")); ptr("pointerdown", ...p); await glideTo(p, [p[0] + 140, p[1]], 10); ptr("pointerup", p[0] + 140, p[1]); ${drop} return order() === "t2,t3,t1" && !q(".card");`],
  ["Unloaded half: gone from the page area, card still works", fresh() + `tap("[data-nap=t2]"); ${drop} const one = order() === "t1" && !q(".many"); mock.showCard("t2"); return one && words().includes("0 MB · Unloaded") && words().includes("Swap sides");`],
  ["Hidden sidebar: slides out at the edge, card works", fresh({ bar: "hidden" }) + `win.classList.remove("still"); const r = box(win); ptr("pointermove", r.left + 200, r.top + 300); ptr("pointermove", r.left + 5, r.top + 300); await until(() => box(side).left >= r.left && getComputedStyle(side).visibility === "visible"); await W(300); ptr("pointermove", ...mid(mock.tabEl("t1"))); await until(() => q(".card")); return win.classList.contains("peek") && !!q(".card") && box(q(".card")).left >= box(side).right;`],
  ["Zero-chrome: no handle, the keys move the page", fresh({ bar: "zero" }) + `const h = getComputedStyle(q("[data-strip=t1]")).display; document.dispatchEvent(new KeyboardEvent("keydown", { code: "BracketRight", ctrlKey: true, altKey: true, shiftKey: true, bubbles: true })); ${drop} return h === "none" && order() === "t2,t1";`],
  ["Card buttons fit in one line, two and three pages, uneven widths", `for (const side of ["left", "right"]) for (const n of ["2", "3"]) { ${"mock.set({ n, side, card: 'a', bar: 'shown', look: 'dark', motion: 'full' })"}; const s = mock.splitOf("t1"); s.w = n === "2" ? [.7, .3] : [.5, .3, .2]; mock.draw(); mock.showCard("t1"); mock.settle(); const c = box(q(".card")); if ([...document.querySelectorAll(".sect > *")].some(e => box(e).left < c.left || box(e).right > c.right + .5) || q(".sect").scrollWidth > q(".sect").clientWidth) return false; mock.hideCard(true); } return true;`],
  ["Keyboard: a focused half shows its card; Down goes in; Escape comes back", fresh() + `const h = mock.tabEl("t2"); document.dispatchEvent(new KeyboardEvent("keydown", { key: "Tab", bubbles: true })); h.focus({ focusVisible: true }); await W(30); const shown = mock.cardId === "t2"; const k = key => document.activeElement.dispatchEvent(new KeyboardEvent("keydown", { key, bubbles: true, cancelable: true })); k("ArrowDown"); const inside = document.activeElement.dataset.act === "pin"; k("Escape"); return shown && inside && document.activeElement === mock.tabEl("t2");`],
  ["Reduced motion: nothing slides", fresh({ motion: "reduced" }) + `mock.showCard("t1"); mock.settle(); tap("[data-act=swap]"); return document.getAnimations().every(a => a.effect.getKeyframes().every(k => !k.transform || k.transform === "none"));`],
];

// Each picture is a few steps under each other, so it reads on a phone: [name, [[caption, set up, area in the window], ...]]
const hand = (e, dx = 12) => `mock.settle(); { const p = mid(${e}); mock.cursor(p[0] + ${dx}, p[1] + 2, "hand"); }`;
const CARD = [0, 176, 620, 226], wide = `mock.splitOf("t1").w = [.58, .42]; mock.draw();`;
const three = fresh({ n: "3", bar: "narrow" }), HANDLE = [214, 0, 726, 330];
const shots = [
  ["1-card", [
    ["Point at a half: that tab's own card", fresh() + wide + `mock.showCard("t1");` + hand(`mock.tabEl("t1")`), CARD],
    ["Slide to the other half: same card, other tab", fresh() + wide + `mock.showCard("t2");` + hand(`mock.tabEl("t2")`), CARD],
    ["Three pages: Move goes left or right", fresh({ n: "3" }) + `mock.showCard("t2");` + hand(`mock.tabEl("t2")`, 8), CARD],
  ]],
  ["2-close-split", [
    ["Close split is quiet, and far from the pointer", fresh() + `mock.showCard("t1");` + hand(`q("[data-act=ask]")`, 0), CARD],
    ["It asks first. Clicking again in the same spot keeps the tabs", fresh() + `mock.showCard("t1"); mock.settle(); const p = mid(q("[data-act=ask]")); mock.ACT.ask(); mock.cursor(p[0] + 14, p[1] + 6, "hand");`, CARD],
  ]],
  ["3-handle", [
    ["Near the top of a page: a faint handle in the frame above it", three + `const r = box(q("[data-pane=t1]")); mock.near(r.left + r.width / 2, r.top + 20); mock.cursor(r.left + r.width / 2 + 44, r.top + 26);`, HANDLE],
    ["On the frame: it grows, and you can grab it", three + `const r = box(q("[data-pane=t1]")); mock.near(r.left + r.width / 2, r.top - 3); q("[data-strip=t1]").classList.add("over"); mock.cursor(r.left + r.width / 2 + 16, r.top, "hand");`, HANDLE],
    ["Drag: the other pages make room", three + `const p = mid(q("[data-strip=t1]")); mock.startDrag("t1", p[0], "page"); mock.moveDrag(p[0] + 165); mock.settle(); mock.cursor(p[0] + 180, p[1] + 3, "fist");`, HANDLE],
    ["Drop: it settles in its new place", three + `const p = mid(q("[data-strip=t1]")); mock.startDrag("t1", p[0], "page"); mock.moveDrag(p[0] + 165); mock.endDrag(true); mock.settle(); const n = mid(q("[data-strip=t1]")); mock.near(n[0], n[1] + 8); mock.cursor(n[0] + 16, n[1] + 3, "hand");`, HANDLE],
  ]],
  ["4-card-a-or-b", [
    ["A, my pick: today's card plus one quiet line", fresh() + wide + `mock.showCard("t1");` + hand(`mock.tabEl("t1")`), [0, 176, 620, 340]],
    ["B: everything as a list", fresh({ card: "b" }) + wide + `mock.showCard("t1");` + hand(`mock.tabEl("t1")`), [0, 176, 620, 340]],
  ]],
  ["5-other-states", [
    ["Light, narrow sidebar, pinned split, one page unloaded", fresh({ bar: "narrow", look: "light", n: "3" }) + `const r = mock.S.today.shift(); mock.S.pinned.push(r); mock.S.tabs.t3.zzz = true; mock.draw(); mock.settle(); mock.showCard("t3");` + hand(`mock.tabEl("t3")`, 6), [0, 120, 620, 226]],
    ["Sidebar on the right: Close split stays at the far end", fresh({ side: "right" }) + `mock.showCard("t1");` + hand(`mock.tabEl("t1")`), [660, 176, 620, 226]],
    ["Keyboard: a clear ring", fresh() + `document.dispatchEvent(new KeyboardEvent("keydown", { key: "Tab", bubbles: true })); mock.showCard("t1"); q("[data-act=swap]").focus({ focusVisible: true });`, CARD],
  ]],
];

const args = process.argv.slice(2), only = args.filter(a => !a.startsWith("--")).join(" "), want = l => l.filter(([n]) => n.includes(only));
let bad = 0;
try {
  const page = await open(); await page.send("Runtime.enable"); await page.send("Page.enable"); await page.send("Emulation.setFocusEmulationEnabled", { enabled: true });
  await page.send("Emulation.setDeviceMetricsOverride", { width: 1308, height: 900, deviceScaleFactor: 2, mobile: false });
  await page.send("Page.navigate", { url: `file://${join(root, "split-cards-mockup.html")}` }); await wait(500);
  await page.run("await document.fonts.ready;"); await page.run(helpers);
  if (!args.includes("--pictures")) for (const [name, js] of want(checks)) { let ok, why = ""; try { ok = await page.run(js); } catch (e) { why = " " + e.message; } if (!ok) bad++; console.log(`${ok ? "PASS" : "FAIL"}  ${name}${why}`); }
  if (page.logs.length) { bad++; console.log("FAIL  page errors:", page.logs.join("\n")); }
  const web = readFileSync(join(root, "split-cards-mockup.html"), "utf8").match(/(?:src|href)=["']?https?:|url\((?!data:)/g); console.log(web ? (bad++, "FAIL  loads something from the web") : "PASS  loads nothing from the web");
  if (!args.includes("--check")) {
    const url = (await page.run("return location.href;")), font = readFileSync(join(root, "split-cards-mockup.html"), "utf8").match(/@font-face \{.*\}/)[0], done = [];
    for (const [name, steps] of want(shots)) {
      const parts = []; await page.send("Emulation.setDeviceMetricsOverride", { width: name.includes("handle") ? 968 : 1308, height: 900, deviceScaleFactor: 2, mobile: false }); await wait(250);
      for (const [say, js, [x, y, w, h]] of steps) {
        await page.run(js + ` mock.settle(); await new Promise(r => requestAnimationFrame(() => requestAnimationFrame(r)));`);
        const o = await page.run(`const r = box(win); return [r.left + scrollX, r.top + scrollY];`);
        const r = await page.send("Page.captureScreenshot", { format: "png", clip: { x: o[0] + x, y: o[1] + y, width: w, height: h, scale: 1 } });
        parts.push(`<figure><figcaption>${say}</figcaption><img style="width:620px;display:block;border-radius:8px" src="data:image/png;base64,${r.result.data}"></figure>`);
      }
      done.push([name, parts]);
    }
    const tree = (await page.send("Page.getFrameTree")).result.frameTree.frame.id; await page.send("Page.navigate", { url: "about:blank" }); await wait(200);
    for (const [name, parts] of done) {
      await page.send("Page.setDocumentContent", { frameId: tree, html: `<!doctype html><style>${font} *{margin:0} body{width:644px;padding:12px;box-sizing:border-box;background:#6f737d;color:#fff;font:600 17px/1.35 "Inter Mock"} figure+figure{margin-top:16px} figcaption{padding:0 2px 7px}</style>${parts.join("")}` });
      const h = await page.run("await document.fonts.ready; await Promise.all([...document.images].map(i => i.decode())); return document.body.getBoundingClientRect().height;");
      const r = await page.send("Page.captureScreenshot", { format: "png", captureBeyondViewport: true, clip: { x: 0, y: 0, width: 644, height: h, scale: .75 } });
      writeFileSync(join(out, `${name}.png`), Buffer.from(r.result.data, "base64"));
    }
  }
  console.log(bad ? `${bad} failed` : "all passed");
} finally { try { process.kill(-chrome.pid, "SIGTERM"); } catch {} await wait(400); rmSync(profile, { recursive: true, force: true }); }
process.exit(bad ? 1 : 0);
