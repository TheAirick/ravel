.pragma library
// RAV-201: where the welcome ribbon travels. This file is only data: one figure per step, each a list
// of points in window pixels. Nothing here draws, and nothing that draws knows these shapes, so a
// figure can be replaced by pasting a new one in. The points and names are the approved mockup's
// (docs/design/rav-182/welcome-mockup.html, FIGURES.round, direction A). The mockup's phone sizes are
// left out: Ravel is a desktop browser.
//
// A figure is { pts, rest, soft }:
//   pts   the way in, the figure and the way out; the first and last points are outside the window
//   rest  the point where the front of the ribbon stops
//   soft  how gently bends start and end, in pixels
// The window is { W, H, narrow, x0, x1, y0, y1 }: its size, and the box the words need.

const TAU = Math.PI * 2;
const clamp = (x, a, b) => x < a ? a : x > b ? b : x;
const mix = (a, b, t) => a + (b - a) * t;
// Part of an oval. Angles are in turns, clockwise from the right.
function arc(x, y, rx, ry, a, b) {
    const n = Math.ceil(Math.abs(b - a) * 28);
    return Array.from({ length: n + 1 }, (_, i) => {
        const t = mix(a, b, i / n) * TAU;
        return [x + rx * Math.cos(t), y + ry * Math.sin(t)];
    });
}

const NARROW = 1080; // below this the words move to the bottom and the ribbon mostly stays above them
const MARGIN = 420;  // how far outside the window the ribbon travels from one figure to the next

function area(W, H, words) {
    return { W: W, H: H, narrow: W < NARROW, x0: words.x, x1: words.x + words.width, y0: words.y, y1: words.y + words.height };
}
function halfWidth(W) { return W < NARROW ? 14 : clamp(W * .0205, 18, 28); }
// How far apart two strands are where one passes over the other.
function gap(W) { return halfWidth(W) * 1.35 + 20; }
// Where the icon lands: in the middle of the page area the browser opens with.
function markRect(W, H) {
    const narrow = W < NARROW, d = Math.round(narrow ? W * .5 : H * .52);
    return Qt.rect(Math.round((narrow ? W / 2 : 314 + (W - 320) / 2) - d / 2), Math.round(H * .47 - d / 2), d, d);
}

// A small window: the same kind of figures turned on their side, above the words.
function above(step, W, h) {
    const q = 1.28, to = p => [p[1] * W, (1 - p[0]) * h], pts = [];
    let rest;
    if (step === 1) { // three petals
        const n = 130, k = .104;
        pts.push([1.45, .56], [1.12, .50]);
        for (let i = 0; i <= n; i++) {
            const t = mix(.158, 1.115, i / n) * TAU;
            pts.push([.47 + k * q * .92 * (Math.sin(t) + 2 * Math.sin(2 * t)), .46 - k * (Math.cos(t) - 2 * Math.cos(2 * t))]);
        }
        rest = pts.length - 1;
        pts.push([1.12, .20], [1.4, .02]);
    } else { // two open loops
        const r = .172, c = .47, C = (x, y, s, a, b) => arc(x, y, s * q, s, a, b);
        pts.push([1.45, .30], [1.1, .375], ...C(c, .245, r, .20, .98), ...C(c, .735, r * 1.08, .02, .79));
        rest = pts.length + 1;
        pts.push([.80, .565], [.90, .60], [1.12, .68], [1.45, .74]);
        return { pts: pts.map(p => to([p[0], 1 - p[1]])), rest: rest, soft: 14 };
    }
    return { pts: pts.map(to), rest: rest, soft: 14 };
}

