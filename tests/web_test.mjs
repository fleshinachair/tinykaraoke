// Import logic of src/ui/web_ui.html outside a browser: the page's script runs
// against a stub DOM, and uploads go to a stub fetch. Run by scripts/test.sh.
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const html = fs.readFileSync(new URL("../src/ui/web_ui.html", import.meta.url), "utf8");
const script = html.slice(html.lastIndexOf("<script>") + 8, html.lastIndexOf("</script>"));

const els = {}, docHandlers = {}, intervals = {};
function element() {
    const handlers = {}, children = [];
    let text = "";
    return {
        handlers, children, value: "", className: "", disabled: false, hidden: false, files: [],
        get textContent() { return text; }, set textContent(v) { text = String(v); children.length = 0; },
        addEventListener: (t, f) => { handlers[t] = f; }, setAttribute: () => {}, appendChild: c => children.push(c),
        click: () => {}, contains: () => true
    };
}
let onParams = null;
let lastImg = null, cdgFile = null;
els.cdg = Object.assign(element(), {
    getContext: () => ({ createImageData: (w, h) => ({ width: w, height: h, data: new Uint8ClampedArray(w * h * 4) }),
                         putImageData: img => { lastImg = img; } })
});
const sent = [], posts = [];
let fail = null, meterLine = null;
const ctx = {
    document: {
        cookie: "a=1; csrf_token=tok123",
        getElementById: id => els[id] || (els[id] = element()),
        createElement: element,
        addEventListener: (t, f) => { docHandlers[t] = f; }
    },
    window: { schwungRemote: { setParam: (k, v) => sent.push([k, v]), onParamChange: f => { onParams = f; } } },
    FormData: class { constructor() { this.d = {}; } append(k, v, n) { this.d[k] = k === "file" ? { name: n || v.name, size: v.size } : v; } },
    fetch: (url, o) => {
        if (String(url).startsWith("meters.txt"))
            return Promise.resolve(meterLine ? { ok: true, text: () => Promise.resolve(meterLine) } : { ok: false, status: 404 });
        if (String(url).startsWith("now-playing.cdg")) {
            posts.push({ url, o });
            return Promise.resolve(cdgFile ? { ok: true, arrayBuffer: () => Promise.resolve(cdgFile.buffer) } : { ok: false, status: 404 });
        }
        posts.push({ url, o });
        return Promise.resolve(o.body.d.file.name === fail ? { type: "basic", ok: false, status: 403 } : { type: "opaqueredirect", ok: false, status: 0 });
    },
    setTimeout, setInterval: f => { intervals[f.name] = f; return 0; }, Date
};
vm.createContext(ctx);
vm.runInContext(script, ctx, { filename: "web_ui.html" });

const file = (name, size = 100) => ({ name, size });
async function drop(files) {
    posts.length = 0; sent.length = 0;
    docHandlers.drop({ preventDefault: () => {}, target: null, dataTransfer: { files } });
    for (let i = 0; i < 50; i++) await new Promise(r => setImmediate(r));
}
const names = () => posts.map(p => p.o.body.d.file.name);

await drop([file("Abba - SOS.MP3"), file("Zip Song.zip"), file("abba - sos.cdg"), file("Lonely.mp3"),
            file("notes.txt"), file("._Hidden.mp3"), file("Huge.zip", 65 * 1024 * 1024), file("constructor.mp3")]);
assert.deepEqual(names(), ["Zip Song.zip", "Abba - SOS.MP3", "abba - sos.cdg", "Lonely.mp3", "constructor.mp3"], "zips, pairs, then lone audio");
assert.equal(posts[0].url, "/modules/tinykaraoke/assets/upload");
assert.equal(posts[0].o.headers["X-CSRF-Token"], "tok123");
assert.equal(posts[0].o.body.d.path, "/data/UserData/schwung/modules/overtake/tinykaraoke/songs");
const log = els.import_log.textContent;
for (const part of ["Imported 2 songs.", "Saved without lyrics: Lonely.mp3, constructor.mp3.", "Find lyrics online", "notes.txt: not a", "Huge.zip: larger than 64 MB"])
    assert.ok(log.includes(part), "log mentions " + part + ": " + log);
assert.deepEqual(sent, [["overtake_dsp:rescan", "1"]], "rescans once after importing");

