// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// /lyrics: the ambient background behind the words. The Move measures each song once (viz.h: how loud the
// bass, the middle and the top are, 25 times a second); this looks the reading up by the playhead, so the
// picture stays with the music through a seek or a pause. Drawn small (the browser scales it up, which is the
// blur we want) and thinned out if the device can't keep up.
"use strict";

// vizDecode: the profile as the Move sends it ({hz, d: base64}) -> {hz, n, a: Uint8Array of bass, middle, top}; null if there is none.
function vizDecode(p) {
  if (!p || !p.d || !p.hz) return null;
  var bin = atob(p.d), a = new Uint8Array(bin.length);
  for (var i = 0; i < bin.length; i++) a[i] = bin.charCodeAt(i);
  return { hz: p.hz, n: Math.floor(a.length / 3), a: a };
}

// vizAt: [bass, middle, top, kick] at ms, each 0..1 (kick: how far the bass just rose above where it was a third of a second ago).
function vizAt(v, ms) {
  var out = [0, 0, 0, 0];
  if (!v || v.n < 2 || ms < 0) return out;
  var x = ms * v.hz / 1000, i = Math.min(v.n - 2, Math.floor(x)), f = Math.min(1, x - i);
  if (x >= v.n) return out;
  for (var b = 0; b < 3; b++) out[b] = (v.a[i * 3 + b] * (1 - f) + v.a[(i + 1) * 3 + b] * f) / 255;
  var was = 0, k = 0;
  for (var j = Math.max(0, i - 8); j < i - 1; j++, k++) was += v.a[j * 3];
  out[3] = k ? Math.max(0, Math.min(1, (out[0] - was / k / 255) * 2.2)) : 0;
  return out;
}

var AMB_COLORS = { cyan: [63, 224, 255], pink: [255, 61, 148], amber: [255, 182, 61], violet: [150, 90, 255], gold: [255, 206, 92] };
var AMB_BG = [11, 10, 16];

function Ambient(canvas) {
  this.cv = canvas;
  this.cx = canvas.getContext ? canvas.getContext("2d") : null;
  this.mode = "bokeh";
  this.v = null;
  this.W = 256; this.H = 144;
  this.lvl = [0.15, 0.15, 0.15, 0];                 // what is drawn: the reading, eased
  this.side = 0;                                    // 0 cyan, 1 amber (a duel): eased
  this.last = -1e9; this.t0 = 0;
  this.sw = null;                                   // the swirl's layout, once it is drawn
  this.wave = null;                                 // a line sung well: { k: how well, at: when it set off, side }
  this.cost = []; this.gaps = []; this.cut = 0;     // how long a frame took, how far apart they came; what has been given up
  this.dots = [];
  for (var i = 0; i < 30; i++) {                    // the bokeh's lights: always the same ones, so they drift rather than jump
    var r = ((i * 7919) % 1000) / 1000, q = ((i * 104729) % 1000) / 1000, s = ((i * 1299709) % 1000) / 1000;
    this.dots.push({ x: r, y: q, rad: 0.025 + 0.06 * s * s, sp: 0.004 + 0.012 * r, sw: 0.02 + 0.04 * q, ph: s * 6.28, band: i % 3, col: i % 3 });
  }
  this.fit();
  this.show();
}
// fit: the canvas takes the screen's shape, so the lights stay round on a phone held upright; the cheaper size is half the lines
Ambient.prototype.fit = function () {
  var a = typeof innerWidth === "number" && innerHeight ? innerWidth / innerHeight : 16 / 9, h = this.cut ? 72 : 144;
  a = Math.max(0.5, Math.min(2.4, a));
  this.W = Math.round(h * a); this.H = h;
  this.cv.width = this.W; this.cv.height = this.H;
  if (this.sw) this.layOut();                       // the swirl is laid out for one size
};
Ambient.prototype.show = function () { this.cv.hidden = this.mode === "off" || this.cut >= 2; };
Ambient.prototype.setMode = function (m) {
  if (m === this.mode) return;
  this.mode = m === "off" || m === "aurora" || m === "swirl" ? m : "bokeh";
  this.show();
  if (this.mode === "off" && this.cx) this.cx.clearRect(0, 0, this.W, this.H);
};
Ambient.prototype.setProfile = function (v) { this.v = v; };
// cheer: a line was sung well (k 0..1): a wave of gold goes up through the lights. In a duel (side 0 or 1) it has the singer's own colour, only paler.
Ambient.prototype.cheer = function (k, side) {
  if (k > 0 && this.mode !== "off" && this.cut < 2) this.wave = { k: Math.min(1, k), at: this.last, side: side };
};
// waveAt: how much of a wave that set off `sec` ago is felt at distance d (0: the bottom middle, 1: a screen's height away), 0..1
function waveAt(sec, d) {
  var u = sec - d * 0.8;
  return u <= 0 ? 0 : Math.min(1, u / 0.2) * Math.exp(-Math.max(0, u - 0.2) / 0.5);
}
Ambient.prototype.lit = function (x, y) {           // the wave at a point of the canvas
  return this.wave ? this.wave.k * waveAt((this.last - this.wave.at) / 1000, Math.hypot(x - this.W / 2, this.H * 1.05 - y) / this.H) : 0;
};