function figure(step, b) {
    const W = b.W, H = b.H, x0 = b.x0, x1 = b.x1, y0 = b.y0, y1 = b.y1;
    const L = x0 / 2, R = (x1 + W) / 2, cx = W / 2, cy = (y0 + y1) / 2;
    let pts = [], rest;
    if (b.narrow) { // no room beside the words for loops; the last two figures go around them
        const v = y0 - 8, m = Math.max(30, x0 * .47), n = W - m, q = Math.min(90, x0 * .7);
        if (step === 0) {
            const up = list => list.map(p => [p[0] * W, p[1] * v]);
            pts.push(...up([[-.62, .62], [-.14, .60], [.10, .57], [.245, .44], [.225, .235], [.125, .22], [.095, .40], [.20, .60], [.36, .70], [.54, .60], [.625, .36], [.54, .10], [.40, .10], [.345, .34], [.43, .66], [.60, .84], [.79, .82], [.915, .66], [.90, .46], [.80, .41], [.72, .52], [.76, .70]]));
            rest = pts.length - 1;
            pts.push(...up([[.88, .90], [1.12, .96], [1.5, .80]]));
            return { pts: pts, rest: rest, soft: 10 };
        }
        if (step < 3)
            return above(step, W, v);
        if (step === 3) {
            pts.push([-260, v * .20], [-60, v * .34], [W * .28, v * .66], [W * .62, v * .70], [W * .86, v * .62], [n - 4, v * .92], [n, y0 + 60], [n, cy], [n, y1 - 26], [n - q * .42, H - 32], [cx, H - 24], [m + q * .42, H - 32], [m, y1 - 26], [m, cy], [m, y0 + 60], [m + 8, v * .86], [W * .20, v * .32], [W * .40, v * .16], [W * .62, v * .24]);
            rest = pts.length - 1;
            pts.push([W * .85, v * .22], [W + 60, v * .1], [W + 260, 0]);
        } else {
            pts.push([W * .30, -260], [W * .26, -50], [W * .14, v * .42], [m, v * .96], [m, y0 + 70], [m, cy], [m, y1 - 26], [m + q * .42, H - 32], [cx, H - 24], [n - q * .42, H - 32], [n, y1 - 26], [n, cy], [n, y0 + 60], [n - 14, v * .84], [W * .76, v * .44]);
            rest = pts.length - 1;
            pts.push([W * .62, v * .14], [W * .56, -60], [W * .54, -260]);
        }
        return { pts: pts, rest: rest, soft: 20 };
    }
    if (step === 0) { // the restless one: four loops, no two the same size, height or shape, down one side, under the words and up the other
        const right = list => list.map(p => [x1 + p[0] * (W - x1), p[1] * H]), left = list => list.map(p => [p[0] * x0, p[1] * H]);
        pts.push(...right([[1.75, .17], [1.16, .205], [.80, .222], [.56, .205], [.40, .145], [.46, .075], [.60, .075], [.655, .15], [.54, .255], [.40, .345], [.355, .46], [.42, .61], [.60, .725], [.80, .69], [.93, .56], [.87, .43], [.68, .385], [.44, .42], [.27, .51], [.235, .66], [.20, .80], [-.06, .91]]));
        pts.push([cx + W * .04, H * .925], [cx - W * .08, H * .945], ...left([[.94, .915], [.70, .835], [.44, .765], [.24, .775], [.135, .85], [.20, .935], [.36, .945], [.475, .86], [.50, .73], [.57, .58], [.635, .42], [.585, .235], [.40, .125], [.20, .175], [.105, .32], [.17, .465], [.36, .515], [.58, .475], [.755, .375], [.835, .25]]));
        rest = pts.length - 1;
        pts.push(...left([[.90, .10], [1.03, -.09], [1.25, -.36]]));
    } else if (step === 1) { // a falling curl, then under the words and up the other side
        const n = 110, k = H * .108, m = Math.min(x0 * .315, 150);
        pts.push([L + m * 1.25, -300], [L + m * 1.0, -90]);
        for (let i = 0; i <= n; i++) {
            const s = i / n, a = s * 3.03 * TAU, e = mix(.90, 1.1, s);
            pts.push([L + 6 + m * e * Math.cos(a), mix(H * .115, H * .70, s) + k * e * Math.sin(a)]);
        }
        pts.push([x0 - 52, y1 + 34], [cx - 120, H - 56], [cx + 130, H - 56], [R - 50, H * .84], [R + 60, H * .62], [R + 10, H * .40], [R - 40, H * .22]);
        rest = pts.length - 1;
        pts.push([R, 40], [R + 90, -80], [R + 120, -280]);
    } else if (step === 2) { // two tall loops like handwriting, with the words between them
        const a = Math.min(x0 * .34, 150);
        const one = X => [[X + a * .93, cy + H * .13], [X + a, cy - H * .10], [X + a * .70, H * .165], [X, H * .09], [X - a * .74, H * .175], [X - a, cy - H * .08], [X - a * .72, cy + H * .17]];
        pts.push([-300, H * .84], [-80, H * .90], [L - a * .1, H * .86], ...one(L), [L + a * .35, H * .86], [x0 + 40, H - 56], [cx, H - 46], [x1 - 10, H - 56], [R - a * .15, H * .86], ...one(R), [R + a * .15, H * .82]);
        rest = pts.length + 1;
        pts.push([R + a * .75, H * .885], [R + a * 1.1, H * .90], [W + 80, H * .91], [W + 300, H * .88]);
    } else if (step === 3) { // one wide loop with the words inside it
        pts.push([W + 300, H * .46], [W + 60, H * .60], [R - 10, H * .79], ...arc(cx, cy, W * .418, H * .44, .175, .985), [R + L * .28, H * .66], [R + L * .14, H * .80], [R - L * .08, H * .905], [R - L * .45, H + 70]);
        rest = pts.length - 1;
        pts.push([R - L * .72, H + 220], [R - L * .85, H + 340]);
    } else { // one long line that carries the words
        pts.push([-280, H * .10], [-60, H * .24], [L * .62, H * .52], [x0 - 46, y1 + 26], [cx, H - 46], [x1 + 46, y1 + 26], [R + L * .22, H * .56], [R + L * .50, H * .26]);
        rest = pts.length - 1;
        pts.push([R + L * .55, H * .06], [R + L * .45, -280]);
    }
    // each figure starts on the side the one before leaves first, so two of them never pile up on the way
    if (step === 1 || step === 2)
        pts = pts.map(p => [W - p[0], p[1]]);
    return { pts: pts, rest: rest, soft: 34 };
}

function figures(b) { return [0, 1, 2, 3, 4].map(step => figure(step, b)); }

// The run into the icon: how gently it bends, per window size.
function endingSoft(b) { return b.narrow ? 12 : 30; }
