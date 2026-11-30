// Smoke test for src/ui/ui.js outside the device: the host functions are
// stubbed, the shared imports replaced with their values, and the UI driven
// with real Move MIDI messages. Run by scripts/test.sh when node is present.
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const src = fs.readFileSync(new URL("../src/ui/ui.js", import.meta.url), "utf8")
    .replace(/^import[\s\S]*?;\s*$/gm, "");

const sets = [];
let screen = [];
let dspState = { key: "0", preset: "Clean Studio", polish: "50", tune: "20", harmony: "Off", echo: "10", reverb: "25", mix: "50" };
let status = "1|0|0.000|0.000|0|0|-1|3|0|3 songs";
const songs = ["A - One", "B - Two", "C - Three"];
let lyrics = "0|0|";
let rects = [];
const ctx = {
    MoveMainKnob: 14, MoveMainButton: 3, MovePlay: 85, MoveShift: 49, MoveBack: 51, MoveMenu: 50,
    MoveKnob1: 71, MoveKnob1Touch: 0, WhiteLedBright: 124, WhiteLedDim: 16,
    setButtonLED: () => {},
    host_module_set_param: (k, v) => sets.push([k, String(v)]),
    host_module_get_param: k => {
        if (k === "status") return status;
        if (k === "state") return JSON.stringify(dspState);
        if (k === "song_name") return "B - Two";
        if (k.startsWith("lyrics:")) return k === "lyrics:" + lyrics.split("|")[0] ? "=" : lyrics;
        if (k.startsWith("song:")) return songs[+k.slice(5)] ?? null;
        return null;
    },
    clear_screen: () => { screen = []; rects = []; },
    print: (x, y, t) => {
        assert.equal(typeof t, "string");
        assert.ok(x >= 0 && x < 128 && y >= 0 && y < 64, `print at ${x},${y}`);
        screen.push(t);
    },
    fill_rect: (x, y, w, h) => { rects.push([x, y, w, h]); assert.ok(w >= 0 && h >= 0 && x >= 0 && y >= 0 && x + w <= 128 && y + h <= 64, `fill_rect ${x},${y},${w},${h}`); },
    draw_rect: (x, y, w, h) => { assert.ok(x >= 0 && y >= 0 && x + w <= 128 && y + h <= 64, `draw_rect ${x},${y},${w},${h}`); },
    text_width: t => t.length * 6,
};
ctx.globalThis = ctx;
vm.createContext(ctx);
vm.runInContext(src, ctx, { filename: "ui.js" });

const g = ctx;
const tick = n => { for (let i = 0; i < n; i++) g.tick(); };
const cc = (c, v) => g.onMidiMessageInternal([0xB0, c, v]);
const note = (n, v) => g.onMidiMessageInternal([0x90, n, v]);
const last = k => [...sets].reverse().find(s => s[0] === k)?.[1];

g.init();
tick(70);
assert.ok(screen.some(t => t.includes("pick a song")), "idle HUD asks for a song: " + screen.join(" / "));

// jog: browse, click loads the highlighted song
cc(14, 1); cc(14, 1); tick(1);
assert.ok(screen.some(t => t.startsWith("Songs 3/3")), "browser shows cursor 3/3: " + screen.join(" / "));
cc(3, 127); tick(1);
assert.equal(last("play_song"), "2", "jog click plays song 2");
assert.ok(!sets.some(([k]) => k === "load" || k === "unload"), "never sends the shim's reserved load/unload keys");

// once a song is loaded, jog click toggles playback
status = "2|1|12.000|200.000|0|0|1|3|0|B - Two";
tick(6);
cc(3, 127);
assert.equal(last("transport"), "toggle");
cc(85, 127); assert.equal(last("transport"), "toggle", "Play toggles");
cc(49, 127); cc(85, 127); cc(49, 0);
assert.equal(last("transport"), "stop", "Shift+Play stops");

// encoders: Polish +3 detents, Key needs 3 detents per semitone, Preset 4 per step
cc(73, 1); cc(73, 1); cc(73, 1); tick(1);
assert.equal(last("polish"), "53");
cc(71, 1); cc(71, 1); tick(1);
assert.equal(last("key"), undefined, "2 detents: no key change yet");
cc(71, 1); tick(1);
assert.equal(last("key"), "1");
for (let i = 0; i < 4; i++) cc(72, 127);           // counter-clockwise from Clean Studio: stays at 0
tick(1);
assert.equal(last("preset"), "0");
for (let i = 0; i < 8; i++) cc(72, 1);
tick(1);
assert.equal(last("preset"), "2", "two preset steps");
for (let i = 0; i < 200; i++) cc(78, 1);
tick(1);
assert.equal(last("mix"), "100", "mix clamps at 100");

