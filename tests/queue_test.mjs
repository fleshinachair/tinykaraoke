// The phone pages' own sums (sidecar/web/lyrics.js), and that their CD+G player is the remote's. Run by scripts/test.sh.
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const read = p => fs.readFileSync(new URL("../" + p, import.meta.url), "utf8").replace(/\r\n/g, "\n");
const page = read("src/ui/web_ui.html"), mine = read("sidecar/web/cdg.js");
assert.equal(mine.slice(mine.indexOf("function Cdg()")).trim(),
             page.slice(page.indexOf("function Cdg() {"), page.indexOf("var cdg = new Cdg()")).trim(),
             "sidecar/web/cdg.js has to be a copy of web_ui.html's CD+G player");

const ctx = {};
vm.createContext(ctx);
vm.runInContext(read("sidecar/web/lyrics.js") + "\nthis.Playhead = Playhead; this.lineAt = lineAt; this.KeyGauge = KeyGauge;", ctx);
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
console.log("phone pages: ok");
