// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// The notes of the line being sung, as bars that fill where they are hit, for songs whose file has the tune.
"use strict";

// The Move scores (src/dsp/notes.c); this only shows it. What comes in: live reports of the pitch sung, whether
// it is the note asked for, and since when; each good until the next. LAG: the Move judges the singer this much behind the music.
// WHOLE: a note held this much of its length is a whole one, as in the score.
// LATE: the bars fill this much behind that, so that a report has come in before its moment is drawn.
var LAG = 60, LATE = 180, WHOLE = 0.75, GOLDEN = 1, FREE = 2, RAP = 3;

function NoteLane(notes, lines) {
  var segs = this.segs = [], j = 0;
  lines.forEach(function (l, i) {
    var to = i + 1 < lines.length ? lines[i + 1][0] - 100 : Infinity, a = [];
    for (; j < notes.length && notes[j][0] < to; j++) a.push(notes[j]);
    if (!a.length) return;
    var lo = Infinity, hi = -Infinity;
    a.forEach(function (n) { lo = Math.min(lo, n[2]); hi = Math.max(hi, n[2]); });
    var pad = Math.max(1, (12 - (hi - lo)) / 2);     // an octave at least, so a small step looks small
    segs.push({ 0: a[0][0], 1: a[a.length - 1][1], lo: lo - pad, hi: hi + pad,
                notes: a.map(function (n) { return { t0: n[0], t1: n[1], row: n[2], kind: n[3], hits: [], hit: 0 }; }), off: [] });
  });
  this.seg = -1;
  this.seen = null;       // where in the song the last piece ended
  this.now = null;        // the last report: sung (0 = nothing), hit
  this.whole = false;     // the line on show was followed from its start
  this.said = null;       // { text, at }: praise for the last line
}

// live: a report from the Move
NoteLane.prototype.live = function (l) {
  var at = l.since - LAG;
  if (this.seen !== null && at > this.seen && at < this.seen + 3000) this.run(at);      // until then it was the last one
  this.now = l.sung > 0 ? { sung: l.sung, hit: l.hit === 1 } : null;
};

// run carries the last report on to t.
NoteLane.prototype.run = function (t) {
  var a = this.seen;
  if (a === null || t < a - 1000 || t > a + 3000) { this.seen = t; this.whole = false; this.clear(t); return; }   // a seek
  if (t <= a) return;
  this.seen = t;
  var s = this.now, g;
  if (!s) return;
  for (var i = 0; i < this.segs.length; i++) {
    g = this.segs[i];
    if (g[1] <= a) continue;
    if (g[0] >= t) break;
    g.notes.forEach(function (n) {
      var b = Math.max(a, n.t0), e = Math.min(t, n.t1);
      if (e <= b) return;
      if (s.hit) { add(n.hits, b, e, 0); n.hit += e - b; }
      else if (n.kind !== FREE && n.kind !== RAP) add(g.off, b, e, rowOf(s.sung, n.row));
    });
  }
};
// rowOf: the pitch sung (a MIDI number), in the octave nearest the note asked for (0 = C4), to half a semitone
function rowOf(sung, row) {
  var d = sung - 60 - row;
  return row + Math.round(2 * (d - 12 * Math.round(d / 12))) / 2;
}
function add(list, a, b, row) {
  var l = list[list.length - 1];
  if (l && a - l[1] < 30 && Math.abs(l[2] - row) < 0.6) l[1] = b; else list.push([a, b, row]);
}
// after a seek (or the song again), what lies ahead is unsung
NoteLane.prototype.clear = function (t) {
  this.segs.forEach(function (g) { if (g[1] > t) { g.off = []; g.notes.forEach(function (n) { n.hits = []; n.hit = 0; }); } });
};
// share of a line sung: each note up to whole, golden ones twice, freestyle left out; -1 if there is nothing to sing
NoteLane.prototype.share = function (g) {
  var got = 0, all = 0;
  g.notes.forEach(function (n) {
    var len = n.t1 - n.t0, w = n.kind === FREE ? 0 : n.kind === GOLDEN ? 2 * len : len;
    all += w;
    got += w * Math.min(1, n.hit / (WHOLE * len));
  });
  return all ? got / all : -1;
};
function praise(x) { return x >= 0.9 ? "Perfect!" : x >= 0.75 ? "Great!" : x >= 0.5 ? "Good" : ""; }

