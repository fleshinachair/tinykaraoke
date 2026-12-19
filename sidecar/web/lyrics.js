// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// What every page shares: the live connection, the playhead between two reports, and the lyrics.
"use strict";

// connect opens the event stream (the browser opens it again by itself when it drops). The singer's meter
// ("live", ten a second) only comes to a page that takes it.
function connect(on) {
  var es = new EventSource("/api/events" + (on.live ? "?live=1" : ""));
  ["state", "pos", "ended", "live"].forEach(function (k) {
    es.addEventListener(k, function (e) { if (on[k]) on[k](JSON.parse(e.data)); });
  });
  es.onerror = function () { if (on.down) on.down(); };
  return es;
}

// Playhead: the Move says where it is once a second; in between it runs on this device's own clock. A small
// difference is worked off over a second so the lyrics never twitch, a big one (a seek, a new song) is a jump.
function Playhead() { this.gen = 0; this.playing = false; this.base = 0; this.at = 0; this.off = 0; this.offAt = 0; }
Playhead.prototype.now = function (t) {
  var off = this.off * Math.max(0, 1 - (t - this.offAt) / 1000);
  return Math.max(0, this.base + (this.playing ? t - this.at : 0) + off);
};
Playhead.prototype.set = function (p, t) {
  var was = this.now(t), same = p.gen === this.gen && this.playing && p.playing;
  this.gen = p.gen;
  this.playing = p.playing;
  this.base = p.pos_ms + (p.playing ? p.age_ms || 0 : 0);
  this.at = t;
  this.off = 0;
  var d = was - this.base;
  if (same && Math.abs(d) < 400) { this.off = d; this.offAt = t; }
};

// KeyGauge: how much of the last few seconds of singing was in key, 0 to 1. Not how flat or sharp on average:
// those cancel out, and everybody would look in tune. Each moment counts as in the score (kar_score_acc_cents:
// all of it within 20 cents of a note that fits, none from 50). Singing any old note is right now and then too,
// by the width of the notes' targets: 41% of the time in a major or minor key, 70% with all twelve notes. That
// is the empty end of the gauge.
function KeyGauge() { this.mid = this.avg = -1; this.level = 0; this.t = 0; this.good = false; }
KeyGauge.prototype.move = function (cents, keyed, t) {   // cents: null while nobody sings
  var dt = Math.min(100, Math.max(0, t - this.t)), k = 1 - Math.exp(-dt / 1200), luck = keyed ? 0.41 : 0.7;
  this.t = t;
  if (cents === null) return;
  var ok = Math.max(0, Math.min(1, (50 - Math.abs(cents)) / 30));
  if (this.mid < 0) this.mid = this.avg = (luck + 0.95) / 2;        // start half full
  this.mid += k * (ok - this.mid);
  this.avg += k * (this.mid - this.avg);
  this.level = Math.max(0, Math.min(1, (this.avg - luck) / (0.95 - luck)));
  this.good = this.level >= (this.good ? 0.5 : 0.65);   // no flicker at the edge
};

// lineAt: the line to show at ms: the one being sung, or the next once the last is well over. -1 before any.
function lineAt(lines, ms) {
  var lo = 0, hi = lines.length;                     // the first line that starts after ms
  while (lo < hi) { var m = (lo + hi) >> 1; if (lines[m][0] <= ms) lo = m + 1; else hi = m; }
  var i = lo - 1;
  if (i + 1 < lines.length && (i < 0 || ms > lines[i][1] + 300) && lines[i + 1][0] - ms < 2500) i++;
  return i;
}

