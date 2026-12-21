// The phone pages' own sums (sidecar/web/lyrics.js), and that their CD+G player is the remote's. Run by scripts/test.sh.
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const read = p => fs.readFileSync(new URL("../" + p, import.meta.url), "utf8").replace(/\r\n/g, "\n");
const page = read("src/ui/web_ui.html"), mine = read("sidecar/web/cdg.js");
assert.equal(mine.slice(mine.indexOf("function Cdg()")).trim(),
             page.slice(page.indexOf("function Cdg() {"), page.indexOf("var cdg = new Cdg()")).trim(),
             "sidecar/web/cdg.js has to be a copy of web_ui.html's CD+G player");

const ui = read("src/ui/ui.js"), qr = read("sidecar/web/qr.js");
assert.equal(qr.slice(qr.indexOf("/* A QR code"), qr.indexOf("// drawQR")).trim(), ui.slice(ui.indexOf("/* A QR code"), ui.indexOf("let qrFor")).trim(),
             "sidecar/web/qr.js has to have a copy of ui.js's qrCode");

const ctx = {};
vm.createContext(ctx);
vm.runInContext(read("sidecar/web/lyrics.js") + read("sidecar/web/notes.js").replace(/"use strict";/, "") + "\nthis.NoteLane = NoteLane; this.Playhead = Playhead; this.lineAt = lineAt; this.KeyGauge = KeyGauge; this.cheerOf = cheerOf; this.praise = praise; this.setStars = setStars; this.duelOf = duelOf; this.duelAt = duelAt; this.breakAt = breakAt; this.clearBackdrop = clearBackdrop; this.clockText = clockText; this.songParts = songParts;", ctx);
{
  const re = s => s.slice(s.indexOf(".replace(/^[A-Z]"), s.indexOf(", \"\")", s.indexOf(".replace(/^[A-Z]")));
  assert.equal(re(read("sidecar/web/lyrics.js")), re(ui), "songParts drops a disc code as ui.js's splitName does");
  for (const [n, artist, title] of [["VSPH01-101 - 10CC - I'm Not in Love", "10CC", "I'm Not in Love"], ["UB40 - Kingston Town", "UB40", "Kingston Town"],
                                     ["Daft Punk ft Pharrell Williams - Get Lucky", "Daft Punk ft Pharrell Williams", "Get Lucky"], ["Twinkle Test", "", "Twinkle Test"],
                                     ["SF001-01 - Abba - Waterloo", "Abba", "Waterloo"]]) {
    const p = ctx.songParts(n);
    assert.equal(p.artist + "|" + p.title, artist + "|" + title, "songParts " + n);
  }
}
const near = (a, b, why) => assert.ok(Math.abs(a - b) < 1, `${why}: ${a}, want ${b}`);

// the playhead runs between reports, and never jumps for a small difference
const p = new ctx.Playhead();
p.set({ gen: 1, pos_ms: 1000, playing: true, age_ms: 50 }, 5000);
near(p.now(5000), 1050, "a report that took a while");
near(p.now(5500), 1550, "runs on");
p.set({ gen: 1, pos_ms: 2150, playing: true }, 6000);
near(p.now(6000), 2050, "100 ms behind: no jump");
near(p.now(6500), 2600, "half made up");
near(p.now(7000), 3150, "made up after a second");
p.set({ gen: 1, pos_ms: 60000, playing: true }, 7000);
near(p.now(7000), 60000, "a seek jumps");
p.set({ gen: 1, pos_ms: 60500, playing: false }, 7500);
near(p.now(9000), 60500, "paused");
p.set({ gen: 2, pos_ms: 0, playing: true }, 9000);
near(p.now(9100), 100, "a new song");