function mix(a, b, k) { return [a[0] + (b[0] - a[0]) * k, a[1] + (b[1] - a[1]) * k, a[2] + (b[2] - a[2]) * k]; }
function rgba(c, a) { return "rgba(" + (c[0] | 0) + "," + (c[1] | 0) + "," + (c[2] | 0) + "," + a.toFixed(3) + ")"; }

// glow: a soft round light at (x, y) of radius r (in the canvas's pixels)
Ambient.prototype.glow = function (x, y, r, c, a, hard) {
  var g = this.cx.createRadialGradient(x, y, 0, x, y, r);
  g.addColorStop(0, rgba(c, a * (hard ? 0.55 : 1)));
  g.addColorStop(hard ? 0.8 : 0.5, rgba(c, a * (hard ? 0.8 : 0.45)));
  g.addColorStop(1, rgba(c, 0));
  this.cx.fillStyle = g;
  this.cx.fillRect(x - r, y - r, 2 * r, 2 * r);
};

// frame: called every animation frame; draws at most 30 a second. ms: the playhead; playing: it moves; side: whose turn in a duel (-1: not a duel)
Ambient.prototype.frame = function (t, ms, playing, side) {
  if (this.mode === "off" || this.cut >= 2 || !this.cx) return;
  if (t - this.last < 32) return;
  var dt = Math.min(200, t - this.last);
  if (this.last > 0) this.gaps.push(dt);
  this.last = t;
  var started = performance.now();
  var r = playing ? vizAt(this.v, ms) : [0, 0, 0, 0];
  if (!playing) {                                   // between songs, or paused: a slow glow
    r = [0.16 + 0.07 * Math.sin(t / 2600), 0.16 + 0.07 * Math.sin(t / 3100 + 1), 0.12 + 0.05 * Math.sin(t / 2100 + 2), 0];
  } else if (!this.v) {                             // not measured (yet): a gentle swell instead
    r = [0.3 + 0.15 * Math.sin(t / 1900), 0.3 + 0.15 * Math.sin(t / 2300 + 1), 0.25 + 0.1 * Math.sin(t / 1300 + 2), 0];
  }
  var k = 1 - Math.exp(-dt / 90);                   // up fast, down slow: a drum is a flash, not a flicker
  for (var i = 0; i < 4; i++) {
    var up = r[i] > this.lvl[i];
    this.lvl[i] += (r[i] - this.lvl[i]) * (up ? Math.min(1, k * 2.5) : 1 - Math.exp(-dt / (i === 3 ? 160 : 420)));
  }
  this.side += ((side === 1 ? 1 : 0) - this.side) * (1 - Math.exp(-dt / 700));
  var cx = this.cx, W = this.W, H = this.H, sec = t / 1000;
  cx.globalCompositeOperation = "source-over";
  cx.fillStyle = rgba(AMB_BG, 1);
  cx.fillRect(0, 0, W, H);
  cx.globalCompositeOperation = "lighter";
  var lead = side < 0 ? AMB_COLORS.cyan : mix(AMB_COLORS.cyan, AMB_COLORS.amber, this.side);
  var cols = side < 0 ? [AMB_COLORS.cyan, AMB_COLORS.pink, AMB_COLORS.amber] : [lead, AMB_COLORS.pink, lead];
  var w = this.wave;
  if (w && t - w.at > 4000) w = this.wave = null;
  this.shine = !w || w.side < 0 ? AMB_COLORS.gold : mix(w.side ? AMB_COLORS.amber : AMB_COLORS.cyan, [255, 255, 255], 0.45);
  if (this.mode === "bokeh") this.drawBokeh(sec, dt, cols); else if (this.mode === "swirl") this.drawSwirl(dt, cols); else this.drawAurora(sec, cols);
  var cost = performance.now() - started;
  this.cost.push(cost);
  if (this.cost.length >= 90) this.check();
};

