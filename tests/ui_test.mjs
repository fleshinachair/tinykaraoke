// Smoke test for src/ui/ui.js outside the device: the host functions are
// stubbed, the shared imports replaced with their values, and the UI driven
// with real Move MIDI messages. Run by scripts/test.sh when node is present.
import { createHash } from "node:crypto";
import fs from "node:fs";
import vm from "node:vm";
import assert from "node:assert/strict";

const src = fs.readFileSync(new URL("../src/ui/ui.js", import.meta.url), "utf8")
    .replace(/^import[\s\S]*?;\s*$/gm, "");

const sets = [];
let screen = [];
let dspState = { key: "0", preset: "Clean Studio", polish: "50", tune: "20", harmony: "Off", formant: "0", echo: "10", reverb: "25", mix: "50" };
let status = "1|0|0.000|0.000|0|0|-1|3|0|3 songs";
const songs = ["A - One", "B - Two", "C - Three"];
let lyrics = "0|0|";
let rects = [];
let font = "";                                   // set_font: the Tamzen sizes are 10x20, 8x16, 7x13 (6 wide by default)
const fontW = () => font.includes("tamzen-20") ? 10 : font.includes("tamzen-16") ? 8 : font.includes("tamzen-13") ? 7 : 6;
const fontH = () => font.includes("tamzen-20") ? 20 : font.includes("tamzen-16") ? 16 : font.includes("tamzen-13") ? 13 : 8;
let big = [];
const leds = {};
let padsReading = "-120.0|0|-1|0|0|0|0|-1";
const songKeys = [];
let scoreReading = "3|70|72|66|-1|1";        // a score from before the UI started: not shown
let duelReading = "0", queueReading = "0|-1|", singersReading = "", joinReading = "|", castReading = "0|";
const ctx = {
    MoveMainKnob: 14, MoveMainButton: 3, MovePlay: 85, MoveLeft: 62, MoveRight: 63, MoveShift: 49, MoveBack: 51, MoveMenu: 50,
    MoveKnob1: 71, MoveKnob1Touch: 0, WhiteLedBright: 124, WhiteLedDim: 16,
    setButtonLED: () => {},
    setLED: (n, c) => { leds[n] = c; },
    host_module_set_param: (k, v) => sets.push([k, String(v)]),
    host_module_get_param: k => {
        if (k === "status") return status;
        if (k === "state") return JSON.stringify(dspState);
        if (k === "song_name") return "B - Two";
        if (k === "pads") return padsReading;
        if (k === "score") return scoreReading;
        if (k === "queue") return queueReading;
        if (k === "duel") return duelReading;
        if (k === "singers") return singersReading;
        if (k === "join") return joinReading;
        if (k === "cast") return castReading;
        if (k.startsWith("lyrics:")) return k === "lyrics:" + lyrics.split("|")[0] ? "=" : lyrics;
        if (k.startsWith("song:")) return songs[+k.slice(5)] ?? null;
        if (k.startsWith("jump:")) {                  // by the first letter, as the engine does (kar_letter_jump)
            const back = k[5] === "-", i = +k.slice(5 + back), l = songs.map(s => s.replace(/^VSPH\S+ - /, "")[0]);
            if (!back) { const n = l.findIndex((c, j) => j > i && c !== l[i]); return String(n < 0 ? i : n); }
            const own = l.indexOf(l[i]);
            return String(own < i || !own ? own : l.indexOf(l[own - 1]));
        }
        if (k.startsWith("songkey:")) return songKeys[+k.slice(8)] ?? "?";
        return null;
    },
    clear_screen: () => { screen = []; rects = []; big = []; },
    set_font: p => { font = p; return true; },
    get_font_height: () => fontH(),
    print: (x, y, t) => {
        assert.equal(typeof t, "string");
        assert.ok(x >= 0 && x < 128 && y >= 0 && y < 64, `print at ${x},${y}`);
        assert.ok(x + t.length * fontW() <= 128 && y + fontH() <= 64, `"${t}" at ${x},${y} runs off the screen`);
        screen.push(t);
        if (fontW() > 6) big.push([t, fontH()]);
    },
    fill_rect: (x, y, w, h, c) => { rects.push([x, y, w, h, c]); assert.ok(w >= 0 && h >= 0 && x >= 0 && y >= 0 && x + w <= 128 && y + h <= 64, `fill_rect ${x},${y},${w},${h}`); },
    draw_rect: (x, y, w, h) => { assert.ok(x >= 0 && y >= 0 && x + w <= 128 && y + h <= 64, `draw_rect ${x},${y},${w},${h}`); },
    text_width: t => t.length * fontW(),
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
assert.ok(screen.includes("3/3") && ["A - One", "B - Two", "C - Three"].every(t => screen.includes(t)), "the list: " + screen.join(" / "));
assert.ok(rects.some(([x, y, , h]) => x === 0 && y === 32 && h === 10) && !big.length, "the third row picked: " + JSON.stringify(rects));
cc(50, 127); tick(1);                                          // Menu: one at a time, big
assert.ok(screen.includes("3/3") && screen.includes("C"), "browser: song 3 of 3, its artist: " + screen.join(" / "));
assert.deepEqual(big, [["Three", 20]], "the title big: " + JSON.stringify(big));
assert.ok(font.endsWith("font.png"), "the default font back after");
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

// encoders: Key, Polish, Tune, Harmony, Formant, Echo, Reverb, Mix (presets are on the pads, not a knob)
// Polish +3 detents, Key needs 3 detents per semitone, Formant runs -100..100
cc(72, 1); cc(72, 1); cc(72, 1); tick(1);
assert.equal(last("polish"), "53");
cc(71, 1); cc(71, 1); tick(1);
assert.equal(last("key"), undefined, "2 detents: no key change yet");
cc(71, 1); tick(1);
assert.equal(last("key"), "1");
for (let i = 0; i < 3; i++) cc(75, 127);
tick(1);
assert.equal(last("formant"), "-3", "Formant goes below zero");
assert.ok(screen.includes("Formant") && screen.includes("-3%"), "the Formant overlay: " + screen.join(" / "));
for (let i = 0; i < 300; i++) cc(75, 127);
tick(1);
assert.equal(last("formant"), "-100", "Formant clamps at -100");
for (let i = 0; i < 8; i++) cc(74, 1);
tick(1);
assert.equal(last("harmony"), "2", "two Harmony steps: +3rd");
assert.equal(sets.filter(x => x[0] === "preset").length, 0, "no knob sends a preset");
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
// Shift + the Mix knob: the vocal cut; turning it is no tap, so nothing is reset
cc(49, 127); note(7, 127);
for (let i = 0; i < 5; i++) cc(78, 1);
note(7, 0); cc(49, 0); tick(1);
assert.equal(last("vocut"), "5", "Shift + Mix turns the vocal cut");
assert.equal(last("reset"), "key", "and doesn't reset the mix");
assert.ok(screen.includes("Vocal cut") && screen.includes("Cut 5%"), "its overlay: " + screen.join(" / "));
cc(78, 1); tick(1);
assert.equal(sets[sets.length - 1][0], "mix", "without Shift the knob is Mix again");
tick(100);
dspState = { ...dspState, vocut: "5", vocutMono: "1" };
tick(30);
cc(49, 127); cc(78, 1); cc(49, 0); tick(1);
assert.ok(screen.includes("Mono song: can't"), "a mono song says so: " + screen.join(" / "));
dspState = { ...dspState, vocutMono: "0", vocutMel: "1" };
tick(130);
cc(49, 127); cc(78, 1); cc(49, 0); tick(1);
assert.ok(screen.includes("Melody cut"), "a MIDI song's tune: " + screen.join(" / "));
dspState = { ...dspState, vocutMel: "0" };

// lyrics: shown once the DSP has ink, Menu flips to the HUD and back, Shift+Menu rescans
lyrics = "7|1|0a05/" + "/".repeat(10) + "0010";
tick(4);
assert.ok(rects.some(([x, y, w, h]) => x === 10 && y === 0 && w === 5 && h === 1), "lyric run drawn: " + JSON.stringify(rects.slice(0, 4)));
assert.ok(rects.some(([x, y, w]) => x === 0 && y === 11 && w === 16), "row 11 run");
assert.ok(!screen.some(t => t.includes("Playing")), "no HUD under the lyrics");
cc(50, 127); tick(1);
assert.ok(screen.some(t => t.includes("Playing")), "Menu: back to the HUD: " + screen.join(" / "));
cc(50, 127); tick(1);
assert.ok(!screen.some(t => t.includes("Playing")), "Menu again: lyrics");
const rescans = sets.filter(([k]) => k === "rescan").length;
cc(49, 127); cc(50, 127); cc(49, 0);
assert.equal(sets.filter(([k]) => k === "rescan").length, rescans + 1, "Shift+Menu rescans");
// a blank disc screen (between pages, before the first words) stays the lyrics screen while it plays: no flick to the title bar
lyrics = "8|0|";
tick(4);
assert.ok(!screen.some(t => t.includes("Playing") || t.includes("B - Two")), "no ink while playing: blank, not the title: " + screen.join(" / "));
const playingStatus = status;
status = playingStatus.replace(/^(\d+)\|1\|/, "$1|0|");        // paused
tick(12);
assert.ok(screen.some(t => t.includes("Paused")), "no ink and paused: the HUD: " + screen.join(" / "));
status = playingStatus;
tick(12);
assert.ok(!screen.some(t => t.includes("Paused")), "playing again: blank");
cc(50, 127); tick(1);                                  // Menu: the HUD for what follows
assert.ok(screen.some(t => t.includes("Playing")), "Menu: the HUD again");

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
const files = {};
g.host_write_file = (p, v) => { if (p.endsWith("muted-slots.txt")) note_ = v; else files[p] = v; return true; };
g.host_read_file = p => p.endsWith("muted-slots.txt") ? note_ : files[p] ?? null;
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

// settings kept between sessions: written once they have held still, only what is the voice's, and read back as the module opens
{
    const KNOBS = "/data/UserData/schwung/modules/overtake/tinykaraoke/knobs.json";
    for (const k of Object.keys(files)) delete files[k];
    const was = dspState;
    g.init();
    tick(70);
    assert.equal(files[KNOBS], undefined, "nothing changed: no file written");
    dspState = { ...was, polish: "80", echo: "33", key: "3", vocut: "40", mic_mute: "1", harmony: "+3rd", spkWhy: "0", speaker: "0" };
    tick(70);
    assert.equal(files[KNOBS], undefined, "not yet: it may still be moving");
    tick(130);
    const kept = JSON.parse(files[KNOBS]);
    assert.deepEqual([kept.polish, kept.echo, kept.harmony], ["80", "33", "+3rd"], "the voice's settings are kept: " + files[KNOBS]);
    assert.ok(!("key" in kept) && !("vocut" in kept) && !("mic_mute" in kept), "but not the song's key, the Vocal cut (a song setting) or the muted mic");
    const writes = [];
    const w = g.host_write_file;
    g.host_write_file = (p, v) => { writes.push(p); return w(p, v); };
    tick(400);
    assert.equal(writes.length, 0, "the same settings are not written again");
    g.host_write_file = w;
    // a new session: they go back through the DSP's own restore, before anything else is sent
    sets.length = 0;
    g.init();
    tick(1);
    const sent = sets.find(([k]) => k === "state");
    assert.ok(sent, "the saved settings are sent to the DSP");
    const back = JSON.parse(sent[1]);
    assert.deepEqual([back.polish, back.echo, back.harmony], ["80", "33", "+3rd"]);
    assert.ok(!("key" in back) && !("vocut" in back), "nothing else comes back");
    files[KNOBS] = "{ not json";
    sets.length = 0;
    g.init(); tick(1);
    assert.ok(!sets.some(([k]) => k === "state"), "a broken file is ignored");
    for (const k of Object.keys(files)) delete files[k];
    dspState = was;
    g.init();
    tick(70);
}

// pads: presets on the bottom row, tuner, lyrics, mic meter; Shift + pad opens the song pads
{
    const row = r => [0, 1, 2, 3, 4, 5, 6, 7].map(i => leds[68 + r * 8 + i] ?? 0);
    slots[3]["synth:consumes_line_input"] = "0";              // no mic clash prompt in the way
    status = "4|1|30.000|200.000|0|0|1|3|0|B - Two";
    dspState = { ...dspState, preset: "Clean Studio" };
    tick(130);
    assert.equal(row(0)[0], 120, "the chosen preset (Clean Studio) is bright white: " + row(0));
    assert.equal(row(0)[1], 3, "the others full bright, each its own colour: " + row(0));
    assert.ok(row(0).slice(1).every(c => c > 0 && c < 30), "bright hues, not the dark shades: " + row(0));
    assert.deepEqual(row(1), [0, 0, 0, 86, 86, 0, 0, 0], "tuner at rest: the faint mark");

    padsReading = "-20.0|0|-1|0|1|2|0|-1";                 // singing, 2 cents off: in tune
    tick(20);
    assert.deepEqual(row(1), [0, 0, 0, 11, 11, 0, 0, 0], "in tune: middle two green: " + row(1));
    assert.deepEqual(row(3), [11, 11, 11, 11, 11, 0, 0, 0], "-20 dB: five green: " + row(3));
    padsReading = "-20.0|0|-1|0|1|-45|0|-1";               // very flat: at the left, red, between pads 0 and 1
    tick(10);
    assert.deepEqual(row(1), [1, 65, 0, 86, 86, 0, 0, 0], "flat: " + row(1));
    padsReading = "-20.0|0|-1|0|1|-50|0|-1";               // as flat as it shows: the edge pad alone
    tick(10);
    assert.deepEqual(row(1), [1, 0, 0, 86, 86, 0, 0, 0], "flattest: " + row(1));
    padsReading = "-20.0|0|-1|0|1|16|0|-1";                // a bit sharp: yellow, right of the middle
    tick(10);
    assert.deepEqual(row(1), [0, 0, 0, 86, 77, 7, 0, 0], "sharp: " + row(1));
    padsReading = "-20.0|0|-1|0|1|28|0|-1";                // sharper: red, further right
    tick(10);
    assert.deepEqual(row(1), [0, 0, 0, 86, 86, 1, 65, 0], "sharper: " + row(1));
    padsReading = "-90.0|0|-1|0|0|0|5|-1";                 // quiet, 2.5 s to the next line
    tick(40);
    assert.deepEqual(row(1), [0, 0, 0, 86, 86, 0, 0, 0], "not singing: needle gone");
    assert.deepEqual(row(2), [15, 15, 15, 15, 15, 0, 0, 0], "count-in, 5 left: " + row(2));
    padsReading = "-90.0|0|-1|0|0|0|2|-1";
    tick(10);
    assert.deepEqual(row(2), [120, 120, 0, 0, 0, 0, 0, 0], "the last second in white");
    padsReading = "-30.0|0|1|0|0|0|0|560";                 // singing a line, 56% through
    tick(10);
    assert.deepEqual(row(2), [7, 7, 7, 7, 77, 0, 0, 0], "line progress: " + row(2));
    padsReading = "-30.0|0|1|0|0|0|0|480";                 // a small step back (the page turning): held
    tick(10);
    assert.deepEqual(row(2), [7, 7, 7, 7, 77, 0, 0, 0], "no flick back: " + row(2));
    padsReading = "-30.0|0|1|0|0|0|0|20";                  // the next line: starts again
    tick(10);
    assert.deepEqual(row(2), [0, 0, 0, 0, 0, 0, 0, 0], "a new line: " + row(2));
    padsReading = "-3.0|1|0|1|0|0|0|-1";                   // clipped, gate shut, a howl caught
    tick(4);
    assert.deepEqual(row(3), [20, 20, 20, 20, 20, 20, 20, 20], "a howl caught: violet flash");
    tick(30);
    assert.deepEqual(row(3), [86, 86, 86, 86, 86, 78, 78, 1], "gate shut: dim; clipped: red: " + row(3));

    // feedback heard with speaker mode off: a toast and a red blink on the mic row; nothing with it on
    padsReading = "-30.0|0|-1|0|0|0|0|-1|0.0|0.0|0";      // the count so far is the baseline
    tick(40);
    assert.ok(!screen.includes("Feedback?"), "no warning yet: " + screen.join(" / "));
    padsReading = "-30.0|0|-1|0|0|0|0|-1|0.0|0.0|1";      // one warning
    tick(4);
    assert.ok(screen.includes("Feedback?") && screen.includes("speaker mode"), "feedback toast: " + screen.join(" / "));
    let blinks = 0;
    for (let i = 0; i < 14; i++) { tick(1); if (row(3).every(v => v === 1)) blinks++; }
    assert.ok(blinks > 0 && blinks < 14, "the mic row blinks red (" + blinks + " of 14 ticks)");
    tick(160);
    assert.ok(!screen.includes("Feedback?"), "the warning goes");
    cc(49, 127); cc(51, 127); cc(49, 0); tick(1);        // speaker mode on: a warning now means nothing
    assert.equal(last("speaker"), "1");
    tick(100);
    padsReading = "-30.0|0|1|0|0|0|0|-1|0.0|0.0|2";
    tick(2);
    assert.ok(!screen.includes("Feedback?"), "no warning with speaker mode on: " + screen.join(" / "));
    cc(49, 127); cc(51, 127); cc(49, 0); tick(1);
    assert.equal(last("speaker"), "0");
    tick(100);

    // speaker mode turning itself on: what the sound comes out of goes to the DSP, and its reason comes back
    {
        const jacks = () => sets.filter(([k]) => k === "jack").map(([, v]) => v);
        tick(200);
        assert.deepEqual(jacks(), [], "an older Schwung can't say: nothing sent");
        let own = false;
        ctx.host_speaker_active = () => own;
        tick(60); own = true; tick(30); own = false;
        assert.deepEqual(jacks(), [], "not while it jumps about");
        tick(200);
        assert.deepEqual(jacks(), ["0"], "steady: something is plugged in");
        own = true; tick(240);
        assert.equal(jacks().at(-1), "1", "unplugged: the Move's own speaker");
        delete ctx.host_speaker_active;
        padsReading = "-30.0|0|-1|0|0|0|0|-1|0.0|0.0|2|0.0|0"; tick(200);
        padsReading = "-30.0|0|1|0|0|0|0|-1|0.0|0.0|2|0.0|1"; tick(4);
        assert.ok(screen.includes("Speaker mode on") && screen.includes("Heard loudspeakers") && screen.includes("Shift+Back: off"), screen.join(" / "));
        tick(160);
        padsReading = "-30.0|0|1|0|0|0|0|-1|0.0|0.0|3|0.0|2"; tick(4);
        assert.ok(screen.includes("Heard feedback") && !screen.includes("Feedback?"), "already on: no question asked: " + screen.join(" / "));
        cc(49, 127); cc(51, 127); cc(49, 0); tick(1);
        assert.equal(last("speaker"), "0", "Shift+Back turns it off");
        padsReading = "-30.0|0|-1|0|0|0|0|-1|0.0|0.0|3|0.0|0"; tick(200);
    }

    padsReading = "-30.0|0|1|0|1|0|0|-1|3.4|-4.0";         // auto blend: the voice up 3.4 dB
    tick(4);
    note(7, 127); tick(2);                                   // touch the Mix knob
    assert.ok(screen.includes("Mix  auto +3 dB"), "Mix shows the auto gain: " + screen.join(" / "));
    note(7, 0); tick(40);
    note(68 + 4, 100); tick(2);
    dspState = { ...dspState, preset: "90s Hard Tune" };        // as the DSP would report it
    assert.equal(last("preset"), "4", "a preset pad picks it");
    assert.ok(screen.includes("Vocal preset") && screen.includes("90s Hard Tune") && !screen.some(t => t.startsWith("Polish")), "and the pop-up shows it, not a knob: " + screen.join(" / "));
    tick(10);
    assert.equal(row(0)[4], 120, "now the chosen one, white: " + row(0));

    cc(49, 127); note(70, 100); cc(49, 0); tick(6);
    assert.ok(screen.includes("2/3") && big.some(([t]) => t === "Two"), "Shift + pad opens the songs at the one playing: " + screen.join(" / "));
    assert.ok(rects.some(([x, y, w, h]) => x === 0 && y === 0 && w === 128 && h === 10), "the playing song's line inverted");
    assert.ok([120, 11].includes(leds[92 + 1]) && leds[92] === 96 && leds[92 + 2] === 96 && leds[92 + 3] === 0,
              "songs from the top left: " + row(3));
    note(92 + 2, 90); tick(6);
    assert.ok(screen.includes("3/3") && big.some(([t]) => t === "Three"), "a tap picks: " + screen.join(" / "));
    assert.equal(leds[94], 120, "the picked song white");
    const plays = sets.filter(([k]) => k === "play_song").length;
    note(92 + 2, 90); tick(4);
    assert.equal(sets.filter(([k]) => k === "play_song").length, plays + 1, "a second tap plays");
    assert.equal(last("play_song"), "2");
    note(68 + 2, 0); g.onMidiMessageInternal([0xA0, 70, 50]);   // note-off and pressure: nothing
    assert.equal(last("preset"), "4");
}

// the list: five rows around the one picked, a long name runs along, Shift + jog goes by the letter
{
    const was = songs.slice(), names = ["Abba - One", "Abba - Two", "VSPH04-611 - Beatles - All My Loving", "Beatles - Help", "Cher - A Very Long Title Indeed", "Daft Punk - Da", "UB40 - Kingston Town", "Zz"];
    songs.length = 0; songs.push(...names);
    status = "8|0|0.000|0.000|0|0|-1|8|0|";
    cc(14, 1); tick(80);
    cc(50, 127); tick(1);                                      // Menu again: the list
    cc(14, -64); tick(1);
    assert.deepEqual(screen.slice(0, 2), ["Songs", "1/8"]);
    assert.deepEqual(screen.slice(2, 6), ["Abba - One", "Abba - Two", "Beatles - All My Lov..", "Beatles - Help"].map((t, i) => i === 2 ? screen[4] : t), screen.join(" / "));
    assert.ok(screen[4].startsWith("Beatles - All"), "no disc code: " + screen[4]);
    cc(49, 127);
    const go = [];
    for (const d of [1, 1, 1, 1, 1, 1, -1, -1, -1]) { cc(14, d); tick(1); go.push(+screen[1].split("/")[0]); }
    cc(49, 0);
    assert.deepEqual(go.slice(0, 6), [3, 5, 6, 7, 8, 8], "a letter at a time: " + go);
    assert.deepEqual(go.slice(6), [7, 6, 5], "and back: " + go);
    assert.equal(screen.length, 7, "five rows: " + screen.join(" / "));
    names[0] = songs[0] = "Adele - One";                       // one song swapped for another: as many as before
    cc(14, -64); tick(1);
    assert.ok(screen.includes("Abba - One"));
    status = "18|0|0.000|0.000|0|0|-1|8|0|"; tick(6);
    assert.ok(screen.includes("Adele - One") && !screen.includes("Abba - One"), "the new name shows: " + screen.join(" / "));
    cc(14, 4); tick(1);
    const seen = new Set();
    for (let i = 0; i < 400; i++) { tick(1); seen.add(screen.find(t => t !== "Songs" && rects.length && names[4].includes(t) && t.length > 8)); }
    assert.ok([...seen].some(t => t && t.startsWith("Cher")) && [...seen].some(t => t && t.endsWith("Indeed")), "runs to its end: " + [...seen].join(" / "));
    cc(14, 2); tick(1);
    assert.ok(screen.includes("UB40 - Kingston Town".length * 6 > 122 ? screen[4] : "UB40 - Kingston Town") && screen.some(t => t.startsWith("UB40")), "a band's name is no disc code: " + screen.join(" / "));
    cc(50, 127); tick(1);                                      // big again, for what follows
    cc(51, 127); tick(1);
    songs.length = 0; songs.push(...was);
}

// long names: disc code dropped, the title wrapped in the biggest font that fits
{
    const names = ["VSPH04-611 - Michael Jackson - Thriller",
                   "VSPH10-801 - T'Pau - China in Your Hand",
                   "Joshua Morin - On the run",
                   "SF001 - Someone - A Very Long Song Title That Goes On And On Forever More",
                   "Untitled"];
    songs.length = 0; songs.push(...names);
    status = "9|0|0.000|0.000|0|0|-1|5|0|";
    tick(12);
    const shown = [];
    for (let i = 0; i < names.length; i++) {
        cc(14, i ? 1 : -64); tick(2);
        shown.push({ head: screen.filter(t => t !== (i + 1) + "/5"), big: big.slice() });
    }
    assert.deepEqual(shown[0].big, [["Thriller", 20]], JSON.stringify(shown[0]));
    assert.ok(shown[0].head.includes("Michael Jackson"), "artist, no disc code: " + JSON.stringify(shown[0]));
    assert.deepEqual(shown[1].big.map(b => b[1]), [20, 20], "two lines at 20 px: " + JSON.stringify(shown[1]));
    assert.equal(shown[1].big.map(b => b[0]).join(" "), "China in Your Hand");
    assert.ok(shown[2].head.includes("Joshua Morin") && shown[2].big[0][0] === "On the run", JSON.stringify(shown[2]));
    assert.ok(shown[3].big.length >= 3 && shown[3].big.every(b => b[1] <= 16), "a long title steps down: " + JSON.stringify(shown[3]));
    assert.deepEqual(shown[4].big, [["Untitled", 20]], "no artist: " + JSON.stringify(shown[4]));
    assert.ok(!screen.some(t => /^\S+ {2}5\/5$/.test(t)), "no key yet: nothing beside the place: " + screen.join(" / "));
    songKeys[4] = "F#m";                                       // found: a new rev, and the key shows
    status = "10|0|0.000|0.000|0|0|-1|5|0|";
    tick(6);
    assert.ok(screen.includes("F#m  5/5"), "the song's key beside its place: " + screen.join(" / "));
    songKeys[3] = "";
    cc(14, -1); tick(2);
    assert.ok(screen.includes("4/5"), "no clear key: just the place: " + screen.join(" / "));
    cc(51, 127); tick(2);
}

// echo in time: touching the echo knob shows the song's tempo
{
    dspState.echosync = "1"; dspState.songBpm = "101";
    tick(70);
    note(5, 127); tick(2);
    assert.ok(screen.includes("Echo  in time 101"), "the echo knob shows the tempo: " + screen.join(" / "));
    note(5, 0); tick(40);
    dspState.songBpm = "";
    tick(70);
    note(5, 127); tick(2);
    assert.ok(screen.includes("Echo / Delay"), "tempo unknown: the plain label: " + screen.join(" / "));
    note(5, 0); tick(40);
}
// the score: a song ends sung; the card shows, the pads fill up to it, a press clears it
{
    tick(12);
    assert.ok(!screen.some(t => t.startsWith("Tune ")), "an old score doesn't pop up: " + screen.join(" / "));
    scoreReading = "4|87|91|80|72|1|-1|Medium|-1|-1||3|4";
    rects.length = 0;
    status = "20|0|200.000|200.000|0|0|1|5|1|B - Two";
    tick(6);
    assert.ok(screen.includes("87") && screen.includes("Tune 91%  Words 80%") && screen.includes("New best! (was 72)") &&
              screen.includes("Great singing!"), "the score card: " + screen.join(" / "));
    assert.deepEqual(big, [["87", 20]], "the score big: " + JSON.stringify(big));
    const stars = rects.filter(r => r[2] === 11 && r[3] === 1 && r[1] === 22).map(r => r[0]), dots = rects.filter(r => r[2] === 3 && r[3] === 3);
    assert.ok(new Set(stars).size === 4 && new Set(dots.map(r => r[0])).size === 1 && Math.min(...dots.map(r => r[0])) > Math.max(...stars), "four stars and a dot: " + stars + " / " + dots);
    tick(120);
    const lit = Object.keys(leds).filter(n => n >= 68 && n < 100 && leds[n]).length;
    assert.equal(lit, 28, "the pads fill to 87% (28 of 32): " + lit);
    cc(3, 127); tick(2);
    assert.ok(!screen.includes("Tune 91%  Words 80%"), "a jog click clears it: " + screen.join(" / "));
    assert.ok(!sets.slice(-3).some(([k]) => k === "transport" || k === "play_song"), "and does nothing else");
    scoreReading = "5|55|55|-1|87|0";
    status = "21|0|200.000|200.000|0|0|1|5|1|B - Two";
    tick(6);
    assert.ok(screen.includes("Tune 55%") && screen.includes("Best 87") && screen.includes("Keep at it!"), "no words, not a best: " + screen.join(" / "));
    tick(1300);
    assert.ok(!screen.includes("Tune 55%"), "gone after 20 s");
}

// the queue: the next song counts down at the foot; picking the finished song again replays that one
{
    status = "30|0|200.000|200.000|0|0|1|5|1|B - Two";
    queueReading = "2|7|SF001 - Abba - SOS";
    tick(40);
    assert.ok(screen.includes("Next in 7s: SOS"), "the count: " + screen.join(" / "));
    cc(14, 1); cc(14, -1 & 127); tick(1);
    assert.ok(!screen.some(t => t.startsWith("Next in")), "not over the song list");
    sets.length = 0;
    cc(3, 127);
    assert.equal(last("play_song"), "1", "the same song again, not the queue's");
    assert.equal(last("transport"), undefined);
    queueReading = "2|-1|SF001 - Abba - SOS";
    tick(40);
    assert.ok(!screen.some(t => t.startsWith("Next in")), "no count: no banner");
    // a score card goes when the next song starts
    scoreReading = "6|60|60|60|87|0|60|Hard";
    status = "31|0|200.000|200.000|0|0|1|5|1|B - Two";
    tick(6);
    assert.ok(screen.includes("Best 87"), "card: " + screen.join(" / "));
    status = "32|1|0.100|200.000|0|0|2|5|0|C - Three";
    tick(6);
    assert.ok(!screen.includes("Best 87"), "the next song clears it: " + screen.join(" / "));
}

// the phone queue: who sings, and the join screen (Menu: lyrics, info, join) with its QR code
{
    singersReading = "Zo\u00eb\nSam\n";
    queueReading = "2|7|SF001 - Abba - SOS";
    tick(40);
    assert.ok(screen.includes("7s: Sam - SOS"), "who is next: " + screen.join(" / "));
    queueReading = "2|-1|SF001 - Abba - SOS";
    tick(40);                                    // on the info screen by now
    assert.ok(screen.includes("> Zoe"), "who sings, in letters the font has: " + screen.join(" / "));
    cc(50, 127); tick(1);
    assert.deepEqual(screen, [], "the lyrics (a blank page)");
    cc(50, 127); tick(1);
    assert.ok(screen.includes("> Zoe"), "no service: Menu goes between lyrics and info only");
    joinReading = "http://192.168.1.200:8088|123456";
    tick(61);
    cc(50, 127); tick(1);
    assert.deepEqual(screen, ["Join the", "queue:", "192.168.1.", "200:8088", "Click: TV"]);
    // the code itself: this picture was read back by an independent reader (jsQR), as were 404 other addresses
    const picture = () => {
        const px = new Uint8Array(128 * 64);
        for (const [x, y, w, h, c] of rects) for (let j = y; j < y + h; j++) px.fill(c, j * 128 + x, j * 128 + x + w);
        return createHash("sha256").update(px).digest("hex").slice(0, 16);
    };
    assert.equal(picture(), "e4ab7fc259b91e06", "the QR code");
    queueReading = "2|7|SF001 - Abba - SOS";
    tick(40);
    assert.ok(screen.includes("Next in 7") && rects.every(r => r[4] !== 1 || r[0] >= 64 || r[2] === 64), "the count keeps clear of the code");
    queueReading = "2|-1|SF001 - Abba - SOS";
    cc(49, 127); tick(40);
    assert.ok(screen.includes("123456") && !screen.includes("queue:"), "Shift: the PIN: " + screen.join(" / "));
    assert.equal(picture(), "c6a6ef7f2d514eba", "and the host page's code (checked the same way)");
    cc(49, 0);

    // a duel: the left arrow starts one; the foot says who takes the mic, and the card both scores
    {
        const old = status, sent = () => sets.filter(s => s[0] === "duel").map(s => s[1]).join();
        const press = () => { cc(62, 127); cc(62, 0); tick(2); };
        status = "60|0|0.000|200.000|0|0|1|5|0|B - Two";
        queueReading = "0|-1|";
        tick(30);
        press();
        assert.equal(sent(), "1");
        assert.ok(screen.includes("Duel: pass the mic"), "says so: " + screen.join(" / "));
        status = "61|1|10.000|200.000|0|0|1|5|0|B - Two";
        duelReading = "1|0|5200|-1|-1|Ann|Zo\u00eb";
        tick(14);
        assert.ok(screen.includes("Mic to Zoe: 6"), "in time to hand it over: " + screen.join(" / "));
        duelReading = "1|1|25000|80|-1|Ann|Zo\u00eb";
        tick(14);
        assert.ok(screen.includes("Zoe sings"), "now: " + screen.join(" / "));
        tick(200);
        assert.ok(!screen.includes("Zoe sings") && !screen.some(t => t.startsWith("Mic to")), "then the lyrics' foot is free again");
        const pads0 = padsReading;
        padsReading = "-90.0|0|-1|0|0|0|0|-1|0.0|0.0|0|0.0|0|22400|34000";       // a long gap: Zoe has the mic, and the next line too
        tick(14);
        assert.ok(screen.includes("Join the") && !screen.some(t => t.includes(" in 23")), "not over the QR code: " + screen.join(" / "));
        cc(50, 127); cc(50, 0); tick(14);
        assert.ok(screen.includes("Zoe sings in 23"), "a long gap counts down to the next line: " + screen.join(" / "));
        assert.ok(rects.some(r => r[1] === 63 && r[2] === Math.round(128 * 22.4 / 34) && r[4] === 0), "with a bar running down");
        duelReading = "1|1|20000|80|-1|Ann|Zo\u00eb";                             // ... the mic passes in it
        tick(14);
        assert.ok(screen.includes("Mic to Ann: 23"), "and to whom it passes: " + screen.join(" / "));
        duelReading = "0";
        tick(14);
        assert.ok(screen.includes("Sing in 23"), "one singer: " + screen.join(" / "));
        padsReading = pads0;
        tick(14);
        assert.ok(!screen.some(t => t.includes("Sing in")), "gone once the words come back");
        duelReading = "1|1|25000|80|-1|Ann|Zo\u00eb";
        tick(14);
        for (let i = 0; i < 4 && !screen.includes("Join the"); i++) { cc(50, 127); cc(50, 0); tick(14); }
        assert.ok(screen.includes("Join the"), "back on the QR code: " + screen.join(" / "));
        tick(200);
        press();
        assert.ok(sent() === "1" && screen.includes("End the duel?"), "asks first: " + screen.join(" / "));
        press();
        assert.equal(sent(), "1,0", "the second press ends it");
        const seen = scoreReading;
        scoreReading = "90|81|70|60|-1|0|81|Medium|64|81|Ann vs Zo\u00eb";
        status = "62|0|200.000|200.000|0|0|1|5|1|B - Two";
        tick(8);
        assert.ok(screen.includes("Zoe wins!") && screen.includes("Ann 64") && screen.includes("Zoe 81"), "the result: " + screen.join(" / "));
        scoreReading = "91|81|70|60|-1|0|81|Medium|81|-1|Ann vs Zo\u00eb";
        status = "63|0|200.000|200.000|0|0|1|5|1|B - Two";
        tick(8);
        assert.ok(screen.includes("Ann wins!") && screen.includes("Zoe -"), "one who didn't sing: " + screen.join(" / "));
        cc(3, 127); cc(3, 0); tick(2);
        scoreReading = seen.replace(/^\d+/, "91");
        duelReading = "0";
        status = old;
        tick(30);
    }

    // the lyrics on a TV, from the Move alone
    const click = () => { cc(3, 127); cc(3, 0); tick(1); };
    const plays = sets.filter(([k]) => k === "transport").length;
    // the right arrow: the next singer; twice while somebody sings (with nobody next it stops the song: one transport)
    const n = k => sets.filter(s => s[0] === k).length, next = () => n("queue_next");
    const was = next(), old = status, stops = n("transport");
    queueReading = "2|-1|SF001 - Abba - SOS"; singersReading = "Ann\nZoe\nBo";
    status = "71|1|30.000|200.000|0|0|1|5|0|B - Two";
    tick(60);
    cc(63, 127); cc(63, 0); tick(2);
    assert.ok(next() === was && screen.includes("Skip to Zoe?") && screen.includes("Press > again"), "asks first: " + screen.join(" / "));
    cc(63, 127); tick(2);
    assert.ok(next() === was + 1 && !screen.some(t => t.startsWith("Skip to")), "the second press skips");
    cc(63, 127); tick(200); cc(63, 127); tick(1);
    assert.equal(next(), was + 1, "too slow: it asks again");
    tick(200);
    status = "72|0|200.000|200.000|0|0|1|5|1|B - Two";
    tick(8); cc(63, 127); tick(1);
    assert.equal(next(), was + 2, "between songs once is enough");
    queueReading = "0|-1|"; singersReading = "Ann";
    tick(40); cc(63, 127); tick(1);
    assert.ok(screen.includes("Nobody is waiting") && next() === was + 2, screen.join(" / "));
    status = "73|1|30.000|200.000|0|0|1|5|0|B - Two";
    tick(100); cc(63, 127); tick(1);
    assert.ok(screen.includes("Stop? Nobody's next") && n("transport") === stops, screen.join(" / "));
    cc(63, 127); tick(1);
    assert.deepEqual(sets.filter(s => s[0] === "transport").at(-1), ["transport", "stop"]);
    assert.equal(n("transport"), stops + 1);
    status = old; tick(8);
    queueReading = "0|-1|";
    tick(40);
    click();
    assert.equal(last("cast"), "find");
    assert.ok(screen.includes("Looking for TVs..."), screen.join(" / "));
    castReading = "2|";
    tick(40);
    assert.deepEqual(screen, ["Lyrics on a TV", "None found. Is it on,", "on the same Wi-Fi?", "Click: look for TVs"]);
    click();
    castReading = "2|\nLiving Room Chromecast with a long name\nK\u00fcche\nBedroom\nShed";
    tick(40);
    assert.deepEqual(screen, ["Lyrics on a TV", "Living Room Chrome..", "Kuche", "Bedroom", "Shed"]);
    cc(14, 1); tick(1);
    click();
    assert.equal(last("cast"), "start:1", "the second");
    assert.ok(screen.includes("Starting on") && screen.includes("Kuche"), screen.join(" / "));
    castReading = "4|K\u00fcche\nA\nK\u00fcche";
    tick(40);
    assert.deepEqual(screen, ["Lyrics on a TV", "Now on", "Kuche", "Click: stop"]);
    cc(51, 127); tick(1);
    assert.ok(screen.includes("Join the") && screen.includes("TV is on"), "Back: the QR code: " + screen.join(" / "));
    click();
    assert.ok(screen.includes("Now on") && last("cast") === "start:1", "a click shows it, and stops nothing");
    click();
    assert.equal(last("cast"), "stop");
    castReading = "5|It can't open the page. The same Wi-Fi?";
    tick(40);
    assert.deepEqual(screen, ["Lyrics on a TV", "It can't open the", "page. The same Wi-Fi?", "Click: look for TVs"]);
    castReading = "2|\nA\nB";
    tick(40);
    cc(14, 1); cc(14, 1); cc(14, 1); tick(1);
    click();
    assert.equal(last("cast"), "find", "the last line looks again");
    /* an Apple TV's code, a digit at a time */
    castReading = "6|Living Room\nLiving Room";
    tick(40);
    assert.ok(screen.includes("The code on the TV:") && screen.includes("Back: stop"), screen.join(" / "));
    cc(14, 127); click();                                           /* 9 */
    cc(14, 1); cc(14, 1); click();                                    /* 2 */
    tick(1);
    assert.ok(screen.includes("9") && screen.includes("2"), screen.join(" / "));
    cc(51, 127); tick(2);                                        /* Back: the 2 again */
    assert.ok(screen.includes("Back: one back"), screen.join(" / "));
    cc(14, 1); click();                                            /* 3 */
    click(); cc(14, 4);
    assert.equal(last("cast"), "find", "not yet");
    click();
    assert.equal(last("cast"), "code:9304");
    tick(2);
    assert.ok(screen.includes("Starting on"), screen.join(" / "));
    tick(40);                                                    /* it asks again */
    assert.ok(screen.includes("Wrong. Its new code:"), screen.join(" / "));
    cc(51, 127); tick(2);
    assert.equal(last("cast"), "stop", "Back from the first digit");
    assert.equal(sets.filter(([k]) => k === "transport").length, plays + 1, "none of it plays or pauses");
    castReading = "0|";
    joinReading = "|";
    tick(61);
    assert.ok(!screen.includes("Join the"), "the service stopped: back to the song");
    singersReading = "";
    tick(40);
}

console.log("ui.js: ok (" + sets.length + " writes)");