// the line to show
const L = [[1000, 2000, []], [2100, 3000, []], [20000, 21000, []]];
const at = ms => ctx.lineAt(L, ms);
assert.deepEqual([-5000, 0, 1500, 2050, 2100, 3200, 3301, 17000, 17600, 20500, 99999].map(at), [-1, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2]);
assert.equal(ctx.lineAt([], 5), -1);
// the in-key meter: tells good singing from bad, and does it calmly
{
    let seed = 7;
    const rnd = () => (seed = seed * 16807 % 2147483647) / 2147483647;
    const gauss = () => Math.sqrt(-2 * Math.log(rnd())) * Math.cos(2 * Math.PI * rnd());
    const major = [0, 200, 400, 500, 700, 900, 1100, 1200];
    const off = (c, keyed) => {                         // cents from the nearest note that fits, as the engine says it
        if (!keyed) return c - 100 * Math.round(c / 100);
        c = ((c % 1200) + 1200) % 1200;
        return major.map(m => c - m).reduce((a, b) => Math.abs(b) < Math.abs(a) ? b : a);
    };
    const sing = (keyed, note) => {                     // 60 s of half-second notes: the mean level, its range, its speed
        const g = new ctx.KeyGauge();
        let t = 0, sum = 0, n = 0, lo = 1, hi = 0, fast = 0, was = 0;
        for (let k = 0; k < 120; k++) {
            const c = note();
            for (let i = 0; i < 30; i++) {
                g.move(off(c + 15 * Math.sin(t / 29), keyed), keyed, t += 1000 / 60);
                if (k > 10) { sum += g.level; n++; lo = Math.min(lo, g.level); hi = Math.max(hi, g.level); fast = Math.max(fast, Math.abs(g.level - was) * 60); }
                was = g.level;
            }
        }
        return { mean: sum / n, lo, hi, fast, g, t };
    };
    for (const keyed of [true, false]) {
        const at = sd => () => major[Math.floor(rnd() * 7)] + sd * gauss();
        const good = sing(keyed, at(10)), fair = sing(keyed, at(25)), poor = sing(keyed, at(45)), any = sing(keyed, () => rnd() * 1200);
        const say = [good, fair, poor, any].map(x => x.mean.toFixed(2) + " (" + x.lo.toFixed(2) + "-" + x.hi.toFixed(2) + ")").join(", ");
        if (process.argv[2]) console.log(keyed ? "in key" : "in tune", "good, fair, poor, any note:", say, "fastest", poor.fast.toFixed(2), "a second");
        assert.ok(good.mean > 0.85 && good.mean > fair.mean + 0.1 && fair.mean > poor.mean + 0.15 && any.mean < 0.35, say);
        assert.ok(Math.max(good.fast, fair.fast, poor.fast, any.fast) < 1, "never darts about");
        const held = good.g.level;
        for (let i = 0; i < 300; i++) good.g.move(null, keyed, good.t += 1000 / 60);
        assert.equal(good.g.level, held, "a pause changes nothing");
    }
}
// the note lane: what the reports say is drawn where it was sung
{
    const lines = [[1000, 3000, []], [4000, 6000, []], [9000, 9500, []]];
    const notes = [[1000, 2000, 0, 0], [2000, 3000, 4, 1], [4000, 5000, 7, 0], [5000, 6000, 7, 2]];
    const run = (sung, from, to) => {                    // sung(t): [MIDI pitch, hit]; a report every 90 ms, only when it changed
        const l = new ctx.NoteLane(notes, lines);
        let was = "", now = "", since = 0, next = 0;
        for (let t = from; t < to; t += 16) {
            const [p, h] = sung(t - 60), k = p + "/" + h;
            if (k !== now) { now = k; since = t; }
            if (t >= next && k !== was) { l.live({ sung: p, hit: h, since }); was = k; next = t + 90; }
            l.at(t);
        }
        return { l };
    };
    const right = t => { const n = notes.find(n => t >= n[0] && t < n[1]); return n ? [48 + n[2], n[3] === 2 ? 0 : 1] : [0, 0]; };
    const a = run(right, 0, 8000);
    assert.equal(a.l.segs.length, 2, "a line without notes is left out");
    assert.ok(a.l.segs[0].hi - a.l.segs[0].lo >= 12 && a.l.segs[0].lo < 0 && a.l.segs[0].hi > 4, "room around the notes");
    for (const n of a.l.segs.flatMap(g => g.notes).filter(n => n.kind !== 2)) near(n.hit / 100, (n.t1 - n.t0) / 100, "note at " + n.t0 + " sung whole");
    assert.equal(a.l.segs.flatMap(g => g.off).length, 0, "nothing beside the notes: " + JSON.stringify(a.l.segs.map(g => g.off)));
    const b = run(t => t < 2000 ? [50, 0] : right(t), 0, 4500);       // the first note two semitones sharp, the golden one right
    near(b.l.segs[0].off[0][2], 2, "drawn where it was sung");
    assert.deepEqual([0, 49, 50, 74, 75, 89, 90, 100].map(ctx.praise), ["", "", "Good", "Good", "Great!", "Great!", "Perfect!", "Perfect!"]);
    assert.deepEqual([50, 74, 75, 90].map(ctx.cheerOf), [0, 0, 0.6, 1]);
    b.l.say("", 4400); assert.equal(b.l.said, null);
    b.l.say("Great!", 4400); b.l.at(4500); assert.equal(b.l.said.text, "Great!");
    b.l.at(6100); assert.equal(b.l.said, null, "praise goes by itself");
    a.l.at(0);                                                          // the song again
    assert.ok(a.l.segs.every(g => !g.off.length && g.notes.every(n => !n.hits.length)), "from the top: unsung");
}
// --- the stars: whole ones, and how far the next is filled
{
    const mk = () => ({ childNodes: [], style: {}, attr: {}, get firstChild() { return this.childNodes[0]; }, appendChild(c) { this.childNodes.push(c); return c; }, setAttribute(k, v) { this.attr[k] = v; } });
    ctx.document = { createElement: mk };
    const el = mk(), fill = () => el.childNodes.map(c => c.firstChild.style.transform.slice(7, -1)).join(" ");
    ctx.setStars(el, 37);
    assert.equal(fill(), "1.00 1.00 1.00 0.70 0.00");
    assert.equal(el.attr["aria-label"], "3 of 5 stars");
    ctx.setStars(el, 50);
    assert.equal(fill(), "1.00 1.00 1.00 1.00 1.00");
    assert.equal(el.childNodes.length, 5, "made once");
}
// --- a duel: the two names, and whose turn it is
{
    assert.deepEqual([...ctx.duelOf("Ann vs Zoe")], ["Ann", "Zoe"]);
    for (const w of ["Ann", "", undefined, " vs Zoe", "Ann vs "]) assert.equal(ctx.duelOf(w), null, "one singer: " + w);
    const at = ms => { const d = ctx.duelAt([20000, 45000], ms); return [d.side, d.next, d.since]; };
    assert.deepEqual(at(0), [0, 20000, -1e9]);
    assert.deepEqual(at(20000), [1, 45000, 20000]);
    assert.deepEqual(at(60000), [0, -1, 45000], "the last turn");
    assert.equal(ctx.duelAt([], 5).side, 0, "not known yet: the first singer");
}
// --- a long gap in the singing: counted from a second in (the intro from the top) to the next line
{
    const B = [[0, 12000], [80300, 114400]], at = ms => ctx.breakAt(B, ms);
    assert.equal(at(0), B[0]);
    assert.equal(at(12000), null, "singing");
    assert.equal(at(80500), null, "the last word still rings");
    assert.equal(at(81300), B[1]);
    assert.equal(at(114399), B[1]);
    assert.equal(at(114400), null);
    assert.equal(ctx.breakAt([], 5), null);
}
// --- the time left on the TV: m:ss, rounded up
assert.deepEqual([0, 1, 999, 1000, 1001, 59000, 60000, 125300, 3599000, 3600000, 4000000, -5].map(ctx.clockText),
    ["0:00", "0:01", "0:01", "0:01", "0:02", "0:59", "1:00", "2:06", "59:59", "1:00:00", "1:06:40", "0:00"]);