// at: brings it to ms (the music's time) and returns the line to show, or null
NoteLane.prototype.at = function (ms) {
  var i = lineAt(this.segs, ms), was = this.segs[this.seg], text;
  this.run(ms - LAG - LATE);
  if (i !== this.seg) {
    if (was && i === this.seg + 1 && this.whole && (text = praise(this.share(was)))) this.said = { text: text, at: ms };
    this.whole = i >= 0 && ms <= this.segs[i][0] + 300;
    this.seg = i;
  } else if (was && i === this.segs.length - 1 && this.whole && ms > was[1] + LAG + LATE + 60) {      // the last line
    if ((text = praise(this.share(was)))) this.said = { text: text, at: ms };
    this.whole = false;
  }
  if (this.said && (ms < this.said.at || ms > this.said.at + 1600)) this.said = null;
  return i < 0 ? null : this.segs[i];
};

NoteLane.prototype.draw = function (c, ms, playing) {
  var w = c.clientWidth, h = c.clientHeight, g = this.at(ms), ctx = this.ctx || (this.ctx = c.getContext("2d"));
  if (c.width !== w || c.height !== h) { c.width = w; c.height = h; }
  ctx.clearRect(0, 0, w, h);
  if (!g) return;
  var side = w * 0.04, span = Math.max(2000, g[1] - g[0]), bar = Math.max(8, Math.min(h / 7, h / (g.hi - g.lo + 1) * 1.7));
  var X = function (t) { return side + (t - g[0]) / span * (w - 2 * side); };
  var Y = function (r) { r = Math.max(g.lo, Math.min(g.hi, r)); return h - bar / 2 - 2 - (r - g.lo) / (g.hi - g.lo) * (h - bar - 4); };
  var box = function (a, b, r, tall) {
    var x = X(a), ww = Math.max(tall, X(b) - x - 2);
    ctx.beginPath();
    if (ctx.roundRect) ctx.roundRect(x, Y(r) - tall / 2, ww, tall, tall / 2); else ctx.rect(x, Y(r) - tall / 2, ww, tall);
  };
  ctx.lineWidth = 1;
  ctx.strokeStyle = "#1d1a26";
  for (var r = Math.ceil(g.lo); r <= g.hi; r += 2) { ctx.beginPath(); ctx.moveTo(side, Y(r)); ctx.lineTo(w - side, Y(r)); ctx.stroke(); }
  g.notes.forEach(function (n) {
    var gold = n.kind === GOLDEN;
    box(n.t0, n.t1, n.row, bar);
    ctx.fillStyle = gold ? "#4d3d10" : n.kind === FREE ? "#1a1722" : "#3a3549";
    ctx.fill();
    if (n.hits.length) {
      ctx.save();
      ctx.clip();
      ctx.fillStyle = gold ? "#ffcb3d" : "#3fe0ff";
      n.hits.forEach(function (p) { ctx.fillRect(X(p[0]), Y(n.row) - bar / 2, Math.max(1, X(p[1]) - X(p[0])), bar); });
      ctx.restore();
    }
    if (gold || n.hit >= WHOLE * (n.t1 - n.t0)) {                       // golden; or a whole one
      box(n.t0, n.t1, n.row, bar);
      ctx.lineWidth = Math.max(2, bar / 10);
      ctx.strokeStyle = n.hit >= WHOLE * (n.t1 - n.t0) ? "#f4f1fb" : "#ffcb3d";
      ctx.stroke();
    }
  });
  ctx.fillStyle = "#ff3d94";                                            // sung, but not the note
  g.off.forEach(function (p) { if (p[1] - p[0] > 70) { box(p[0], p[1], p[2], bar * 0.4); ctx.fill(); } });   // not a slide into the note
  if (playing && ms > g[0] - 100 && ms < g[1] + 400) {
    ctx.fillStyle = "#f4f1fb";
    ctx.fillRect(X(Math.min(ms, g[0] + span)) - 1, 0, Math.max(2, h / 90), h);
  }
  if (this.said) {
    var k = (ms - this.said.at) / 1600;
    ctx.globalAlpha = k < 0.7 ? 1 : Math.max(0, (1 - k) / 0.3);
    ctx.font = "800 " + Math.round(h * 0.28) + "px system-ui, sans-serif";
    ctx.textAlign = "right";                                            // the next line starts on the left
    ctx.textBaseline = "middle";
    ctx.lineWidth = h * 0.06;
    ctx.lineJoin = "round";
    ctx.strokeStyle = "#0b0a10";
    ctx.strokeText(this.said.text, w - side, h / 2);
    ctx.fillStyle = "#ffcb3d";
    ctx.fillText(this.said.text, w - side, h / 2);
    ctx.globalAlpha = 1;
  }
};
