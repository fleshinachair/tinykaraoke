// Screenshots of the browser remote for README.md, made from the real src/ui/web_ui.html.
// The page runs in headless Chrome / Edge against a stub `schwungRemote`: made-up songs, a demo
// CD+G (tools/demo/tiny-song.txt, an original lyric) and a meters line, so nothing here needs a Move.
//
//   node tools/readme_shots.mjs <demo.cdg> [out-dir]      (default out-dir: docs/img)
//
// To make the demo CD+G once (needs the .venv, see tools/requirements.txt):
//   write a 32 s tiny-song.wav next to a copy of tools/demo/tiny-song.txt, then
//   .venv/Scripts/python -I tools/ustar2mp3g.py <that>/tiny-song.txt <out> -> <out>/loose/Demo - Tiny Song.cdg
import fs from "node:fs";
import os from "node:os";
import path from "node:path";
import { spawnSync } from "node:child_process";
import { fileURLToPath, pathToFileURL } from "node:url";

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), "..");
const [cdgPath, outArg = path.join(root, "docs", "img")] = process.argv.slice(2);
const outDir = path.resolve(outArg);
if (!cdgPath) { console.error("usage: node tools/readme_shots.mjs <demo.cdg> [out-dir]"); process.exit(2); }

const chrome = ["C:/Program Files/Google/Chrome/Application/chrome.exe", "C:/Program Files (x86)/Microsoft/Edge/Application/msedge.exe",
                "/usr/bin/google-chrome", "/usr/bin/chromium", "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome"]
    .find(p => fs.existsSync(p));
if (!chrome) { console.error("no Chrome or Edge found"); process.exit(1); }

const html = fs.readFileSync(path.join(root, "src/ui/web_ui.html"), "utf8");
const cdg64 = fs.readFileSync(cdgPath).toString("base64");

const SONGS = ["Demo - Tiny Song", "Example - Last Bus Home", "Example - Neon Rain", "Example - Paper Boats", "Example - Slow Dance in the Kitchen",
               "Sample Band - Sunday Drive", "Sample Band - Two Steps Left", "Sample Band - Wide Open Road"];
const KEYS = "gaxkwdni";                 // a-x: key letters (see KEY_NAMES in the page)
const base = {
    preset: "Pop Polish", key: "0", echo: "35", reverb: "28", polish: "60", tune: "55", harmony: "+3rd", formant: "0", vocut: "0", vocutMono: "0", mic_gain: "3", mix: "50",
    vkey: "F#", vscale: "Major", mic_mute: "0", speaker: "0", notches: "0", blend: "1", blendDb: "2", autokey: "1", songKey: "F#",
    echosync: "1", songBpm: "120", songs: String(SONGS.length), list: SONGS.join("\n"), keys: KEYS, song: "0", name: SONGS[0],
    dur: "32", pos: "7.4", playing: "1", cdg: "7", queue: "2,4,6", queueIn: "-1", clash: "0", clashMuted: "0", scoreId: "1", score: "-1"
};
const meters = "42|-19.5|0|-1|1|8|69|-24|-11";   // seq|mic dB|clipped|gate|voiced|cents|note|music dB|out dB

const scenes = {
    remote: { state: base, size: [820, 2600] },
    "remote-score": { state: base, then: { scoreId: "2", score: "87", scoreTune: "91", scoreWords: "82", scoreBest: "74", scoreNew: "1", pos: "31.9", playing: "0", cdg: "7" },
                      size: [820, 2600], crop: 1900 }
};

function stage(name, scene) {
    const stub = `<script>
(function () {
  var cb = null, P = "overtake_dsp:";
  function pack(o) { var r = {}; for (var k in o) r[P + k] = o[k]; return r; }
  window.schwungRemote = { setParam: function () {}, onParamChange: function (f) { cb = f; setTimeout(function () { cb(pack(${JSON.stringify(scene.state)})); }, 30);
    ${scene.then ? `setTimeout(function () { cb(pack(${JSON.stringify(scene.then)})); }, 400);` : ""} } };
  var bin = atob("${cdg64}"), buf = new Uint8Array(bin.length);
  for (var i = 0; i < bin.length; i++) buf[i] = bin.charCodeAt(i);
  window.fetch = function (url) {
    if (String(url).indexOf("meters.txt") === 0) return Promise.resolve({ ok: true, text: function () { return Promise.resolve(${JSON.stringify(meters)}); } });
    if (String(url).indexOf("now-playing.cdg") === 0) return Promise.resolve({ ok: true, arrayBuffer: function () { return Promise.resolve(buf.buffer); } });
    return Promise.resolve({ ok: false, status: 404 });
  };
})();
</script>`;
    const page = html.replace('<script src="/static/schwung-remote-api.js"></script>', stub);
    const file = path.join(fs.mkdtempSync(path.join(os.tmpdir(), "tk-shot-")), name + ".html");
    fs.writeFileSync(file, page);
    return file;
}

fs.mkdirSync(outDir, { recursive: true });
for (const [name, scene] of Object.entries(scenes)) {
    const out = path.join(outDir, name + ".png");
    const r = spawnSync(chrome, ["--headless=new", "--disable-gpu", "--hide-scrollbars", "--force-device-scale-factor=2", "--run-all-compositor-stages-before-draw",
        `--window-size=${scene.size[0]},${scene.size[1]}`, "--virtual-time-budget=1500", `--screenshot=${out}`, pathToFileURL(stage(name, scene)).href], { encoding: "utf8" });
    if (r.status !== 0 || !fs.existsSync(out)) { console.error(name + ": chrome failed", r.stderr); process.exit(1); }
    console.log("wrote", out);
}

// Trim the empty page below the machine (needs Pillow, as tools/requirements.txt).
const trim = `
import sys
from PIL import Image
for a in sys.argv[1:]:
    p, _, crop = a.partition("=")
    im = Image.open(p).convert("RGB")
    bg = im.getpixel((2, im.height - 2))
    y = im.height - 1
    while y > 0 and all(im.getpixel((x, y)) == bg for x in range(0, im.width, 7)):
        y -= 1
    im.crop((0, 0, im.width, min(im.height, int(crop) if crop else y + 34))).save(p, optimize=True)
`;
const py = ["/.venv/Scripts/python.exe", "/.venv/bin/python"].map(p => root + p).find(p => fs.existsSync(p)) ?? "python3";
spawnSync(py, ["-I", "-c", trim, ...Object.entries(scenes).map(([n, sc]) => path.join(outDir, n + ".png") + "=" + (sc.crop || ""))], { stdio: "inherit" });