// touch shows the overlay; Shift + touch resets
note(6, 127); tick(1);
assert.ok(screen.includes("Reverb"), "touching knob 7 shows Reverb: " + screen.join(" / "));
note(6, 0); tick(100);
assert.ok(!screen.includes("Reverb"), "overlay goes after release");
cc(49, 127); note(0, 127); cc(49, 0); note(0, 0);
assert.equal(last("reset"), "key");

// lyrics: shown once the DSP has ink, Menu flips to the HUD and back, Shift+Menu rescans
lyrics = "7|1|0a05/" + "/".repeat(10) + "0010";
tick(4);
assert.ok(rects.some(([x, y, w, h]) => x === 10 && y === 10 && w === 5 && h === 1), "lyric run drawn: " + JSON.stringify(rects.slice(0, 4)));
assert.ok(rects.some(([x, y, w]) => x === 0 && y === 21 && w === 16), "row 11 run");
assert.ok(!screen.some(t => t.includes("Playing")), "no HUD under the lyrics");
cc(50, 127); tick(1);
assert.ok(screen.some(t => t.includes("Playing")), "Menu: back to the HUD: " + screen.join(" / "));
cc(50, 127); tick(1);
assert.ok(!screen.some(t => t.includes("Playing")), "Menu again: lyrics");
const rescans = sets.filter(([k]) => k === "rescan").length;
cc(49, 127); cc(50, 127); cc(49, 0);
assert.equal(sets.filter(([k]) => k === "rescan").length, rescans + 1, "Shift+Menu rescans");
lyrics = "8|0|";
tick(4);
assert.ok(screen.some(t => t.includes("Playing")), "no ink: the HUD");

// Shift+Back: speaker mode, with a toast; plain Back still only closes things
cc(49, 127); cc(51, 127); cc(49, 0); tick(1);
assert.equal(last("speaker"), "1", "Shift+Back turns speaker mode on");
assert.ok(screen.some(t => t.includes("Speaker mode on")), "toast: " + screen.join(" / "));
tick(95);
assert.ok(!screen.some(t => t.includes("Speaker mode")), "toast goes");
cc(49, 127); cc(51, 127); cc(49, 0); tick(1);
assert.equal(last("speaker"), "0", "and off");

// the HUD marquee and time survive a long title
status = "3|1|61.500|245.000|0|0|1|3|0|x";
const plainGet = g.host_module_get_param;
g.host_module_get_param = k => k === "song_name" ? "A Very Long Artist Name - An Even Longer Song Title" : plainGet(k);
tick(300);
assert.ok(screen.some(t => t === "-3:03"), "time remaining: " + screen.join(" / "));

// mic clash: slot 4 takes the line input -> prompt, click mutes, unload restores
const slots = [{}, {}, {}, { "synth:consumes_line_input": "1", "slot:muted": "0", "slot:volume": "1.00" }];
let note_ = "";
g.shadow_get_param = (i, k) => slots[i][k] ?? null;
g.shadow_set_param_timeout = (i, k, v) => { slots[i][k] = v; return true; };
g.host_write_file = (p, v) => { note_ = v; return true; };
g.host_read_file = () => note_;
g.host_module_get_param = plainGet;
dspState = { ...dspState, clash: "0", clashMuted: "0", muteReq: "0" };
tick(250);
assert.ok(screen.includes("Track 4 also"), "mic clash prompt: " + screen.join(" / "));
const before = sets.length;
cc(3, 127); tick(1);
assert.equal(slots[3]["slot:muted"], "1", "jog click mutes the clashing slot");
assert.equal(note_, "8", "the mute is noted on disk");
assert.ok(!sets.slice(before).some(([k]) => k === "transport" || k === "play_song"), "that click does nothing else");
tick(130);
assert.ok(screen.includes("Track 4 muted"), "HUD says muted: " + screen.join(" / "));
assert.equal(last("mic_clash"), "0,8");
dspState = { ...dspState, clashMuted: "8", muteReq: "1" };      // the web page's button
tick(130);
assert.equal(slots[3]["slot:muted"], "0", "web button unmutes");
assert.ok(screen.includes("! Track 4 uses mic") && !screen.includes("Track 4 also"), "warns without asking again: " + screen.join(" / "));
cc(49, 127); cc(3, 127); cc(49, 0); tick(1);
assert.equal(slots[3]["slot:muted"], "1", "Shift+click mutes again");
g.onUnload();
assert.equal(slots[3]["slot:muted"], "0", "leaving restores the slot");
assert.equal(note_, "0");
slots[3]["slot:muted"] = "1"; note_ = "8";                      // as after a crash
g.init();
assert.equal(slots[3]["slot:muted"], "0", "next start restores a slot left muted");

console.log("ui.js: ok (" + sets.length + " writes)");