Ambient.prototype.drawAurora = function (sec, cols) {
  var W = this.W, H = this.H, L = this.lvl;
  for (var i = 0; i < 5; i++) {
    var band = i < 2 ? 0 : i < 4 ? 1 : 2, lv = L[band], p = i * 1.7;
    var x = W * (0.5 + 0.42 * Math.sin(sec * (0.11 + 0.037 * i) + p));
    var y = H * (0.5 + 0.34 * Math.sin(sec * (0.083 + 0.029 * i) + p * 1.3));
    var rad = H * (0.55 + 0.35 * lv + 0.2 * L[3] * (band === 0 ? 1 : 0.4));
    var b = this.lit(x, y);
    this.glow(x, y, rad, mix(cols[i % 3], this.shine, 0.8 * b), 0.045 + 0.11 * lv + 0.05 * L[3] * (band === 0 ? 1 : 0) + 0.08 * b, false);
  }
};

Ambient.prototype.drawBokeh = function (sec, dt, cols) {
  var W = this.W, H = this.H, L = this.lvl;
  var b = this.lit(W * 0.5, H);
  this.glow(W * 0.5, H * 1.05, H * 0.9, mix(cols[0], this.shine, b), 0.05 + 0.09 * L[0] + 0.12 * b, false);        // a warm floor under the lights
  for (var i = 0; i < this.dots.length; i++) {
    var d = this.dots[i], lv = L[d.band];
    b = this.lit(W * d.x, H * d.y);
    d.y -= d.sp * dt / 1000 * (1 + L[3] + 4 * b);
    if (d.y < -0.1) { d.y = 1.1; }
    var x = W * (d.x + d.sw * Math.sin(sec * 0.4 + d.ph)), y = H * d.y;
    var tw = 0.6 + 0.4 * Math.sin(sec * (0.7 + d.sw * 6) + d.ph);
    var rad = H * d.rad * (1 + 0.5 * lv + 0.6 * L[3] * (d.band === 0 ? 1 : 0.3) + 0.3 * b);
    this.glow(x, y, rad, mix(cols[d.col], this.shine, 0.85 * b), 0.04 + 0.22 * lv * tw + 0.06 * tw + 0.22 * b, true);
  }
};

