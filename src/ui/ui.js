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
 *   Encoders 1-8 ..... Key, Preset, Polish, Tune, Harmony, Echo, Reverb, Mix
 *   touch an encoder . show its value        Shift + touch .. reset it
 *   Shift+Vol+Jog .... exit (the host's own escape)
 *
 * Mic clash: a Schwung slot whose synth takes the line input (Line In -> FX)
 * sends a second, processed copy of the voice to the output. We warn, and a jog
 * click mutes those slots until TinyKaraoke exits (Shift + click toggles later).
 */
import {
    MoveMainKnob, MoveMainButton, MovePlay, MoveShift, MoveBack, MoveMenu,
    MoveKnob1, MoveKnob1Touch, WhiteLedBright, WhiteLedDim
} from '/data/UserData/schwung/shared/constants.mjs';
import { setButtonLED } from '/data/UserData/schwung/shared/input_filter.mjs';

const W = 128, H = 64;
const PRESETS = ["Clean Studio", "Classic Pub K", "Arena Ballad", "Pop Polish",
                 "90s Hard Tune", "Octave Duet", "Vocoder", "Monster/Chipmunk"];
const HARMONY = ["Off", "-1 Oct", "+3rd", "+5th", "Formant -", "Formant +"];

/* the 8 encoders, left to right; `ticks` = encoder detents per step for stepped values */
const ENC = [
    { key: "key",     label: "Track Key",       kind: "int",  min: -6, max: 6, ticks: 3,
      fmt: v => (v > 0 ? "+" : "") + v + " st" },
    { key: "preset",  label: "Vocal Preset",    kind: "enum", options: PRESETS, ticks: 4 },
    { key: "polish",  label: "Polish / Comp",   kind: "pct" },
    { key: "tune",    label: "Pitch Tune",      kind: "pct" },
    { key: "harmony", label: "Harmony/Formant", kind: "enum", options: HARMONY, ticks: 4 },
    { key: "echo",    label: "Echo / Delay",    kind: "pct" },
    { key: "reverb",  label: "Reverb",          kind: "pct" },
    { key: "mix",     label: "Mic / Track Mix", kind: "pct",
      fmt: v => "Mic " + Math.min(100, v * 2) + " Trk " + Math.min(100, (100 - v) * 2) }
];

let vals = { key: 0, preset: "Clean Studio", polish: 50, tune: 20, harmony: "Off", echo: 10, reverb: 25, mix: 50 };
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
let songName = "";
let marquee = 0;

/* lyrics: the DSP draws the whole screen (128 x 64) and sends it as runs */
let lyrRev = "0";
let lyrInk = false;
let lyrRows = [];
let showLyrics = true;

let speakerOn = false;
let toast = "", toastUntil = 0;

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
    if (rev !== st.rev || next.pos !== st.pos) dirty = true;
    st = next;
    setButtonLED(MovePlay, st.playing ? WhiteLedBright : WhiteLedDim);
}

function pollState() {
    if (tickN - lastEdit < 45) return;       /* a knob was turned in the last ~0.75 s */
    const s = getp("state");
    if (!s) return;
    try {
        const o = JSON.parse(s);
        for (const e of ENC) if (o[e.key] !== undefined) vals[e.key] = e.kind === "enum" ? o[e.key] : parseInt(o[e.key], 10);
        if (o.speaker !== undefined) speakerOn = o.speaker === "1";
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

function songAt(i) {
    if (!names.has(i)) names.set(i, getp("song:" + i) || "?");
    return names.get(i);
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
        vals[e.key] = Math.max(0, Math.min(100, vals[e.key] + step));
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
        if (e.key === "preset") lastEdit = tickN - 40;   /* a preset moves other knobs: read them back soon */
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
        if (cursor === st.song && !st.loading) host_module_set_param("transport", "toggle");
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
        if (d1 === MoveMainKnob) { jogTurn(d2 < 64 ? d2 : d2 - 128); return; }
        if (d2 < 64) return;                               /* buttons: act on press only */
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
    else if (st.song < 0 && !(st.dur > 0)) line = st.count ? "Turn the jog: pick a song" : clip(st.msg || "No songs", W);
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

function drawBrowser() {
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
    print(10, 17, e.label, 1);
    const txt = e.fmt ? e.fmt(v) : e.kind === "pct" ? v + "%" : String(v);
    print(10, 31, clip(txt, W - 20), 1);
    let frac;
    if (e.kind === "pct") frac = v / 100;
    else if (e.kind === "int") frac = (v - e.min) / (e.max - e.min);
    else frac = Math.max(0, e.options.indexOf(v)) / (e.options.length - 1);
    draw_rect(10, 45, W - 20, 7, 1);
    fill_rect(11, 46, Math.round((W - 22) * frac), 5, 1);
    if (e.kind === "int") fill_rect(10 + Math.round((W - 20) / 2), 44, 1, 9, 1);   /* centre mark */
}

function showToast(t) { toast = t; toastUntil = tickN + 90; dirty = true; }

function drawToast() {
    const w = text_width(toast) + 12;
    const x = Math.max(0, (W - w) >> 1);
    fill_rect(x, 24, w, 16, 0);
    draw_rect(x, 24, w, 16, 1);
    print(x + 6, 28, toast, 1);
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
    if (!browsing && showLyrics && lyrInk && st.song >= 0) drawLyrics();      /* full screen */
    else {
        drawTopBar();
        if (browsing) drawBrowser(); else drawHud();
    }
    if (overlay >= 0) drawOverlay();
    if (toast) drawToast();
    if (prompt) drawPrompt();
}

/* ------------------------------------------------------------------ lifecycle */
globalThis.init = function () {
    tickN = 0;
    dirty = true;
    lastEdit = -1000;
    dismissed = 0;
    muteReqSeen = null;
    restoreFromNote();
};

globalThis.onUnload = function () { if (ours) unmuteOurs(); };

globalThis.onResume = function () { dirty = true; st.rev = -1; };

globalThis.tick = function () {
    tickN++;
    marquee++;
    flush();
    if (tickN % 6 === 1) pollStatus();
    if (tickN % 120 === 9) scanSlots();           /* slot reads are slow round trips: every few seconds */
    if (tickN % 60 === 3) pollState();
    if (tickN % 3 === 2 && (st.song >= 0 || lyrInk)) pollLyrics();
    if (overlay >= 0 && touched.size === 0 && tickN > overlayUntil) { overlay = -1; dirty = true; }
    if (toast && tickN > toastUntil) { toast = ""; dirty = true; }
    if (songName && tickN % 8 === 0) dirty = true;           /* marquee */
    if (dirty) { draw(); dirty = false; }
};
