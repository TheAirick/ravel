#!/usr/bin/env node
// RAV-53: render the motion mockups to clips, headless and frame-exact.
//
// Each mockup is a pure function of time (window.__render(t)). This script
// opens it in headless Chromium over the DevTools protocol, renders one loop
// at 240 samples per second, and hands the frames to ffmpeg:
//   clips/NN-name.mp4       real speed, two loops, 60 fps
//   clips/NN-name.gif       real speed, one loop (GIFs loop by themselves), 50 fps
//   clips/NN-name-slow.mp4  quarter speed, one loop, 60 fps
// Nothing is shown on screen and no input is sent anywhere.
//
// Run inside: nix shell nixpkgs#chromium nixpkgs#ffmpeg --command node tools/render.mjs [01 04a ...] [--keep DIR]
// --keep DIR leaves each mockup's PNG frames in DIR/NN-name/{real,slow} (used by tools/compare.mjs).
import { spawn, execFileSync } from "node:child_process";
import { mkdtempSync, readdirSync, readFileSync, writeFileSync, rmSync, mkdirSync, existsSync } from "node:fs";
import { tmpdir } from "node:os";
import { join, dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const clips = join(root, "clips");
mkdirSync(clips, { recursive: true });
const argv = process.argv.slice(2);
const keepAt = argv.indexOf("--keep");
const keep = keepAt >= 0 ? resolve(argv[keepAt + 1]) : null;
const only = argv.filter((a, i) => keepAt < 0 || (i !== keepAt && i !== keepAt + 1));
const pages = readdirSync(root).filter((f) => /^\d\d[a-z]?-.*\.html$/.test(f) && (only.length === 0 || only.includes(f.split("-")[0]))).sort();
const SAMPLE_HZ = 240;

const profile = mkdtempSync(join(tmpdir(), "rav53-chromium-"));
const chrome = spawn("chromium", [
  "--headless=new", "--disable-gpu", "--hide-scrollbars", "--mute-audio", "--no-first-run",
  "--no-default-browser-check", "--remote-debugging-port=0", `--user-data-dir=${profile}`,
  "--window-size=1280,800", "--force-device-scale-factor=1", "--allow-file-access-from-files", "about:blank",
], { stdio: ["ignore", "ignore", "pipe"] });

async function devtoolsPort() {
  for (let i = 0; i < 200; i++) {
    const f = join(profile, "DevToolsActivePort");
    if (existsSync(f)) { const [port] = readFileSync(f, "utf8").split("\n"); if (port) return port; }
    await new Promise((r) => setTimeout(r, 50));
  }
  throw new Error("chromium did not start");
}

function connect(wsUrl) {
  return new Promise((ok, fail) => {
    const ws = new WebSocket(wsUrl);
    let id = 0;
    const waiting = new Map();
    const listeners = [];
    ws.onmessage = (m) => {
      const msg = JSON.parse(m.data);
      if (msg.id && waiting.has(msg.id)) {
        const { resolve: r, reject: j } = waiting.get(msg.id);
        waiting.delete(msg.id);
        msg.error ? j(new Error(JSON.stringify(msg.error))) : r(msg.result);
      } else if (msg.method) listeners.forEach((l) => l(msg));
    };
    ws.onerror = fail;
    ws.onopen = () => ok({
      send: (method, params = {}) => new Promise((r, j) => { const n = ++id; waiting.set(n, { resolve: r, reject: j }); ws.send(JSON.stringify({ id: n, method, params })); }),
      on: (fn) => listeners.push(fn),
      close: () => ws.close(),
    });
  });
}

function ffmpeg(args) { execFileSync("ffmpeg", ["-hide_banner", "-loglevel", "error", "-y", ...args], { stdio: "inherit" }); }

try {
  const port = await devtoolsPort();
  const res = await fetch(`http://127.0.0.1:${port}/json/new?about:blank`, { method: "PUT" });
  const target = await res.json();
  const cdp = await connect(target.webSocketDebuggerUrl);
  await cdp.send("Page.enable");
  await cdp.send("Emulation.setDeviceMetricsOverride", { width: 1280, height: 800, deviceScaleFactor: 1, mobile: false });
  for (const file of pages) {
    const name = file.replace(/\.html$/, "");
    const loaded = new Promise((r) => cdp.on((m) => m.method === "Page.loadEventFired" && r()));
    await cdp.send("Page.navigate", { url: `file://${join(root, file)}?still=1` });
    await loaded;
    await cdp.send("Runtime.evaluate", { expression: "document.fonts.ready.then(() => true)", awaitPromise: true });
    const { result } = await cdp.send("Runtime.evaluate", { expression: "window.__period", returnByValue: true });
    const period = result.value;
    const frames = keep ? join(keep, name) : mkdtempSync(join(tmpdir(), `rav53-${name}-`));
    if (keep) { rmSync(frames, { recursive: true, force: true }); mkdirSync(frames, { recursive: true }); }
    const n = Math.round((period * SAMPLE_HZ) / 1000);
    for (const [speed, label] of [["slow", "¼× slow-mo"], ["real", "1×"]]) {
      await cdp.send("Runtime.evaluate", { expression: `window.__setSpeed(${JSON.stringify(label)})` });
      const dir = join(frames, speed);
      mkdirSync(dir);
      const step = speed === "slow" ? 1 : SAMPLE_HZ / 60;
      let k = 0;
      for (let i = 0; i < n; i += step) {
        const t = (i * 1000) / SAMPLE_HZ;
        await cdp.send("Runtime.evaluate", { expression: `window.__render(${t})` });
        const shot = await cdp.send("Page.captureScreenshot", { format: "png", fromSurface: true });
        writeFileSync(join(dir, String(k++).padStart(5, "0") + ".png"), Buffer.from(shot.data, "base64"));
      }
    }
    const real = join(frames, "real", "%05d.png"), slow = join(frames, "slow", "%05d.png");
    ffmpeg(["-stream_loop", "1", "-framerate", "60", "-i", real, "-c:v", "libx264", "-preset", "slow", "-crf", "20", "-pix_fmt", "yuv420p", "-movflags", "+faststart", join(clips, `${name}.mp4`)]);
    ffmpeg(["-framerate", "60", "-i", slow, "-c:v", "libx264", "-preset", "slow", "-crf", "22", "-pix_fmt", "yuv420p", "-movflags", "+faststart", join(clips, `${name}-slow.mp4`)]);
    ffmpeg(["-framerate", "60", "-i", real, "-vf", "fps=50,scale=880:-1:flags=lanczos,split[a][b];[a]palettegen=max_colors=128:stats_mode=diff[p];[b][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle", "-loop", "0", join(clips, `${name}.gif`)]);
    if (!keep) rmSync(frames, { recursive: true, force: true });
    console.log(`${name}: ${period} ms loop -> clips/${name}.{mp4,gif} + ${name}-slow.mp4`);
  }
  cdp.close();
} finally {
  chrome.kill("SIGTERM");
  await new Promise((r) => setTimeout(r, 300));
  rmSync(profile, { recursive: true, force: true });
}
