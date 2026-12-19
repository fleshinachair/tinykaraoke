// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// The CD+G player, copied from src/ui/web_ui.html (tests/queue_test.mjs checks that the two are the same).
"use strict";
function Cdg() { this.px = new Uint8Array(300 * 216); this.pal = new Uint16Array(16); this.reset(); }
Cdg.prototype.reset = function () { this.px.fill(0); this.pal.fill(0); this.pkt = 0; this.h = 0; this.v = 0; this.dirty = true; };
Cdg.prototype.packet = function (b, o) {
  this.pkt++;
  if ((b[o] & 63) !== 9) return;
  var ins = b[o + 1] & 63, d = o + 4, px = this.px, x, y, c;
  if (ins === 1) px.fill(b[d] & 15);                                     /* memory preset */
  else if (ins === 2) {                                                  /* border preset */
    c = b[d] & 15;
    for (y = 0; y < 216; y++) for (x = 0; x < 300; x++) if (y < 12 || y >= 204 || x < 6 || x >= 294) px[y * 300 + x] = c;
  } else if (ins === 6 || ins === 38) {                                  /* tile, tile XOR */
    var c0 = b[d] & 15, c1 = b[d + 1] & 15, row = b[d + 2] & 31, col = b[d + 3] & 63;
    if (row >= 18 || col >= 50) return;
    for (y = 0; y < 12; y++) {
      var bits = b[d + 4 + y] & 63, at = (row * 12 + y) * 300 + col * 6;
      for (x = 0; x < 6; x++) {
        c = (bits >> (5 - x)) & 1 ? c1 : c0;
        px[at + x] = ins === 38 ? (px[at + x] ^ c) & 15 : c;
      }
    }
  } else if (ins === 20 || ins === 24) this.scroll(b, d, ins === 24);   /* scroll preset, scroll copy */
  else if (ins === 30 || ins === 31) {                                   /* colour table, low / high */
    var base = ins === 31 ? 8 : 0;
    for (var i = 0; i < 8; i++) {
      var hi = b[d + 2 * i] & 63, lo = b[d + 2 * i + 1] & 63;
      this.pal[base + i] = (((hi >> 2) & 15) << 8) | ((((hi & 3) << 2) | ((lo >> 4) & 3)) << 4) | (lo & 15);
    }
  } else return;
  this.dirty = true;
};
Cdg.prototype.scroll = function (b, d, copy) {
  var colour = b[d] & 15, hs = b[d + 1] & 63, vs = b[d + 2] & 63, hc = (hs >> 4) & 3, vc = (vs >> 4) & 3;
  this.h = Math.min(5, hs & 7);
  this.v = Math.min(11, vs & 15);
  var dx = hc === 1 ? 6 : hc === 2 ? -6 : 0, dy = vc === 1 ? 12 : vc === 2 ? -12 : 0;
  if (!dx && !dy) return;
  var src = this.px.slice(), px = this.px;
  for (var y = 0; y < 216; y++) {
    for (var x = 0; x < 300; x++) {
      var sy = y - dy, sx = x - dx;
      px[y * 300 + x] = sy >= 0 && sy < 216 && sx >= 0 && sx < 300 ? src[sy * 300 + sx]
        : copy ? src[((sy + 216) % 216) * 300 + (sx + 300) % 300] : colour;
    }
  }
};
/* Scale2x (AdvanceMAME): doubles an image of palette indexes, rounding the stair-steps of diagonals and curves
 * and leaving flat areas and straight edges alone. Done twice, the 288 x 192 CD+G text becomes 1152 x 768 with
 * smooth outlines instead of big square pixels; the browser smooths the rest of the way to the screen. */
function scale2x(s, w, h, d) {
  var w2 = w * 2;
  for (var y = 0; y < h; y++) {
    var ro = y * w, up = (y ? y - 1 : 0) * w, dn = (y < h - 1 ? y + 1 : y) * w, o = y * 2 * w2;
    for (var x = 0; x < w; x++) {
      var e = s[ro + x], b = s[up + x], hh = s[dn + x], l = s[ro + (x ? x - 1 : 0)], r = s[ro + (x < w - 1 ? x + 1 : x)];
      var p = o + x * 2;
      if (b !== hh && l !== r) {
        d[p] = l === b ? l : e; d[p + 1] = b === r ? r : e;
        d[p + w2] = l === hh ? l : e; d[p + w2 + 1] = hh === r ? r : e;
      } else { d[p] = d[p + 1] = d[p + w2] = d[p + w2 + 1] = e; }
    }
  }
}
var S1 = new Uint8Array(288 * 192), S2 = new Uint8Array(576 * 384), S4 = new Uint8Array(1152 * 768);
/* the 288 x 192 inside the border, moved by the scroll offsets, drawn at four times the size */
Cdg.prototype.draw = function (img) {
  var px = this.px, pal = this.pal, k = 0;
  for (var y = 0; y < 192; y++) {
    var r = (12 + y + this.v) * 300 + 6 + this.h;
    for (var x = 0; x < 288; x++) S1[k++] = px[r + x];
  }
  scale2x(S1, 288, 192, S2);
  scale2x(S2, 576, 384, S4);
  var out = img.data, lut = new Uint32Array(16), i;
  for (i = 0; i < 16; i++) { var c = pal[i]; lut[i] = ((c >> 8) & 15) * 17 | (((c >> 4) & 15) * 17) << 8 | ((c & 15) * 17) << 16 | 255 << 24; }
  var o32 = new Uint32Array(out.buffer, out.byteOffset, out.length >> 2);       /* little-endian RGBA */
  for (i = 0; i < S4.length; i++) o32[i] = lut[S4[i]];
  this.dirty = false;
};
