#!/usr/bin/env node
// RAV-53 Q7: put two rendered mockups side by side (A left, B right) from the PNG frames that
// `render.mjs --keep DIR` left behind, so both play the same scenario frame for frame.
//   clips/OUT.gif        real speed, full frames, one loop
//   clips/OUT.mp4        real speed, full frames, two loops
//   clips/OUT-slow.mp4   quarter speed, full frames
//   clips/OUT-slow.gif   quarter speed, the sidebar half of each frame (where the Spaces move)
//
// nix shell nixpkgs#ffmpeg --command node tools/compare.mjs DIR 04a-space-short-slide 04b-space-full-pager 04ab-space-compare
import { execFileSync } from "node:child_process";
import { join, dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";

const [dir, a, b, out] = process.argv.slice(2);
if (!out) { console.error("usage: compare.mjs FRAMES_DIR A_NAME B_NAME OUT_NAME"); process.exit(2); }
const clips = join(resolve(dirname(fileURLToPath(import.meta.url)), ".."), "clips");
const seq = (name, speed) => join(resolve(dir), name, speed, "%05d.png");
const ff = (args) => execFileSync("ffmpeg", ["-hide_banner", "-loglevel", "error", "-y", ...args], { stdio: "inherit" });
const SEP = "0x0b0c10";
// A, an 8 px divider, then B.
const pair = (pre) => `[0]${pre}pad=iw+8:ih:0:0:color=${SEP}[l];[1]${pre}null[r];[l][r]hstack=inputs=2`;
const gif = "split[g1][g2];[g1]palettegen=max_colors=128:stats_mode=diff[p];[g2][p]paletteuse=dither=bayer:bayer_scale=4:diff_mode=rectangle";

for (const speed of ["real", "slow"]) {
  const ins = ["-framerate", "60", "-i", seq(a, speed), "-framerate", "60", "-i", seq(b, speed)];
  const tag = speed === "slow" ? "-slow" : "";
  const loop = speed === "real" ? ["-stream_loop", "1"] : [];
  ff([...loop, "-framerate", "60", "-i", seq(a, speed), ...loop, "-framerate", "60", "-i", seq(b, speed),
    "-filter_complex", pair(""), "-c:v", "libx264", "-preset", "slow", "-crf", speed === "slow" ? "22" : "20",
    "-pix_fmt", "yuv420p", "-movflags", "+faststart", join(clips, `${out}${tag}.mp4`)]);
  if (speed === "real") {
    ff([...ins, "-filter_complex", `${pair("")},fps=50,scale=1600:-1:flags=lanczos,${gif}`, "-loop", "0", join(clips, `${out}.gif`)]);
  } else {
    ff([...ins, "-filter_complex", `${pair("crop=640:800:0:0,")},fps=30,scale=1000:-1:flags=lanczos,${gif}`, "-loop", "0", join(clips, `${out}-slow.gif`)]);
  }
  console.log(`${out}${tag}: done`);
}
