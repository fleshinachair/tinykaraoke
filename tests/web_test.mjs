// Import logic of src/ui/web_ui.html outside a browser: the page's script runs
// against a stub DOM, and uploads go to a stub fetch. Run by scripts/test.sh.
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const html = fs.readFileSync(new URL("../src/ui/web_ui.html", import.meta.url), "utf8");
const script = html.slice(html.lastIndexOf("<script>") + 8, html.lastIndexOf("</script>"));

const els = {}, docHandlers = {};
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
const sent = [], posts = [];
let fail = null;
const ctx = {
    document: {
        cookie: "a=1; csrf_token=tok123",
        getElementById: id => els[id] || (els[id] = element()),
        createElement: element,
        addEventListener: (t, f) => { docHandlers[t] = f; }
    },
    window: { schwungRemote: { setParam: (k, v) => sent.push([k, v]), onParamChange: f => { onParams = f; } } },
    FormData: class { constructor() { this.d = {}; } append(k, v) { this.d[k] = v; } },
    fetch: (url, o) => {
        posts.push({ url, o });
        return Promise.resolve(o.body.d.file.name === fail ? { type: "basic", ok: false, status: 403 } : { type: "opaqueredirect", ok: false, status: 0 });
    },
    setTimeout, setInterval: () => 0, Date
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
assert.deepEqual(names(), ["Zip Song.zip", "Abba - SOS.MP3", "abba - sos.cdg"], "zips and same-name pairs only");
assert.equal(posts[0].url, "/modules/tinykaraoke/assets/upload");
assert.equal(posts[0].o.headers["X-CSRF-Token"], "tok123");
assert.equal(posts[0].o.body.d.path, "/data/UserData/schwung/modules/overtake/tinykaraoke/songs");
const log = els.import_log.textContent;
for (const part of ["Imported 2 songs.", "Lonely.mp3: needs its .cdg", "notes.txt: not a", "Huge.zip: larger than 64 MB", "constructor.mp3: needs"])
    assert.ok(log.includes(part), "log mentions " + part + ": " + log);
assert.deepEqual(sent, [["overtake_dsp:rescan", "1"]], "rescans once after importing");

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
press(row(1)[1]);
assert.deepEqual(sent, [], "the first click only asks");
assert.equal(row(1)[1].textContent, "Delete from Move");
press(row(1)[2]);
assert.equal(row(1)[1].textContent, "Delete", "Keep cancels");
press(row(1)[1]);
press(row(1)[1]);
assert.deepEqual(sent, [["overtake_dsp:delete_song", "1|B | Two"]]);
console.log("web_ui.html: ok");