// LyricView draws a song's lyrics in box: as text, line by line, when the song has them as text (UltraStar,
// MIDI); as its own pictures when it is an MP3+G disc.
function LyricView(box) {
  var self = this;
  this.box = box;
  this.head = new Playhead();
  this.song = "";                                     // what is loaded: gen / words_rev / cdg
  this.lines = null;
  this.cdg = null;
  this.cdgData = null;
  this.line = -2;
  this.visible = true;
  this.note = document.createElement("p");
  this.note.className = "ly_note";
  this.roll = document.createElement("div");
  this.roll.className = "ly_roll";
  this.canvas = document.createElement("canvas");
  this.canvas.width = 1152;
  this.canvas.height = 768;
  this.canvas.setAttribute("role", "img");
  this.canvas.setAttribute("aria-label", "Lyrics");
  box.append(this.roll, this.canvas, this.note);
  this.show("", "The lyrics show here when a song is loaded.");
  (function frame(t) {
    if (self.visible && !document.hidden) self.draw(t === undefined ? performance.now() : t);
    requestAnimationFrame(frame);
  })();
}
LyricView.prototype.show = function (what, note) {
  this.roll.hidden = what !== "text";
  this.canvas.hidden = what !== "cdg";
  this.note.hidden = !note;
  this.note.textContent = note;
};
LyricView.prototype.state = function (s) {
  var n = s.now, key = !s.connected || !n.song ? "" : n.gen + "/" + s.words_rev + "/" + n.cdg, self = this;
  if (key === this.song) return;
  this.song = key;
  this.lines = null;
  this.cdgData = null;
  this.show("", key ? "" : "The lyrics show here when a song is loaded.");
  if (!key) return;
  fetch("/api/lyrics").then(function (r) { return r.json(); }).then(function (w) {
    if (key !== self.song) return;
    if (w.gen === n.gen && w.lines && w.lines.length) { self.show("text", ""); self.setLines(w.lines); return; }
    if (!n.cdg) return;                               // the Move is still copying them: another state will say so
    return fetch("/api/cdg?g=" + n.cdg).then(function (r) {
      if (!r.ok) throw new Error(r.status);
      return r.arrayBuffer();
    }).then(function (b) {
      if (key !== self.song) return;
      self.cdgData = new Uint8Array(b);
      self.cdg = new Cdg();
      self.show("cdg", "");
    });
  }).catch(function () { if (key === self.song) self.show("", "No lyrics for this song."); });
};
LyricView.prototype.setLines = function (lines) {
  var self = this;
  this.lines = lines;
  this.line = -2;
  this.roll.textContent = "";
  this.rows = lines.map(function (l) {
    var p = document.createElement("p");
    var spans = l[2].map(function (w) {
      var s = document.createElement("span");
      s.textContent = w[2].replace(/~/g, "");         // "~": the last syllable is held
      p.appendChild(s);
      return s;
    });
    self.roll.appendChild(p);
    return { p: p, spans: spans, sung: 0 };
  });
};
LyricView.prototype.draw = function (t) {
  var ms = this.head.now(t);
  if (this.lines) this.drawText(ms);
  else if (this.cdgData) this.drawCdg(ms);
};
LyricView.prototype.drawText = function (ms) {
  var i = lineAt(this.lines, ms), rows = this.rows, k;
  if (i !== this.line) {
    this.line = i;
    for (k = 0; k < rows.length; k++) {
      rows[k].p.className = k === i ? "on" : k < i ? "past" : "";
      if (k !== i) this.paint(rows[k], k < i ? rows[k].spans.length : 0);
    }
    var p = rows[Math.max(0, i)].p;
    this.roll.style.transform = "translateY(" + Math.round(this.box.clientHeight * 0.4 - p.offsetTop - p.offsetHeight / 2) + "px)";
  }
  if (i < 0) return;
  var w = this.lines[i][2], n = 0;
  while (n < w.length && w[n][0] <= ms) n++;
  this.paint(rows[i], n);
};
LyricView.prototype.paint = function (row, n) {
  if (row.sung === n) return;
  row.sung = n;
  row.spans.forEach(function (s, k) { s.className = k < n ? "sung" : ""; });
};
LyricView.prototype.drawCdg = function (ms) {
  var d = this.cdgData, c = this.cdg, to = Math.min(Math.floor(d.length / 24), Math.floor((ms + 50) * 0.3));   // 300 packets a second
  if (to < c.pkt) c.reset();
  while (c.pkt < to) c.packet(d, c.pkt * 24);
  if (!c.dirty) return;
  if (!this.ctx) { this.ctx = this.canvas.getContext("2d"); this.img = this.ctx.createImageData(1152, 768); }
  c.draw(this.img);
  this.ctx.putImageData(this.img, 0, 0);
};