// timed lyrics beside any audio; a .cdg before a .lrc, an .mp3 before the others
posts.length = 0; sent.length = 0;
await drop([file("Ann - A.ogg"), file("ann - a.LRC"), file("B.flac"), file("B.lrc"), file("B.cdg"), file("C.lrc")]);
assert.deepEqual(names(), ["Ann - A.ogg", "ann - a.LRC", "B.flac", "B.cdg"], "audio and words in pairs: " + names());
assert.ok(els.import_log.textContent.includes("C.lrc: needs its audio file"), els.import_log.textContent);
sent.length = 0; posts.length = 0;

// MIDI karaoke files go as they are, a soundfont is saved under the name the module looks for
await drop([file("Twinkle.kar"), file("Tune.MID"), file("old.midi"), file("GeneralUser GS v2.sf2", 30 * 1024 * 1024)]);
assert.deepEqual(names(), ["Twinkle.kar", "Tune.MID", "old.midi", "soundfont.sf2"], "MIDI files, and the soundfont renamed");
assert.ok(els.import_log.textContent.includes("Imported 3 songs.") && els.import_log.textContent.includes("Soundfont saved as soundfont.sf2."), els.import_log.textContent);
await drop([file("Big.sf2", 140 * 1024 * 1024)]);
assert.ok(els.import_log.textContent.includes("Big.sf2: larger than 64 MB"), els.import_log.textContent);
assert.deepEqual(names(), [], "a soundfont over 64 MB isn't sent");

