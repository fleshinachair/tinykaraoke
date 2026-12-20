// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// The guests' QR code on the TV page. qrCode is a copy of the Move's own (src/ui/ui.js): tests/queue_test.mjs compares them.
"use strict";

/* A QR code, version 2 (25 x 25 modules), error correction L, mask 0: up to 32 bytes, and the longest address
 * ("http://192.168.100.100:8088/host") is 32. Rows of 0 / 1 (1 = dark), or null if the text is too long. */
function qrCode(text) {
    const N = 25, DATA = 34, EC = 10, n = text.length;
    if (n > 32) return null;
    /* the bits: byte mode, the length, the text, then padding */
    const bits = [];
    const put = (v, c) => { for (let i = c - 1; i >= 0; i--) bits.push((v >> i) & 1); };
    put(4, 4);
    put(n, 8);
    for (let i = 0; i < n; i++) put(text.charCodeAt(i) & 255, 8);
    put(0, Math.min(4, DATA * 8 - bits.length));
    while (bits.length % 8) bits.push(0);
    for (let p = 0xEC; bits.length < DATA * 8; p ^= 0xEC ^ 0x11) put(p, 8);
    /* Reed-Solomon over GF(256), polynomial 0x11D */
    const exp = new Array(512), log = new Array(256);
    for (let i = 0, x = 1; i < 255; i++) { exp[i] = exp[i + 255] = x; log[x] = i; x <<= 1; if (x > 255) x ^= 0x11D; }
    const mul = (a, b) => a && b ? exp[log[a] + log[b]] : 0;
    let gen = [1];
    for (let i = 0; i < EC; i++) {
        const g = new Array(gen.length + 1).fill(0);
        gen.forEach((c, j) => { g[j] ^= c; g[j + 1] ^= mul(c, exp[i]); });
        gen = g;
    }
    const rem = new Array(EC).fill(0);
    for (let i = 0; i < DATA; i++) {
        let b = 0;
        for (let j = 0; j < 8; j++) b = b << 1 | bits[i * 8 + j];
        const f = b ^ rem.shift();
        rem.push(0);
        for (let j = 0; j < EC; j++) rem[j] ^= mul(gen[j + 1], f);
    }
    for (const r of rem) put(r, 8);
    /* the fixed parts; -1 = free for data */
    const m = [];
    for (let y = 0; y < N; y++) m.push(new Array(N).fill(-1));
    const finder = (cx, cy) => {
        for (let y = -4; y <= 4; y++) for (let x = -4; x <= 4; x++) {
            const d = Math.max(Math.abs(x), Math.abs(y)), X = cx + x, Y = cy + y;
            if (X >= 0 && X < N && Y >= 0 && Y < N) m[Y][X] = d === 2 || d === 4 ? 0 : 1;
        }
    };
    finder(3, 3); finder(N - 4, 3); finder(3, N - 4);
    for (let y = -2; y <= 2; y++) for (let x = -2; x <= 2; x++) m[18 + y][18 + x] = Math.max(Math.abs(x), Math.abs(y)) === 1 ? 0 : 1;
    for (let i = 8; i < N - 8; i++) m[6][i] = m[i][6] = i & 1 ? 0 : 1;
    /* the format (L, mask 0) with its check bits, twice, and the one module that is always dark */
    let fmt = 8 << 10;
    for (let i = 14; i >= 10; i--) if (fmt >> i & 1) fmt ^= 0x537 << (i - 10);
    fmt = (8 << 10 | fmt) ^ 0x5412;
    for (let i = 0; i < 15; i++) {
        const b = fmt >> i & 1;
        m[i < 6 ? i : i < 8 ? i + 1 : N - 15 + i][8] = b;
        m[8][i < 8 ? N - 1 - i : i === 8 ? 7 : 14 - i] = b;
    }
    m[N - 8][8] = 1;
    /* the data, in two-wide columns from the right, up and down, masked */
    let k = 0;
    for (let x = N - 1, up = true; x > 0; x -= 2, up = !up) {
        if (x === 6) x--;                                /* the timing column */
        for (let i = 0; i < N; i++) {
            const y = up ? N - 1 - i : i;
            for (let c = x; c > x - 2; c--)
                if (m[y][c] < 0) m[y][c] = (k < bits.length ? bits[k++] : 0) ^ ((y + c) % 2 === 0 ? 1 : 0);
        }
    }
    return m;
}

// drawQR puts text's code on a canvas, dark on white with the 4 modules of quiet a camera needs, in whole pixels
// for the style to scale. false if the text is too long.
function drawQR(canvas, text) {
  var rows = text ? qrCode(text) : null, px = 12, n, g;
  if (!rows) return false;
  n = rows.length + 8;
  canvas.width = canvas.height = n * px;
  g = canvas.getContext("2d");
  g.fillStyle = "#fff";
  g.fillRect(0, 0, n * px, n * px);
  g.fillStyle = "#000";
  rows.forEach(function (r, y) { r.forEach(function (on, x) { if (on) g.fillRect((x + 4) * px, (y + 4) * px, px, px); }); });
  return true;
}