// The swirl: three broad bands of colour wound round the middle, like ink turning slowly in water. Worked out for a
// fifth of the canvas's lines (it has no detail to lose) and stretched over it. The music lights the bands and
// hurries them a little; the time they run on is their own, so a change of speed is never a jump.
Ambient.prototype.layOut = function () {
  var z = this.cut ? 4 : 5, h = Math.round(this.H / z), w = Math.round(this.W / z), n = w * h, c = document.createElement("canvas"), s;
  c.width = w; c.height = h;
  s = this.sw = { c: c, cx: c.getContext("2d"), w: w, h: h, r: new Float32Array(n), a: new Float32Array(n), pull: new Float32Array(n), far: new Uint8Array(n), T: this.sw ? this.sw.T : 40 };
  s.img = s.cx.createImageData(w, h);
  for (var i = 0; i < n; i++) {
    var x = ((i % w) + 0.5 - w / 2) / h, y = (Math.floor(i / w) + 0.5 - h / 2) / h;
    s.r[i] = Math.hypot(x, y);
    s.a[i] = Math.atan2(y, x);
    s.pull[i] = Math.exp(-1.7 * s.r[i]);            // the middle is wound further than the rim
    s.far[i] = Math.min(63, Math.round(32 * Math.hypot(x, 0.55 - y)));      // from the foot of the screen, where a wave sets off
    s.img.data[4 * i + 3] = 255;
  }
};
Ambient.prototype.drawSwirl = function (dt, cols) {
  if (!this.sw) this.layOut();
  var s = this.sw, L = this.lvl, d = s.img.data, sin = Math.sin, cos = Math.cos, shine = this.shine, bg = AMB_BG, c0 = cols[0], c1 = cols[1], c2 = cols[2];
  var T = s.T += dt / 1000 * (1 + 0.5 * L[1] + 0.8 * L[3]);
  var twist = 4.6 + 0.9 * sin(T * 0.07), turn = T * 0.11;
  var g0 = 0.06 + 0.13 * L[0] + 0.05 * L[3], g1 = 0.055 + 0.14 * L[1], g2 = 0.05 + 0.13 * L[2], lit = [];
  for (var j = 0; j < 64; j++) lit.push(this.wave ? this.wave.k * waveAt((this.last - this.wave.at) / 1000, j / 32) : 0);
  for (var i = 0, n = s.w * s.h; i < n; i++) {
    var a = s.a[i] + twist * s.pull[i] + turn, u = s.r[i] * cos(a), v = s.r[i] * sin(a);
    var p = u + 0.2 * sin(3.1 * v + T * 0.23), q = v + 0.2 * sin(2.7 * u - T * 0.19);
    var f0 = 0.5 + 0.5 * sin(5.2 * p + T * 0.17), f1 = 0.5 + 0.5 * sin(4.6 * q - T * 0.13 + 1), f2 = 0.5 + 0.5 * sin(3.8 * (p - q) + T * 0.11 + 3);
    f0 *= f0 * g0; f1 *= f1 * g1; f2 *= f2 * g2;
    var b = lit[s.far[i]], own = 1 - 0.7 * b, gold = b * (0.04 + 1.1 * (f0 + f1 + f2));
    for (var k = 0; k < 3; k++) d[4 * i + k] = bg[k] + own * (f0 * c0[k] + f1 * c1[k] + f2 * c2[k]) + gold * shine[k];
  }
  s.cx.putImageData(s.img, 0, 0);
  this.cx.globalCompositeOperation = "source-over";
  this.cx.imageSmoothingEnabled = true;
  this.cx.drawImage(s.c, 0, 0, this.W, this.H);
};

// check: a device that can't keep up gets less: half the resolution first, then a plain background
Ambient.prototype.check = function () {
  var c = this.cost, g = this.gaps, sc = 0, sg = 0, i;
  for (i = 0; i < c.length; i++) sc += c[i];
  for (i = 0; i < g.length; i++) sg += g[i];
  var slow = sc / c.length > 10 || (g.length > 40 && sg / g.length > 70);
  this.cost = []; this.gaps = [];
  if (!slow) return;
  this.cut++;
  if (this.cut === 1) this.fit();
  else this.show();
};

if (typeof module !== "undefined") module.exports = { vizDecode: vizDecode, vizAt: vizAt, waveAt: waveAt };