fail = "x.zip";
await drop([file("x.zip")]);
assert.ok(els.import_log.textContent.includes("x: upload failed (the Move answered 403)"), els.import_log.textContent);
assert.deepEqual(sent, [], "nothing imported, no rescan");
assert.equal(els.import.disabled, false);
// delete: two clicks, and the name travels with the index
onParams({ "overtake_dsp:song": "-1", "overtake_dsp:songs": "2", "overtake_dsp:list": "A - One\nB | Two" });
const row = i => els.songs.children[i].children;
const press = b => b.handlers.click();
sent.length = 0;
// the look-up buttons go through the module, and what it says shows
els.find_lyrics.handlers.click();
els.find_art.handlers.click();
assert.deepEqual(sent, [["overtake_dsp:cast", "lyrics"], ["overtake_dsp:cast", "art"]], "the look-up buttons");
onParams({ "overtake_dsp:findLyrics": "Found 2 of 3.", "overtake_dsp:findArt": "4 songs have no picture." });
assert.equal(els.find_log.textContent, "Found 2 of 3.\n4 songs have no picture.", "and what it says");
sent.length = 0;
press(row(1)[1]);
assert.deepEqual(sent, [], "the first click only asks");
assert.equal(row(1)[1].textContent, "Delete from Move");
press(row(1)[2]);
assert.equal(row(1)[1].textContent, "Delete", "Keep cancels");
press(row(1)[1]);
press(row(1)[1]);
assert.deepEqual(sent, [["overtake_dsp:delete_song", "1|B | Two"]]);
// lyrics: the page fetches the song's CD+G and draws it at the playhead
{
    const pk = (ins, d) => { const p = new Uint8Array(24); p[0] = 9; p[1] = ins; d.forEach((v, i) => { p[4 + i] = v; }); return p; };
    const packets = [
        pk(30, [0, 0, (15 << 2) | 3, (3 << 4) | 15]),                 /* colour 0 black, 1 white */
        pk(1, [0]),
        pk(6, [0, 1, 6, 10, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63, 63]),   /* a white tile at row 6, column 10 */
    ];
    cdgFile = new Uint8Array(300 * 24);
    packets.forEach((p, i) => cdgFile.set(p, i * 24));
    posts.length = 0;
    onParams({ "overtake_dsp:cdg": "7", "overtake_dsp:pos": "0.5", "overtake_dsp:playing": "0", "overtake_dsp:dur": "1" });
    for (let i = 0; i < 20; i++) await new Promise(r => setImmediate(r));
    assert.equal(posts[0].url, "now-playing.cdg?g=7", "fetches the song's CD+G");
    assert.equal(els.lyr.hidden, false, "lyrics shown");
    assert.ok(lastImg, "drawn");
    /* drawn at 4x (Scale2x twice): the middle of the tile's pixel (x, y) is (4x + 2, 4y + 2) */
    const at = (x, y) => lastImg.data[(y * 1152 + x) * 4];
    assert.equal(at(4 * (10 * 6 - 6 + 2) + 2, 4 * (6 * 12 - 12 + 3) + 2), 255, "the tile is white");
    assert.equal(at(22, 22), 0, "the rest is black");
    onParams({ "overtake_dsp:cdg": "0" });
    assert.equal(els.lyr.hidden, true, "no song: hidden");
}
// auto blend: the switch shows the voice gain, and toggles
{
    onParams({ "overtake_dsp:blend": "1", "overtake_dsp:blendDb": "3" });
    assert.equal(els.blend.textContent, "Auto blend · voice +3 dB");
    assert.equal(els.blend.className, "on");
    sent.length = 0;
    press(els.blend);
    assert.deepEqual(sent[0], ["overtake_dsp:blend", "0"], "a click turns it off");
    onParams({ "overtake_dsp:blend": "0", "overtake_dsp:blendDb": "0" });
    assert.equal(els.blend.textContent, "Auto blend");
    assert.equal(els.blend.className, "");
}
// auto key: the switch shows the song's key, the song book each song's
{
    onParams({ "overtake_dsp:autokey": "1", "overtake_dsp:songKey": "Bbm", "overtake_dsp:keys": "w?" });
    assert.equal(els.autokey.textContent, "Auto key · B♭m");
    assert.equal(els.autokey.className, "on");
    const tags = i => els.songs.children[i].children.filter(c => c.className === "kt").map(c => c.textContent);
    assert.deepEqual(tags(0), ["B♭m"], "a song's key in the book");
    assert.deepEqual(tags(1), [], "not found yet: no tag");
    onParams({ "overtake_dsp:keys": "w-" });
    assert.deepEqual(tags(1), [], "no clear key: no tag");
    onParams({ "overtake_dsp:autokey": "1", "overtake_dsp:songKey": "?" });
    assert.equal(els.autokey.textContent, "Auto key · listening");
    sent.length = 0;
    press(els.autokey);
    assert.deepEqual(sent[0], ["overtake_dsp:autokey", "0"], "a click turns it off");
    onParams({ "overtake_dsp:autokey": "0", "overtake_dsp:songKey": "C" });
    assert.equal(els.autokey.textContent, "Auto key");
}
// the score: a new one shows the card (not one from before the page opened); Close and Play hide it
{
    const el = id => ctx.document.getElementById(id);
    el("scorecard").hidden = true;                                       // as the page starts (the hidden attribute)
    onParams({ "overtake_dsp:scoreId": "3", "overtake_dsp:score": "70", "overtake_dsp:scoreTune": "70", "overtake_dsp:scoreWords": "-1",
               "overtake_dsp:scoreBest": "-1", "overtake_dsp:scoreNew": "1" });
    assert.equal(el("scorecard").hidden, true, "an old score doesn't show");
    onParams({ "overtake_dsp:scoreId": "4", "overtake_dsp:score": "87", "overtake_dsp:scoreTune": "91", "overtake_dsp:scoreWords": "80",
               "overtake_dsp:scoreBest": "72", "overtake_dsp:scoreNew": "1" });
    assert.equal(el("scorecard").hidden, false, "a new score shows");
    assert.equal(el("sc_num").textContent, "87");
    assert.equal(el("sc_word").textContent, "Great singing!");
    assert.equal(el("sc_parts").textContent, "In tune 91% · Words 80%");
    assert.equal(el("sc_best").textContent, "New best! (was 72)");
    press(el("sc_close"));
    assert.equal(el("scorecard").hidden, true, "Close hides it");
    onParams({ "overtake_dsp:scoreId": "5", "overtake_dsp:score": "55", "overtake_dsp:scoreTune": "55", "overtake_dsp:scoreWords": "-1",
               "overtake_dsp:scoreBest": "87", "overtake_dsp:scoreNew": "0" });
    assert.equal(el("sc_parts").textContent, "In tune 55%");
    assert.equal(el("sc_best").textContent, "Best 87");
    press(el("play"));
    assert.equal(el("scorecard").hidden, true, "Play hides it");
    onParams({ "overtake_dsp:scoreId": "6", "overtake_dsp:score": "81", "overtake_dsp:scoreA": "64", "overtake_dsp:scoreB": "81", "overtake_dsp:scoreWho": "Ann vs Zoe" });
    assert.equal(el("sc_word").textContent + "|" + el("sc_parts").textContent, "Zoe wins!|Ann 64 \u00b7 Zoe 81", "a duel's two scores");
    onParams({ "overtake_dsp:scoreWho": "" });
}
// echo in time: the switch shows the song's tempo
{
    onParams({ "overtake_dsp:echosync": "1", "overtake_dsp:songBpm": "101" });
    assert.equal(els.echosync.textContent, "Echo in time · 101 BPM");
    onParams({ "overtake_dsp:echosync": "1", "overtake_dsp:songBpm": "" });
    assert.equal(els.echosync.textContent, "Echo in time on");
    sent.length = 0;
    press(els.echosync);
    assert.deepEqual(sent[0], ["overtake_dsp:echosync", "0"]);
}
// track key: the knob follows the Move, in semitones
{
    const el = id => ctx.document.getElementById(id);
    onParams({ "overtake_dsp:key": "2" });
    assert.equal(el("key_v").textContent, "+2 st");
    onParams({ "overtake_dsp:key": "-9" });
    assert.equal(el("key_v").textContent, "-6 st", "kept to -6..+6");
    onParams({ "overtake_dsp:key": "0" });
    assert.equal(el("key_v").textContent, "original");
}
// the Formant knob: -100..100, natural at 0, Monster / Chipmunk name its ends on that preset
{
    const el = id => ctx.document.getElementById(id);
    onParams({ "overtake_dsp:formant": "-40", "overtake_dsp:preset": "Clean Studio" });
    assert.equal(el("formant_v").textContent, "-40%");
    onParams({ "overtake_dsp:formant": "0" });
    assert.equal(el("formant_v").textContent, "natural");
    onParams({ "overtake_dsp:formant": "-100", "overtake_dsp:preset": "Monster/Chipmunk" });
    assert.equal(el("formant_v").textContent, "monster -100%", "the preset arrives after the knob: still named");
    onParams({ "overtake_dsp:formant": "250" });
    assert.equal(el("formant_v").textContent, "chipmunk +100%", "kept to -100..100");
    onParams({ "overtake_dsp:formant": "0", "overtake_dsp:preset": "Clean Studio" });
}
// the queue: add from the song book, reorder and remove, the count to the next song
{
    const el = id => ctx.document.getElementById(id);
    onParams({ "overtake_dsp:list": "A - One\nB | Two", "overtake_dsp:queue": "", "overtake_dsp:queueIn": "-1" });
    assert.equal(el("queuepanel").hidden, true, "empty: no panel");
    const add = i => els.songs.children[i].children.find(c => c.className === "add");
    sent.length = 0;
    press(add(1));
    assert.deepEqual(sent[0], ["overtake_dsp:queue_add", "1|B | Two"]);
    onParams({ "overtake_dsp:queue": "1,0", "overtake_dsp:queueIn": "10" });
    assert.equal(el("queuepanel").hidden, false);
    assert.equal(el("q_count").textContent, "(2)");
    const item = i => el("queue").children[i].children;
    assert.equal(item(0)[0].textContent, "B | Two");
    assert.equal(item(0).length, 2, "the first can only be removed");
    assert.equal(el("q_wait").textContent, "Next song in 10 s");
    sent.length = 0;
    press(item(1)[1]);
    press(item(0)[1]);
    press(el("q_next"));
    press(el("q_clear"));
    assert.deepEqual(sent, [["overtake_dsp:queue_up", "1|0"], ["overtake_dsp:queue_remove", "0|1"],
                            ["overtake_dsp:queue_next", "1"], ["overtake_dsp:queue_clear", "1"]]);
    // from phones: who sings each, and where to send guests
    onParams({ "overtake_dsp:singers": "Ann\nSam\n" });
    assert.equal(el("queue").children[0].children[0].textContent, "Sam: B | Two");
    assert.equal(el("queue").children[1].children[0].textContent, "A - One", "nobody named");
    onParams({ "overtake_dsp:joinUrl": "http://10.0.0.7:8088", "overtake_dsp:joinPin": "123456" });
    assert.equal(el("phones").hidden, false);
    assert.equal(el("ph_host").textContent + " " + el("ph_pin").textContent, "http://10.0.0.7:8088/host 123456");
    onParams({ "overtake_dsp:joinUrl": "" });
    assert.equal(el("phones").hidden, true, "the service isn't running");
    onParams({ "overtake_dsp:singers": "" });
    onParams({ "overtake_dsp:queue": Array(32).fill(0).join(","), "overtake_dsp:queueIn": "-1" });
    assert.equal(el("q_count").textContent, "(32, full)");
    assert.equal(add(0).disabled, true, "full: no more");
    assert.equal(el("q_wait").textContent, "");
    onParams({ "overtake_dsp:queue": "" });
    assert.equal(el("queuepanel").hidden, true);
    assert.equal(add(0).disabled, false);
}
// meters: the file the Move writes while watched
{
    const el = id => ctx.document.getElementById(id);
    for (const id of ["m_mic", "m_music", "m_out", "m_needle"]) el(id).style = {};
    meterLine = "5|-30.0|0|-1|1|18.0|69.2|-12.0|-6.0   \n";
    /* the page's functions live inside it: drive them as its timers do */
    assert.ok(typeof intervals.pollMeters === "function", "polls the meters");
    await intervals.pollMeters();
    assert.equal(el("m_mic").style.width, "50.0%");
    assert.equal(el("m_music").style.width, "80.0%");
    assert.equal(el("m_note").textContent, "A4 +18", "the note it is near, and how far");
    assert.equal(el("m_needle").className, "warn");
    assert.equal(el("m_needle").style.left, "68%");
    meterLine = "6|-1.0|1|0|0|0.0|0.0|-120.0|-3.0\n";
    await intervals.pollMeters();
    assert.equal(el("m_gate").textContent, "Clip");
    assert.equal(el("m_needle").style.opacity, "0", "not singing: no needle");
    assert.equal(el("m_micbar").className, "bar shut");
    meterLine = null;
    await intervals.pollMeters();
    assert.equal(el("m_mic").style.width, "0.0%", "no file: empty");
    sent.length = 0;
    intervals.watch();
    assert.deepEqual(sent, [["overtake_dsp:watch", "1"]]);
}
{   // feedback warning: a new count with speaker mode off shows the banner; its button turns speaker mode on
    ctx.document.getElementById("howl").hidden = true;                                            // as the page starts (the hidden attribute)
    onParams({ "overtake_dsp:speaker": "0", "overtake_dsp:howl": "3" });
    assert.equal(els.howl.hidden, true, "the first count seen is the baseline");
    onParams({ "overtake_dsp:howl": "4" });
    assert.equal(els.howl.hidden, false, "a new warning shows the banner");
    sent.length = 0;
    els.howl_btn.handlers.click();
    assert.deepEqual(sent, [["overtake_dsp:speaker", "1"]]);
    assert.equal(els.howl.hidden, true, "and it goes");
    onParams({ "overtake_dsp:speaker": "1", "overtake_dsp:howl": "5" });
    assert.equal(els.howl.hidden, true, "no banner with speaker mode on");
}
{   // speaker mode turning itself on: the button says why; the switch for it
    onParams({ "overtake_dsp:speaker": "1", "overtake_dsp:spkauto": "1", "overtake_dsp:spkWhy": "1", "overtake_dsp:notches": "0" });
    assert.equal(els.speaker.textContent, "Speaker mode · heard loudspeakers");
    assert.equal(els.spkauto.className, "on");
    sent.length = 0;
    els.spkauto.handlers.click();
    assert.deepEqual(sent, [["overtake_dsp:spkauto", "0"]]);
    onParams({ "overtake_dsp:speaker": "1", "overtake_dsp:spkauto": "0", "overtake_dsp:spkWhy": "0" });
    assert.equal(els.speaker.textContent, "Speaker mode on");
    assert.equal(els.spkauto.className, "");
}
// a MIDI file without lyrics isn't sent, and the page says why
{
    const bytes = p => new Uint8Array(fs.readFileSync(new URL("fixtures/midi/" + p, import.meta.url)));
    const kar = bytes("Twinkle Test.kar"), mid = bytes("Twinkle Lyric.mid"), bare = mid.slice(), info = kar.slice();
    for (let i = 0; i + 1 < bare.length; i++) if (bare[i] === 255 && bare[i + 1] === 5) bare[i + 1] = 6;       // lyrics turned into markers
    for (let i = 0; i + 3 < info.length; i++) if (info[i] === 255 && info[i + 1] === 1 && info[i + 2] > 0) info[i + 3] = 64;   // only "@" information
    const file = (name, b) => ({ name, size: b.length, arrayBuffer: () => Promise.resolve(b.buffer) });
    await drop([file("plain.mid", bare), file("song.mid", mid), file("a.kar", info), file("b.kar", kar), file("odd.mid", new Uint8Array(40))]);
    assert.deepEqual(names(), ["song.mid", "b.kar", "odd.mid"], "only those with words go up, and one it can't read");
    assert.equal(els.import_log.textContent, "Imported 3 songs.\nIgnored 2 MIDI files with no lyrics: plain.mid, a.kar");
    await drop([file("plain.mid", bare)]);
    assert.equal(els.import_log.textContent, "Ignored 1 MIDI file with no lyrics: plain.mid");
    assert.deepEqual([names(), sent], [[], []], "nothing sent, no rescan");
}
console.log("web_ui.html: ok");