// --- a disc's plain backdrop goes clear for the TV's background; a picture behind the words stays
{
    const mk = fill => { const u = new Uint32Array(1000); fill(u); return { data: new Uint8ClampedArray(u.buffer) }; };
    const text = mk(u => { u.fill(0xff000000); for (let i = 100; i < 160; i++) u[i] = 0xffffffff; });
    assert.equal(ctx.clearBackdrop(text), true);
    const u = new Uint32Array(text.data.buffer);
    assert.equal(u[0], 0, "the backdrop is clear");
    assert.equal(u[120], 0xffffffff, "the words are not");
    const pic = mk(u => { for (let i = 0; i < 1000; i++) u[i] = i < 300 ? 0xff000000 : 0xff000000 + 1 + (i % 7); });
    assert.equal(ctx.clearBackdrop(pic), false, "a picture is left whole");
    assert.equal(new Uint32Array(pic.data.buffer)[0], 0xff000000);
}
// --- the ambient background's loudness profile: decoded, and looked up by the playhead
{
    const amb = {};
    vm.createContext(amb);
    amb.atob = atob;
    vm.runInContext(read("sidecar/web/ambient.js") + "\nthis.vizDecode = vizDecode; this.vizAt = vizAt; this.waveAt = waveAt; this.Ambient = Ambient;", amb);
    // 100 readings (4 s): bass 0, 255 or 128 by the second; middle 100; top rising
    const raw = new Uint8Array(300);
    for (let i = 0; i < 100; i++) { raw[3 * i] = i < 25 ? 0 : i < 50 ? 255 : 128; raw[3 * i + 1] = 100; raw[3 * i + 2] = i * 2; }
    const v = amb.vizDecode({ hz: 25, d: Buffer.from(raw).toString("base64") });
    assert.equal(v.n, 100);
    assert.equal(amb.vizDecode(null), null);
    assert.equal(amb.vizDecode({ hz: 25, d: "" }), null, "no profile (yet)");
    const at = ms => Array.from(amb.vizAt(v, ms));
    assert.ok(Math.abs(at(500)[0]) < 1e-9 && Math.abs(at(500)[1] - 100 / 255) < 1e-9, "bass quiet, middle steady");
    assert.ok(Math.abs(at(1500)[0] - 1) < 1e-9, "bass loud at 1.5 s");
    assert.ok(Math.abs(at(980)[0] - 0.5) < 1e-9, "half way between two readings");
    assert.ok(at(1080)[3] > 0.5, "a kick: the bass just came up");
    assert.equal(at(1900)[3], 0, "held loud: not a kick");
    assert.equal(at(2000)[3], 0, "bass dropping isn't a kick");
    assert.deepEqual(at(-5), [0, 0, 0, 0], "before the start");
    assert.deepEqual(at(60000), [0, 0, 0, 0], "past the end");
    assert.deepEqual(Array.from(amb.vizAt(null, 500)), [0, 0, 0, 0], "nothing measured");
    // a line sung well: the wave reaches the foot of the screen first, the top later, and is gone in 4 s; it only adds light, and little
    assert.equal(amb.waveAt(0, 0), 0);
    assert.ok(amb.waveAt(0.2, 0) > 0.99 && amb.waveAt(0.2, 0.5) === 0 && amb.waveAt(1, 1) > 0.99 && amb.waveAt(4, 1.4) < 0.01);
    amb.performance = performance;
    let most = 0, img = null;
    amb.document = { createElement: () => ({ getContext: () => cx }) };
    const cx = { fillRect() {}, clearRect() {}, createImageData: (w, h) => (img = { data: new Uint8ClampedArray(4 * w * h) }), putImageData() {}, drawImage() { let s = 0; for (const x of img.data) s += x; most = Math.max(most, (s / img.data.length - 64) / 64); }, createRadialGradient: () => ({ addColorStop(_, c) { most = Math.max(most, +c.split(",")[3].slice(0, -1)); } }) };
    for (const mode of ["bokeh", "aurora", "swirl"]) {
        const a = new amb.Ambient({ getContext: () => cx });
        a.setMode(mode);
        const peak = side => { if (side !== undefined) a.cheer(1, side); most = 0; const t0 = a.last; for (let t = 40; t <= 4200; t += 40) a.frame(t0 + t, 0, true, -1); return most; };
        a.frame(1000, 0, true, -1);
        const calm = peak(), gold = peak(-1);
        assert.ok(gold > calm + 0.03 && gold < calm + 0.25, mode + ": " + calm + " -> " + gold);
        assert.equal(a.wave, null, "over");
        a.setMode("off"); a.cheer(1, -1);
        assert.equal(a.wave, null, "no background, no wave kept for later");
    }
    assert.ok(Math.abs(at(3950)[2] - 198.5 / 255) < 0.01, "the top rising to the end");
}
console.log("phone pages: ok");
