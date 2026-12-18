/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * TinyKaraoke on-device UI (overtake module): the OLED, the jog wheel, Play,
 * and the 8 encoders. All audio lives in tinykaraoke.so; this file only reads
 * its status and sends it parameters (host_module_get_param / _set_param).
 *
 *   Jog turn ......... browse songs          Jog click ...... load the song (plays) / play-pause
 *   Play ............. play / pause          Shift + Play ... stop (back to the start)
 *   Back ............. close the song list   Menu ........... lyrics / song info
 *   Shift + Menu ..... rescan the song folders  Shift + Back ... speaker mode on / off
 *   Encoders 1-8 ..... Key, Polish, Tune, Harmony, Formant, Echo, Reverb, Mix (presets: the bottom pads)
 *   touch an encoder . show its value        Shift + touch .. reset it
 *   Shift+Vol+Jog .... exit (the host's own escape)
 *
 * Pads, bottom row to top: the 8 vocal presets (tap one), a tuner (a needle:
 * left = flat, right = sharp; green = within 10 cents of the nearest note of
 * the voice key, yellow 25, red further), the lyrics (a count-in before the
 * first line and after any gap of 5 s or more, then how far the line is sung), and the mic
 * level (red at the top = the mic clipped; dim = speaker mode's gate is shut;
 * a violet flash = a howl was caught). With the song list open (turn the jog,
 * or Shift + any pad) the 32 pads are songs: tap one to pick it, tap it again
 * to play it.
 *
 * When a song ends (or is stopped most of the way through) having been sung, its score shows
 * (and the pads fill up to it) until a button, the jog or a pad is pressed, or for 20 s.
 *
 * Songs queued from the web page follow on, 10 s after one ends: "Next in 7s" counts at the foot of
 * the screen. Play starts the next at once; Stop (Shift + Play) holds the queue.
 *
 * Mic clash: a Schwung slot whose synth takes the line input (Line In -> FX)
 * sends a second, processed copy of the voice to the output. We warn, and a jog
 * click mutes those slots until TinyKaraoke exits (Shift + click toggles later).
 */
import {
    MoveMainKnob, MoveMainButton, MovePlay, MoveShift, MoveBack, MoveMenu,
    MoveKnob1, MoveKnob1Touch, WhiteLedBright, WhiteLedDim
} from '/data/UserData/schwung/shared/constants.mjs';
import { setButtonLED, setLED } from '/data/UserData/schwung/shared/input_filter.mjs';

const W = 128, H = 64;
const PRESETS = ["Clean Studio", "Classic Pub K", "Arena Ballad", "Pop Polish",
                 "90s Hard Tune", "Octave Duet", "Vocoder", "Monster/Chipmunk"];
const HARMONY = ["Off", "-1 Oct", "+3rd", "+5th"];

/* the 8 encoders, left to right; `ticks` = encoder detents per step for stepped values; a "pct" runs 0..100
 * unless it says min / max. The preset is picked on the bottom row of pads (and in the web page). */
const ENC = [
    { key: "key",     label: "Track Key",       kind: "int",  min: -6, max: 6, ticks: 3,
      fmt: v => (v > 0 ? "+" : "") + v + " st" },
    { key: "polish",  label: "Polish / Comp",   kind: "pct" },
    { key: "tune",    label: "Pitch Tune",      kind: "pct" },
    { key: "harmony", label: "Harmony",         kind: "enum", options: HARMONY, ticks: 4 },
    { key: "formant", label: "Formant",         kind: "pct", min: -100, max: 100,
      fmt: v => v === 0 ? "Natural" : (vals.preset === "Monster/Chipmunk" ? (v < 0 ? "Monster " : "Chipmunk ") : "")
                                    + (v > 0 ? "+" : "") + v + "%" },
    { key: "echo",    label: "Echo / Delay",    kind: "pct" },
    { key: "reverb",  label: "Reverb",          kind: "pct" },
    { key: "mix",     label: "Mic / Track Mix", kind: "pct",
      fmt: v => "Mic " + Math.min(100, v * 2) + " Trk " + Math.min(100, (100 - v) * 2) }
];

let vals = { key: 0, preset: "Clean Studio", polish: 50, tune: 20, harmony: "Off", formant: 0, echo: 10, reverb: 25, mix: 50 };
let st = { rev: -1, playing: 0, pos: 0, dur: 0, buffering: 0, loading: 0, song: -1, count: 0, ended: 0, msg: "" };
let shift = false;
let tickN = 0;
let dirty = true;
let overlay = -1, overlayUntil = 0;          /* encoder index shown, and until which tick */
const touched = new Set();
const tickAcc = new Array(8).fill(0);
let lastEdit = 0;                            /* tick of the last local edit: state reads don't fight a turning knob */
const pending = {};
let browsing = false, cursor = 0;
const names = new Map();
let namesCount = -1;
const keyTags = new Map();                   /* song index -> its key ("Am"; "" none, "?" not found yet); asked again on a new rev */
let songName = "";
let marquee = 0;

/* lyrics: the DSP draws the whole screen (128 x 64) and sends it as runs */
let lyrRev = "0";
let lyrInk = false;
let lyrRows = [];
let showLyrics = true;

let speakerOn = false;
let blendOn = true, blendDb = 0, blendCut = 0;        /* auto blend, and the voice gain it gives (from "pads") */
let echoSync = true, songBpm = "";       /* echo in time, and the song's tempo ("" unknown) */
let toast = "", toastUntil = 0;
/* the queue (filled by the web page): how many wait, seconds to the next (-1 not counting), its name */
let queue = { n: 0, secs: -1, name: "" };
/* the score: the DSP gives one at a song's end (an id that counts up) */
let scoreSeen = null, scoreCard = null, scoreAt = 0;
const SCORE_TICKS = 1200;                    /* ~20 s on screen */

/* pads: 68 is bottom left, rows of 8 going up. Colours are Move palette indices:
 * bright hues 1..26, each with a dark (63 + 2n) and a very dark (64 + 2n) shade. */
const PAD0 = 68;
const vdark = n => 64 + 2 * n;   /* (dark is 63 + 2n) */
const dark = n => 63 + 2 * n;
const WHITE = 120, DARK_GREY = 119, RED = 1, ORANGE = 3, YELLOW = 7, GREEN = 11,
      TEAL = 14, CYAN = 15, AZURE = 16, VIOLET = 19, E_VIOLET = 20, PINK = 23;
const PRESET_HUE = [YELLOW, ORANGE, VIOLET, PINK, GREEN, AZURE, TEAL, RED];
const METER_DB = [-48, -42, -36, -30, -24, -18, -12, -6];
const padWant = new Array(32).fill(0), padSent = new Array(32).fill(-1);
let padScan = 0;
const pad = { db: -120, clip: false, gate: -1, voiced: false, cents: 0, cue: 0, prog: -1 };
let padCatches = -1, flashUntil = 0;
let padWarns = -1, warnUntil = 0;     /* feedback heard with speaker mode off: red blink on the mic row, and a toast */
let tuneOn = false, tuneRun = 0, tuneCents = 0;

/* mic clash: bit i = Schwung slot i */
const SLOTS = 4;
const MUTE_NOTE = "/data/UserData/schwung/modules/overtake/tinykaraoke/muted-slots.txt";
let clash = 0;                /* slots audibly using the mic */
let ours = 0;                 /* slots we muted, and will unmute */
let dismissed = 0;            /* slots the user chose to leave alone */
let prompt = false;
let muteReqSeen = null;       /* the web page's mute button, counted by the DSP */

/* ------------------------------------------------------------------ DSP bridge */
function getp(k) {
    const v = host_module_get_param(k);
    return v === null || v === undefined ? null : String(v);
}
function setp(k, v) { pending[k] = String(v); }
function flush() {
    for (const k in pending) { host_module_set_param(k, pending[k]); delete pending[k]; }
}

function pollStatus() {
    const s = getp("status");
    if (!s) return;
    const f = s.split("|");
    const rev = parseInt(f[0], 10);
    const next = {
        rev, playing: +f[1], pos: +f[2], dur: +f[3], buffering: +f[4], loading: +f[5],
        song: +f[6], count: +f[7], ended: +f[8], msg: f.slice(9).join("|")
    };
    if (next.song !== st.song) songName = getp("song_name") || "";
    if (next.count !== namesCount) { names.clear(); namesCount = next.count; if (cursor >= next.count) cursor = Math.max(0, next.count - 1); }
    if (rev !== st.rev) { keyTags.clear(); pollScore(); }    /* a key found, or a score, bumps rev */
    if (rev !== st.rev || next.pos !== st.pos) dirty = true;
    if (next.playing && !st.playing && scoreCard) closeScore();     /* the next queued song has started */
    st = next;
    setButtonLED(MovePlay, st.playing ? WhiteLedBright : WhiteLedDim);
}

function pollScore() {
    const s = getp("score");
    if (!s) return;
    const f = s.split("|").map(Number);
    if (f.length < 6) return;
    if (scoreSeen !== null && f[0] !== scoreSeen && f[1] >= 0) {
        scoreCard = { score: f[1], tune: f[2], words: f[3], best: f[4], isNew: f[5] === 1 };
        scoreAt = tickN;
        browsing = false;
        overlay = -1;
        dirty = true;
    }
    scoreSeen = f[0];
}

function closeScore() { scoreCard = null; dirty = true; }

function pollQueue() {
    const s = getp("queue");
    if (!s) return;
    const f = s.split("|");
    if (f.length < 3) return;
    const next = { n: +f[0], secs: +f[1], name: f.slice(2).join("|") };
    if (next.n !== queue.n || next.secs !== queue.secs || next.name !== queue.name) dirty = true;
    queue = next;
}

function pollState() {
    if (tickN - lastEdit < 45) return;       /* a knob was turned in the last ~0.75 s */
    const s = getp("state");
    if (!s) return;
    try {
        const o = JSON.parse(s);
        for (const e of ENC) if (o[e.key] !== undefined) vals[e.key] = e.kind === "enum" ? o[e.key] : parseInt(o[e.key], 10);
        if (o.preset !== undefined) vals.preset = o.preset;
        if (o.speaker !== undefined) speakerOn = o.speaker === "1";
        if (o.blend !== undefined) blendOn = o.blend === "1";
        if (o.echosync !== undefined) echoSync = o.echosync === "1";
        if (o.songBpm !== undefined) songBpm = o.songBpm;
        if (o.muteReq !== undefined) {
            const n = parseInt(o.muteReq, 10);
            if (muteReqSeen !== null && n !== muteReqSeen) toggleMute();
            muteReqSeen = n;
        }
        /* tell the web page; resent until the DSP has it (writes can be dropped) */
        if (o.clash !== undefined && (+o.clash !== clash || +o.clashMuted !== ours)) setp("mic_clash", clash + "," + ours);
        dirty = true;
    } catch (err) { /* half a read: next time */ }
}

function pollLyrics() {
    const r = getp("lyrics:" + lyrRev);
    if (!r || r === "=") return;
    const a = r.indexOf("|"), b = r.indexOf("|", a + 1);
    if (a < 0 || b < 0) return;
    lyrRev = r.slice(0, a);
    lyrInk = r.slice(a + 1, b) === "1";
    lyrRows = lyrInk ? r.slice(b + 1).split("/") : [];
    if (showLyrics && !browsing) dirty = true;
}

/* the pads' readings, ~30 times a second */
function pollPads() {
    const s = getp("pads");
    if (!s) return;
    const f = s.split("|");
    if (f.length < 8) return;
    pad.db = +f[0]; pad.clip = f[1] === "1"; pad.gate = +f[2];
    const catches = +f[3];
    if (padCatches >= 0 && catches > padCatches) flashUntil = tickN + 24;
    padCatches = catches;
    if (f.length > 10) {
        const warns = +f[10];
        if (padWarns >= 0 && warns > padWarns && !speakerOn) {
            warnUntil = tickN + 60;
            showToast("Feedback?\nShift+Back turns on\nspeaker mode", 150);
        }
        padWarns = warns;
    }
    pad.voiced = f[4] === "1" && pad.db > -50; pad.cents = +f[5]; pad.cue = +f[6];
    if (f.length > 8) blendDb = +f[8];
    if (f.length > 11) blendCut = +f[11];
    /* line progress only goes forward, or back to the start of a new line: a small step
     * back is the page turning at the end of a line, and would flick a pad off and on */
    const pr = +f[7];
    if (pr < 0 || pad.prog < 0 || pr >= pad.prog || pad.prog - pr > 300) pad.prog = pr;
    /* the tuner holds steady: on after 2 voiced readings, off after 5 without; the needle smoothed */
    if (pad.voiced) {
        tuneCents = pad.cents;                        /* already averaged by the DSP */
        if (tuneOn) tuneRun = 0;
        else if (++tuneRun >= 2) { tuneOn = true; tuneRun = 0; }
    } else if (tuneOn) {
        if (++tuneRun >= 5) { tuneOn = false; tuneRun = 0; }
    } else tuneRun = 0;
}

function setPad(row, col, c) { padWant[row * 8 + col] = c; }

function padsPlaying() {
    /* row 0: the presets, each in its own full-bright colour, the chosen one white */
    const cur = PRESETS.indexOf(vals.preset);
    for (let i = 0; i < 8; i++) setPad(0, i, i === cur ? WHITE : PRESET_HUE[i]);
    /* row 1: the tuner. A needle across the row (-50 cents at the left edge, +50 at the
     * right), drawn on the two pads it falls between, the nearer brighter, so it glides.
     * Its colour is how close: green within 10 cents (both middle pads), yellow 25, red.
     * The middle two stay faintly lit as the mark. */
    for (let i = 0; i < 8; i++) setPad(1, i, i === 3 || i === 4 ? vdark(GREEN) : 0);
    if (tuneOn) {
        const c = Math.max(-50, Math.min(50, tuneCents)), a = Math.abs(c);
        const hue = a < 10 ? GREEN : a < 25 ? YELLOW : RED;
        if (a < 10) { setPad(1, 3, GREEN); setPad(1, 4, GREEN); }
        else {
            const p = 3.5 + c / 50 * 3.5, lo = Math.floor(p), f = p - lo;
            if (f < 0.25 || lo === 7) setPad(1, lo, hue);
            else if (f > 0.75) setPad(1, lo + 1, hue);
            else { setPad(1, lo, f < 0.5 ? hue : dark(hue)); setPad(1, lo + 1, f < 0.5 ? dark(hue) : hue); }
        }
    }
    /* row 2: the lyrics: counting in, or how far the line being sung has got */
    for (let i = 0; i < 8; i++) {
        let c = 0;
        if (pad.cue > 0) c = i < pad.cue ? (pad.cue > 2 ? CYAN : WHITE) : 0;
        else if (pad.prog >= 0) {
            const at = pad.prog * 8 / 1000;
            c = i < Math.floor(at) ? YELLOW : i === Math.floor(at) && at - i >= 0.25 ? dark(YELLOW) : 0;
        }
        setPad(2, i, c);
    }
    /* row 3: the mic */
    const shut = pad.gate === 0;
    for (let i = 0; i < 8; i++) {
        const h = i < 5 ? GREEN : i < 7 ? YELLOW : RED;
        setPad(3, i, pad.db >= METER_DB[i] ? (shut ? vdark(h) : h) : 0);
    }
    if (pad.clip) setPad(3, 7, RED);
    if (tickN < flashUntil) for (let i = 0; i < 8; i++) setPad(3, i, E_VIOLET);
    if (tickN < warnUntil && ((warnUntil - tickN) / 6 | 0) % 2) for (let i = 0; i < 8; i++) setPad(3, i, RED);
}

/* the score: the pads fill up from the bottom left (red, orange, yellow, green rows) to it;
 * a new best then flashes white */
function padsScore() {
    const n = Math.round(scoreCard.score * 32 / 100);
    const shown = Math.min(n, Math.floor((tickN - scoreAt) / 3));
    const hue = [RED, ORANGE, YELLOW, GREEN];
    for (let i = 0; i < 32; i++) {
        let c = i < shown ? hue[i >> 3] : 0;
        if (c && scoreCard.isNew && shown === n && (tickN >> 4) & 1) c = WHITE;
        setPad(i >> 3, i & 7, c);
    }
}

/* the song list as a launchpad: 32 songs a page, top-left first */
function padSong(i) { return Math.floor(cursor / 32) * 32 + (3 - (i >> 3)) * 8 + (i & 7); }
function padsSongs() {
    for (let i = 0; i < 32; i++) {
        const idx = padSong(i);
        let c = 0;
        if (idx < st.count) {
            if (idx === cursor && idx === st.song) c = tickN % 30 < 15 ? WHITE : GREEN;
            else if (idx === cursor) c = WHITE;
            else if (idx === st.song) c = GREEN;
            else c = vdark(AZURE);
        }
        padWant[i] = c;
    }
}

/* at most 12 changes a tick (the LED buffer takes ~60), and one pad re-sent every
 * 4 ticks in turn, which heals anything the host or a lost packet changed */
function sendPads() {
    let budget = 12;
    for (let k = 0; k < 32 && budget > 0; k++) {
        const j = (padScan + k) & 31;
        if (padWant[j] !== padSent[j]) { setLED(PAD0 + j, padWant[j], true); padSent[j] = padWant[j]; budget--; }
    }
    padScan = (padScan + 5) & 31;
    if (budget > 0 && (tickN & 3) === 0) {
        const j = (tickN >> 2) & 31;
        setLED(PAD0 + j, padWant[j], true);
        padSent[j] = padWant[j];
    }
}

function padPress(i) {
    if (prompt) return;
    if (scoreCard) { closeScore(); return; }
    if (browsing) {
        const idx = padSong(i);
        if (idx >= st.count) return;
        if (idx === cursor) jogClick();               /* the second tap plays it */
        else { cursor = idx; dirty = true; }
        return;
    }
    if (shift) { browsing = true; cursor = st.song >= 0 ? st.song : cursor; dirty = true; return; }
    if (i < 8) {                                      /* a preset */
        vals.preset = PRESETS[i];
        setp("preset", i);
        lastEdit = tickN - 40;                        /* it moves other knobs: read them back soon */
        showOverlay(1);
    }
}

function songAt(i) {
    if (!names.has(i)) names.set(i, getp("song:" + i) || "?");
    return names.get(i);
}

function keyAt(i) {
    if (!keyTags.has(i)) { const v = getp("songkey:" + i); keyTags.set(i, v === null ? "?" : v); }
    const v = keyTags.get(i);
    return v === "?" ? "" : v;
}

/* ------------------------------------------------------------------ other slots on the mic */
function slotGet(i, key) {
    const v = shadow_get_param(i, key);
    return v === null || v === undefined ? null : String(v);
}

/* blocking where the host offers it: a dropped unmute would leave a track silent */
function slotMute(i, on) {
    if (typeof shadow_set_param_timeout === "function") shadow_set_param_timeout(i, "slot:muted", on ? "1" : "0", 200);
    else shadow_set_param(i, "slot:muted", on ? "1" : "0");
}

/* remember what we muted on disk, so a crash can't leave it that way for good */
function saveNote() {
    if (typeof host_write_file === "function") host_write_file(MUTE_NOTE, String(ours));
}

function unmuteOurs() {
    for (let i = 0; i < SLOTS; i++) if (ours & (1 << i)) slotMute(i, false);
    ours = 0;
    saveNote();
}

function restoreFromNote() {
    if (typeof host_read_file !== "function" || typeof shadow_get_param !== "function") return;
    ours = (parseInt(host_read_file(MUTE_NOTE) || "0", 10) || 0) & ((1 << SLOTS) - 1);
    if (ours) unmuteOurs();
}

function scanSlots() {
    if (typeof shadow_get_param !== "function") return;
    let mic = 0;
    for (let i = 0; i < SLOTS; i++) {
        const bit = 1 << i;
        if (slotGet(i, "synth:consumes_line_input") !== "1") continue;
        const muted = slotGet(i, "slot:muted");
        if (muted === "1") continue;
        if (muted === "0" && (ours & bit)) { ours &= ~bit; dismissed |= bit; saveNote(); }   /* unmuted elsewhere */
        const vol = slotGet(i, "slot:volume");
        if (vol !== null && parseFloat(vol) === 0) continue;
        if (slotGet(i, "synth:bypassed") === "1") continue;
        mic |= bit;
    }
    if (mic !== clash) dirty = true;
    clash = mic;
    const ask = (clash & ~dismissed) !== 0;
    if (ask !== prompt) dirty = true;
    prompt = ask;
}

function toggleMute() {
    if (clash) {
        for (let i = 0; i < SLOTS; i++) if (clash & (1 << i)) slotMute(i, true);
        ours |= clash;
        clash = 0;
        saveNote();
    } else if (ours) {
        dismissed |= ours;
        clash = ours;
        unmuteOurs();
    }
    prompt = false;
    dirty = true;
}

function dismissPrompt() {
    dismissed |= clash;
    prompt = false;
    dirty = true;
}

function trackNames(mask) {
    const n = [];
    for (let i = 0; i < SLOTS; i++) if (mask & (1 << i)) n.push(i + 1);
    return (n.length > 1 ? "Tracks " : "Track ") + n.join("+");
}

/* ------------------------------------------------------------------ input */
function turnEncoder(i, d) {
    const e = ENC[i];
    lastEdit = tickN;
    showOverlay(i);
    if (e.kind === "pct") {
        const step = Math.abs(d) > 1 ? d * 2 : d;
        vals[e.key] = Math.max(e.min ?? 0, Math.min(e.max ?? 100, vals[e.key] + step));
        setp(e.key, vals[e.key]);
        return;
    }
    tickAcc[i] += d;
    const steps = Math.trunc(tickAcc[i] / e.ticks);
    if (!steps) return;
    tickAcc[i] -= steps * e.ticks;
    if (e.kind === "int") {
        vals[e.key] = Math.max(e.min, Math.min(e.max, vals[e.key] + steps));
        setp(e.key, vals[e.key]);
    } else {
        let idx = e.options.indexOf(vals[e.key]);
        idx = Math.max(0, Math.min(e.options.length - 1, (idx < 0 ? 0 : idx) + steps));
        vals[e.key] = e.options[idx];
        setp(e.key, idx);
    }
}

function showOverlay(i) { overlay = i; overlayUntil = tickN + 60; dirty = true; }

function jogTurn(d) {
    if (prompt) { dismissPrompt(); return; }
    if (!browsing) { browsing = true; cursor = st.song >= 0 ? st.song : cursor; }
    if (st.count > 0) cursor = Math.max(0, Math.min(st.count - 1, cursor + d));
    dirty = true;
}

function jogClick() {
    if (prompt || (shift && (clash || ours))) { toggleMute(); return; }
    if (browsing && st.count > 0) {
        /* with songs queued, picking the song just finished means that song again, not the queue's */
        if (cursor === st.song && !st.loading && !(st.ended && queue.n)) host_module_set_param("transport", "toggle");
        else host_module_set_param("play_song", String(cursor));
        browsing = false;
    } else {
        host_module_set_param("transport", "toggle");
    }
    dirty = true;
}

globalThis.onMidiMessageInternal = function (data) {
    const status = data[0] & 0xF0, d1 = data[1], d2 = data[2];
    if (status === 0xB0) {
        if (d1 === MoveShift) { shift = d2 > 63; return; }
        if (d1 >= MoveKnob1 && d1 < MoveKnob1 + 8) { turnEncoder(d1 - MoveKnob1, d2 < 64 ? d2 : d2 - 128); return; }
        if (d1 === MoveMainKnob) { if (scoreCard) closeScore(); else jogTurn(d2 < 64 ? d2 : d2 - 128); return; }
        if (d2 < 64) return;                               /* buttons: act on press only */
        if (scoreCard) {                                   /* the score card goes; Play still plays */
            closeScore();
            if (d1 !== MovePlay) return;
        }
        if (d1 === MoveMainButton) jogClick();
        else if (d1 === MovePlay) host_module_set_param("transport", shift ? "stop" : "toggle");
        else if (d1 === MoveBack && shift) {
            speakerOn = !speakerOn;
            setp("speaker", speakerOn ? "1" : "0");
            lastEdit = tickN;
            showToast(speakerOn ? "Speaker mode on" : "Speaker mode off");
        }
        else if (d1 === MoveBack) { if (prompt) dismissPrompt(); browsing = false; overlay = -1; dirty = true; }
        else if (d1 === MoveMenu) {
            if (shift) host_module_set_param("rescan", "1");
            else { showLyrics = !showLyrics; dirty = true; }
        }
        return;
    }
    if ((status === 0x90 || status === 0x80 || status === 0xA0) && d1 >= PAD0 && d1 < PAD0 + 32) {
        if (status === 0x90 && d2 > 0) padPress(d1 - PAD0);
        return;
    }
    if ((status === 0x90 || status === 0x80) && d1 >= MoveKnob1Touch && d1 < MoveKnob1Touch + 8) {
        const i = d1 - MoveKnob1Touch, on = status === 0x90 && d2 > 63;
        if (on) {
            touched.add(i);
            if (shift) { host_module_set_param("reset", ENC[i].key); lastEdit = tickN - 40; }
            showOverlay(i);
        } else {
            touched.delete(i);
            overlayUntil = tickN + 30;
        }
    }
};

globalThis.onMidiMessageExternal = function () {};

/* ------------------------------------------------------------------ drawing */
function mmss(s) {
    s = Math.max(0, Math.floor(s));
    return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0");
}

function clip(text, w) {
    if (text_width(text) <= w) return text;
    while (text.length > 1 && text_width(text + "..") > w) text = text.slice(0, -1);
    return text + "..";
}

function drawTopBar() {
    fill_rect(0, 0, W, 10, 1);
    const right = st.dur > 0 ? "-" + mmss(st.dur - st.pos) : "";
    const rw = right ? text_width(right) + 3 : 0;
    const avail = W - rw - 2;
    let title = songName || "TinyKaraoke";
    if (songName && !st.playing) title = "|| " + title;
    if (text_width(title) > avail) {
        /* marquee: scroll one character every 8 ticks, pause at the start */
        const shown = title + "   " + title;
        const off = Math.max(0, Math.floor(marquee / 8) - 4) % (title.length + 3);
        title = clip(shown.slice(off), avail);
    }
    print(1, 1, title, 0);
    if (right) print(W - rw + 1, 1, right, 0);
}

function drawHud() {
    const k = vals.key;
    const badge = "Key " + (k > 0 ? "+" : "") + k;
    print(0, 13, badge, 1);
    const bw = text_width(badge);
    print(bw + 6, 13, clip(vals.preset, W - bw - 6), 1);

    let line;
    if (st.loading) line = clip(st.msg || "Loading...", W);
    else if (st.song < 0 && !(st.dur > 0)) line = st.count ? "Turn jog: pick a song" : clip(st.msg || "No songs", W);
    else if (st.buffering) line = "Buffering...";
    else if (st.ended) line = "Finished";
    else line = st.playing ? "> Playing" : "|| Paused";
    print(0, 28, line, 1);
    if (speakerOn) print(W - text_width("SPK"), 28, "SPK", 1);
    if (clash) print(0, 36, "! " + trackNames(clash) + " uses mic", 1);
    else if (ours) print(0, 36, trackNames(ours) + " muted", 1);

    /* progress */
    draw_rect(0, 44, W, 5, 1);
    if (st.dur > 0) fill_rect(1, 45, Math.round((W - 2) * Math.min(1, st.pos / st.dur)), 3, 1);
    print(0, 54, mmss(st.pos), 1);
    const t = st.dur > 0 ? mmss(st.dur) : "";
    if (t) print(W - text_width(t), 54, t, 1);
}

function drawLyrics() {
    for (let y = 0; y < lyrRows.length && y < H; y++) {
        const row = lyrRows[y];
        for (let i = 0; i + 3 < row.length; i += 4) {
            const x = parseInt(row.substr(i, 2), 16), w = parseInt(row.substr(i + 2, 2), 16);
            if (x >= 0 && w > 0 && x + w <= W) fill_rect(x, y, w, 1, 1);
        }
    }
}

/* the song list shows one song at a time, big: Schwung's Tamzen fonts (largest that fits) */
const FONT_DIR = "/data/UserData/schwung/host/fonts/tamzen-", DEFAULT_FONT = "/data/UserData/schwung/host/font.png";
const BIG = [20, 16, 13];
function useFont(h) {
    if (typeof set_font !== "function") return false;
    try { return !!set_font(h ? FONT_DIR + h + ".png" : DEFAULT_FONT); } catch (e) { return false; }
}

/* "VSPH04-611 - Michael Jackson - Thriller" -> ["Michael Jackson", "Thriller"] (the disc code goes) */
function splitName(n) {
    n = n.replace(/^[A-Z]{2,}[A-Z0-9]*[-_. ]?\d+[A-Z0-9]*\s*-\s+/, "");
    const i = n.indexOf(" - ");
    return i > 0 ? [n.slice(0, i), n.slice(i + 3)] : ["", n];
}

/* words onto lines no wider than w (in the current font); a word too long is broken */
function wrap(text, w) {
    const lines = [];
    let cur = "";
    for (let word of text.split(/\s+/).filter(Boolean)) {
        while (text_width(word) > w && word.length > 1) {
            let k = word.length - 1;
            while (k > 1 && text_width(word.slice(0, k)) > w) k--;
            if (cur) { lines.push(cur); cur = ""; }
            lines.push(word.slice(0, k));
            word = word.slice(k);
        }
        const t = cur ? cur + " " + word : word;
        if (!cur || text_width(t) <= w) cur = t;
        else { lines.push(cur); cur = word; }
    }
    if (cur) lines.push(cur);
    return lines;
}

function drawBigSong() {
    const [artist, title0] = splitName(songAt(cursor));
    const title = title0 || artist;
    const here = cursor === st.song;
    /* a small line: the artist, the song's key, and where we are (inverted on the song that is playing) */
    const key = keyAt(cursor);
    const pos = (key ? key + "  " : "") + (cursor + 1) + "/" + st.count;
    if (here) fill_rect(0, 0, W, 10, 1);
    const pw = text_width(pos);
    print(W - pw - 1, 1, pos, here ? 0 : 1);
    const who = title0 ? artist : "";
    if (who) print(1, 1, clip(who, W - pw - 6), here ? 0 : 1);
    /* the title, as big as fits */
    const top = 12, room = H - top;
    for (let f = 0; f < BIG.length; f++) {
        if (!useFont(BIG[f])) continue;
        const fh = get_font_height() || BIG[f];
        const lines = wrap(title, W - 2);
        if (lines.length * fh > room && f < BIG.length - 1) continue;
        const n = Math.max(1, Math.min(lines.length, Math.floor(room / fh)));
        let y = top + Math.max(0, (room - n * fh) >> 1);
        for (let i = 0; i < n; i++, y += fh) {
            const t = i === n - 1 && n < lines.length ? clip(lines.slice(i).join(" "), W - 2) : lines[i];
            print(Math.max(0, (W - text_width(t)) >> 1), y, t, 1);
        }
        useFont(0);
        return true;
    }
    useFont(0);
    return false;
}

function drawBrowser() {
    if (st.count > 0 && drawBigSong()) return;
    drawTopBar();
    print(0, 12, "Songs " + (st.count ? cursor + 1 : 0) + "/" + st.count, 1);
    const rows = 4, top = Math.max(0, Math.min(cursor - 1, st.count - rows));
    for (let r = 0; r < rows; r++) {
        const i = top + r;
        if (i >= st.count) break;
        const y = 23 + r * 10;
        const nm = clip((i === st.song ? "* " : "") + songAt(i), W - 4);
        if (i === cursor) { fill_rect(0, y - 1, W, 10, 1); print(2, y, nm, 0); }
        else print(2, y, nm, 1);
    }
}

function drawOverlay() {
    const e = ENC[overlay];
    const v = vals[e.key];
    fill_rect(4, 13, W - 8, 46, 0);
    draw_rect(4, 13, W - 8, 46, 1);
    let label = e.label;
    if (e.key === "mix" && blendOn) {
      label = "Mix  auto " + (blendDb >= 0 ? "+" : "") + Math.round(blendDb) + " dB";
      if (blendCut <= -0.5) label += "  trk " + Math.round(blendCut);
    }
    if (e.key === "echo" && echoSync && songBpm) label = "Echo  in time " + songBpm;
    print(10, 17, clip(label, W - 20), 1);
    const txt = e.fmt ? e.fmt(v) : e.kind === "pct" ? v + "%" : String(v);
    print(10, 31, clip(txt, W - 20), 1);
    let frac;
    if (e.kind === "pct") frac = (v - (e.min ?? 0)) / ((e.max ?? 100) - (e.min ?? 0));
    else if (e.kind === "int") frac = (v - e.min) / (e.max - e.min);
    else frac = Math.max(0, e.options.indexOf(v)) / (e.options.length - 1);
    draw_rect(10, 45, W - 20, 7, 1);
    fill_rect(11, 46, Math.round((W - 22) * frac), 5, 1);
    if (e.kind === "int" || (e.min ?? 0) < 0) fill_rect(10 + Math.round((W - 20) / 2), 44, 1, 9, 1);   /* centre mark */
}

function scoreWord(n) { return n >= 90 ? "Superstar!" : n >= 75 ? "Great singing!" : n >= 60 ? "Nice one!" : "Keep at it!"; }

function drawScore() {
    const c = scoreCard;
    const mid = t => Math.max(0, (W - text_width(t)) >> 1);
    const head = scoreWord(c.score);
    print(mid(head), 1, head, 1);
    const num = String(c.score);
    if (useFont(BIG[0])) { print(mid(num), 13, num, 1); useFont(0); }
    else print(mid(num), 20, num, 1);
    const parts = "Tune " + c.tune + "%" + (c.words >= 0 ? "  Words " + c.words + "%" : "");
    print(mid(clip(parts, W)), 40, clip(parts, W), 1);
    const foot = c.isNew ? (c.best >= 0 ? "New best! (was " + c.best + ")" : "Your first score") : "Best " + c.best;
    print(mid(foot), 53, foot, 1);
}

function showToast(t, ticks = 90) { toast = t; toastUntil = tickN + ticks; dirty = true; }

/* a toast may have two lines ("\n") */
function drawToast() {
    const lines = toast.split("\n");
    let w = 0;
    for (const l of lines) w = Math.max(w, text_width(l));
    w += 12;
    const x = Math.max(0, (W - w) >> 1), h = 6 + 10 * lines.length, y = 24 - 5 * (lines.length - 1);
    fill_rect(x, y, w, h, 0);
    draw_rect(x, y, w, h, 1);
    lines.forEach((l, i) => print(x + 6, y + 4 + 10 * i, l, 1));
}

/* over the foot of the screen while the next queued song counts down; on the score card it
 * takes turns with the best score, 2 s each */
function drawNext() {
    if (queue.secs < 0 || browsing || (scoreCard && tickN % 240 >= 120)) return;
    fill_rect(0, 53, W, 11, 1);
    print(2, 55, clip("Next in " + queue.secs + "s: " + splitName(queue.name)[1], W - 4), 0);
}

function drawPrompt() {
    fill_rect(0, 11, W, 52, 0);
    draw_rect(0, 11, W, 52, 1);
    print(4, 15, trackNames(clash) + " also", 1);
    print(4, 25, "uses your mic", 1);
    print(4, 39, "Click: mute it", 1);
    print(4, 50, "Turn: leave it", 1);
}

function draw() {
    clear_screen();
    if (scoreCard && !browsing) drawScore();
    else if (!browsing && showLyrics && st.song >= 0 && (lyrInk || (st.playing && !st.loading && !st.buffering))) drawLyrics();   /* full screen; blank between pages, as on a disc (not the title bar) */
    else if (browsing) drawBrowser();             /* the top bar only if the big view can't draw */
    else {
        drawTopBar();
        drawHud();
    }
    drawNext();
    if (overlay >= 0) drawOverlay();
    if (toast) drawToast();
    if (prompt) drawPrompt();
}

/* ------------------------------------------------------------------ lifecycle */
globalThis.init = function () {
    tickN = 0;
    dirty = true;
    padSent.fill(-1);
    lastEdit = -1000;
    dismissed = 0;
    muteReqSeen = null;
    restoreFromNote();
};

globalThis.onUnload = function () { if (ours) unmuteOurs(); };

globalThis.onResume = function () { dirty = true; st.rev = -1; padSent.fill(-1); };

globalThis.tick = function () {
    tickN++;
    marquee++;
    flush();
    if (tickN % 6 === 1) pollStatus();
    if (tickN % 20 === 7) pollQueue();
    if (tickN % 120 === 9) scanSlots();           /* slot reads are slow round trips: every few seconds */
    if (tickN % 60 === 3) pollState();
    if (tickN % 3 === 2 && (st.song >= 0 || lyrInk)) pollLyrics();
    if (!browsing && tickN % 2 === 0) pollPads();
    if (scoreCard && tickN - scoreAt > SCORE_TICKS) closeScore();
    if (tickN % 2 === 0) { if (browsing) padsSongs(); else if (scoreCard) padsScore(); else padsPlaying(); }
    sendPads();
    if (overlay >= 0 && touched.size === 0 && tickN > overlayUntil) { overlay = -1; dirty = true; }
    if (toast && tickN > toastUntil) { toast = ""; dirty = true; }
    if (songName && tickN % 8 === 0) dirty = true;           /* marquee */
    if (scoreCard && queue.secs >= 0 && tickN % 120 === 0) dirty = true;
    if (dirty) { draw(); dirty = false; }
};
