/* Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only */
/*
 * TinyKaraoke on-device UI (overtake module): the OLED, the jog wheel, Play,
 * and the 8 encoders. All audio lives in tinykaraoke.so; this file only reads
 * its status and sends it parameters (host_module_get_param / _set_param).
 *
 *   Jog turn ......... browse songs          Jog click ...... load the song (plays) / play-pause
 *   Play ............. play / pause          Shift + Play ... stop (back to the start)
 *   Right arrow ...... skip to the next singer (twice while a song plays)
 *   Back ............. close the song list   Menu ........... lyrics / song info / join (the phone queue's QR code)
 *   Shift + Menu ..... rescan the song folders  Shift + Back ... speaker mode on / off
 *   Encoders 1-8 ..... Key, Polish, Tune, Harmony, Formant, Echo, Reverb, Mix (presets: the bottom pads)
 *   Shift + Mix ...... Vocal cut: the song's own singer turned down (a stereo song; a mono one can't be)
 *   touch an encoder . show its value        Shift + tap .... reset it (on release, if it wasn't turned)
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
 * On a TV: a jog click on the join screen looks for Chromecasts and Apple TVs; turn and click to put the lyrics on
 * one, click again to stop, Back to leave. An Apple TV shows a code the first time: turn and click for each digit
 * (Back: the digit before, and from the first one stop).
 *
 * Join: while the phone queue's service runs (sidecar/), Menu also reaches a QR code guests scan to add
 * songs from their phones. Holding Shift there shows the host page's code, and its PIN.
 *
 * Mic clash: a Schwung slot whose synth takes the line input (Line In -> FX)
 * sends a second, processed copy of the voice to the output. We warn, and a jog
 * click mutes those slots until TinyKaraoke exits (Shift + click toggles later).
 */
import {
    MoveMainKnob, MoveMainButton, MovePlay, MoveLeft, MoveRight, MoveShift, MoveBack, MoveMenu,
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

let vals = { key: 0, preset: "Clean Studio", polish: 50, tune: 20, harmony: "Off", formant: 0, echo: 10, reverb: 25, mix: 50, vocut: 0 };
/* Shift + the Mix knob: not one of ENC (its overlay is VOCUT_IDX) */
const VOCUT_IDX = ENC.length + 1;
const VOCUT = { key: "vocut", label: "Vocal cut", kind: "pct", fmt: v => v ? "Cut " + v + "%" : "Off" };
let vocutMono = false, vocutMel = false;   /* vocutMel: a MIDI song, whose tune it takes off instead */
const resetArm = new Set();                   /* knobs touched with Shift: reset on release unless turned (Shift + Mix turns) */
let st = { rev: -1, playing: 0, pos: 0, dur: 0, buffering: 0, loading: 0, song: -1, count: 0, ended: 0, msg: "" };
let shift = false;
let tickN = 0;
let dirty = true;
let overlay = -1, overlayUntil = 0;          /* encoder index shown (8: the preset), and until which tick */
const touched = new Set();
const tickAcc = new Array(8).fill(0);
let lastEdit = 0;                            /* tick of the last local edit: state reads don't fight a turning knob */
const pending = {};
let browsing = false, cursor = 0;
let bigTitle = false, curWas = -1, curAt = 0;      /* the song list: one big title instead; since when the cursor is here */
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
let spkWhy = -1;                      /* what turned speaker mode on by itself (engine.c's SPK_BY_*): 0 nothing did, -1 not read yet */
const SPK_WHY = ["", "Heard loudspeakers", "Heard feedback"];
let ownSpeaker = null, ownTicks = 0;  /* the Move's own speaker in use (nothing in the output socket), and for how many reads */
let blendOn = true, blendDb = 0, blendCut = 0;        /* auto blend, and the voice gain it gives (from "pads") */
let echoSync = true, songBpm = "";       /* echo in time, and the song's tempo ("" unknown) */
let toast = "", toastUntil = 0;
let skipUntil = 0;                           /* the right arrow, pressed once: again before this skips */
/* the queue (filled by the web page): how many wait, seconds to the next (-1 not counting), its name */
let queue = { n: 0, secs: -1, name: "" };
/* the phone queue: its address and the host's PIN ("" while its service isn't running), who sings now and next */
let joinUrl = "", joinPin = "", showJoin = false;
let nowWho = "", nextWho = "";
/* two singers passing the mic (a singer called "Ann vs Zoe"), as the DSP has it: whose turn, ms to the swap (-1 no more) */
let duel = null, duelSince = -1000, duelBar = "";
let brk = { left: -1, len: -1 }, brkBar = "";      /* a long gap in the singing ("pads" 14-15): ms to the next line, its length */
let endDuelUntil = 0;                        /* the left arrow, pressed once during a duel */
/* the lyrics on a TV: a jog click on the join screen. state: 0 off, 1 looking, 2 the list, 3 starting, 4 on, 5 failed */
let showTV = false, tv = { state: 0, text: "", names: [] }, tvCur = 0, tvHold = 0;
let code = [0, 0, 0, 0], codeAt = 0, codeSent = false;      /* an Apple TV's, as it is put in */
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
/* The settings kept from one session to the next: the voice, not what belongs to one song or one moment (the song's key shift, the
 * Vocal cut, the muted mic, a voice key picked by hand). An update leaves this file where it is (Schwung's manager merges the
 * tarball in, and install.sh replaces named files only). */
const KNOBS_FILE = "/data/UserData/schwung/modules/overtake/tinykaraoke/knobs.json";
const KNOBS_KEEP = ["preset", "polish", "tune", "harmony", "formant", "echo", "reverb", "mix", "mic_gain", "speaker", "spkWhy", "spkauto",
                    "blend", "autokey", "echosync", "level"];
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
    if (rev !== st.rev) { keyTags.clear(); names.clear(); pollScore(); }    /* a key found, a score or a new list bumps rev */
    if (rev !== st.rev || next.pos !== st.pos) dirty = true;
    if (next.playing && !st.playing && scoreCard) closeScore();     /* the next queued song has started */
    st = next;
    setButtonLED(MovePlay, st.playing ? WhiteLedBright : WhiteLedDim);
    setButtonLED(MoveRight, st.playing || queue.n ? WhiteLedDim : 0);
    setButtonLED(MoveLeft, duel ? WhiteLedBright : st.song >= 0 ? WhiteLedDim : 0);
}

function pollScore() {
    const s = getp("score");
    if (!s) return;
    const raw = s.split("|"), f = raw.map(Number);
    if (f.length < 6) return;
    if (scoreSeen !== null && f[0] !== scoreSeen && f[1] >= 0) {
        scoreCard = { score: f[1], tune: f[2], words: f[3], best: f[4], isNew: f[5] === 1, stars: f[12] || 0, level: f[6] >= 0 ? raw[7] : "",
            duel: (raw[10] || "").includes(" vs ") ? { a: f[8], b: f[9], names: raw[10].split(" vs ").map(plain) } : null };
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
    const w = (getp("singers") || "").split("\n").map(plain);
    if (w[0] !== nowWho || (w[1] || "") !== nextWho) dirty = true;
    nowWho = w[0];
    nextWho = w[1] || "";
}

function pollDuel() {
    const f = (getp("duel") || "0").split("|"), was = duel;
    duel = f[0] === "1" && f.length >= 7 ? { side: +f[1], left: +f[2], names: [plain(f[5]), plain(f[6])] } : null;
    if (duel && was && duel.side !== was.side) duelSince = tickN;
    let bar = "";
    if (duel && st.playing) {
        if (duel.left >= 0 && duel.left < 6000) bar = "Mic to " + clip(duel.names[1 - duel.side], 76) + ": " + Math.ceil(duel.left / 1000);
        else if (tickN - duelSince < 180) bar = clip(duel.names[duel.side], 90) + " sings";
    }
    if (bar !== duelBar) { duelBar = bar; dirty = true; }
}

/* a long gap: the seconds to the next line (in a duel, whose it is), so the lyrics standing still don't look stuck */
function breakText() {
    if (brk.left < 0 || !st.playing) return "";
    const n = Math.ceil(brk.left / 1000);
    if (!duel) return "Sing in " + n;
    const next = duel.left >= 0 && duel.left <= brk.left + 500 ? 1 - duel.side : duel.side;
    return next !== duel.side ? "Mic to " + clip(duel.names[next], 76) + ": " + n : clip(duel.names[next], 70) + " sings in " + n;
}

/* over the foot of the screen: the next line in a long gap, a bar running down; who takes the mic, and when */
function drawDuel() {
    const gap = showJoin || showTV ? "" : brkBar;     /* half a minute is too long over those screens */
    const t = gap || duelBar;
    if (!t || browsing || scoreCard) return;
    fill_rect(0, 53, W, 11, 1);
    print(Math.max(0, (W - text_width(t)) >> 1), 54, t, 0);
    if (gap && brk.len > 0) fill_rect(0, 63, Math.round(W * Math.min(1, brk.left / brk.len)), 1, 0);
}

/* the left arrow: the song loaded sung by two, in turns; during one, twice ends it (the scores so far go) */
function toggleDuel() {
    if (st.song < 0) { showToast("Pick a song first"); return; }
    if (duel && st.playing && tickN > endDuelUntil) {
        endDuelUntil = tickN + 150;
        showToast("End the duel?\nPress < again", 150);
        return;
    }
    endDuelUntil = 0;
    host_module_set_param("duel", duel ? "0" : "1");
    showToast(duel ? "Duel off" : "Duel: pass the mic\nevery verse", duel ? 90 : 180);
    browsing = false;
}

/* a name in letters the screen's font has */
function plain(s) {
    try { s = s.normalize("NFD"); } catch (e) { /* no Unicode tables in this build */ }
    return s.replace(/[^\x20-\x7e]/g, "").trim();
}

function pollJoin() {
    const f = (getp("join") || "|").split("|");
    if (f[0] !== joinUrl || f[1] !== joinPin) dirty = true;
    joinUrl = f[0];
    joinPin = f[1] || "";
    if (!joinUrl) showJoin = showTV = false;
}

function pollCast() {
    if (tickN < tvHold) return;                        /* just asked: the old answer may still be there */
    const l = (getp("cast") || "0|").split("\n"), bar = l[0].indexOf("|");
    const next = { state: +l[0].slice(0, bar) || 0, text: plain(l[0].slice(bar + 1)), names: l.slice(1).map(plain) };
    if (JSON.stringify(next) !== JSON.stringify(tv)) dirty = true;
    if (next.state === 2 && tv.state !== 2) tvCur = 0;
    if (next.state === 6 && tv.state !== 6) { code = [0, 0, 0, 0]; codeAt = 0; }
    if (next.state !== 6 && next.state !== 3) codeSent = false;
    tv = next;
}

function castDo(what, state) {
    host_module_set_param("cast", what);
    tv = { state, text: state === 3 ? (tv.state === 6 ? tv.text : tv.names[tvCur]) : "", names: tv.names };
    tvHold = tickN + 20;
    dirty = true;
}

/* a jog click on the join screen, or on the TV screen it opens */
function tvClick() {
    if (!showTV) { showTV = true; dirty = true; if (tv.state === 3 || tv.state === 4 || tv.state === 6) return; castDo("find", 1); }
    else if (tv.state === 3 || tv.state === 4) castDo("stop", 0);
    else if (tv.state === 6) {
        if (++codeAt === 4) { codeSent = true; castDo("code:" + code.join(""), 3); }
        dirty = true;
    } else if (tv.state === 2 && tvCur < tv.names.length) castDo("start:" + tvCur, 3);
    else if (tv.state !== 1) castDo("find", 1);
}

function tvBack() {
    if (tv.state !== 6) showTV = false;
    else if (codeAt > 0) codeAt--;
    else castDo("stop", 0);
}

/* Menu: lyrics, the song's info, and the join screen while there is one. With no song there are no lyrics to see. */
function nextScreen() {
    showTV = false;
    if (showJoin) { showJoin = false; showLyrics = true; }
    else if (joinUrl && (!showLyrics || st.song < 0)) showJoin = true;
    else showLyrics = !showLyrics;
    browsing = false;
    dirty = true;
}

/* put the kept settings back (the DSP's "state" restore does the work), once, as the module opens */
function restoreKnobs() {
    if (typeof host_read_file !== "function") return;
    try {
        const raw = host_read_file(KNOBS_FILE);
        if (!raw) return;
        const o = JSON.parse(raw), keep = {};
        for (const k of KNOBS_KEEP) if (typeof o[k] === "string" && o[k].length < 40) keep[k] = o[k];
        if (Object.keys(keep).length) setp("state", JSON.stringify(keep));
    } catch (err) { /* a broken file: start as usual */ }
}

/* write them when they change and have held still for two reads (about 2 s): a few writes in a session, none for the same settings */
let knobsSeen = null, knobsSaved = null, knobsStable = 0;
function saveKnobs(o) {
    if (typeof host_write_file !== "function") return;
    const keep = {};
    for (const k of KNOBS_KEEP) if (o[k] !== undefined) keep[k] = String(o[k]);
    const j = JSON.stringify(keep);
    if (knobsSaved === null) { knobsSaved = knobsSeen = j; return; }     /* the first read is what we start with, not a change */
    if (j !== knobsSeen) { knobsSeen = j; knobsStable = 0; return; }
    if (j !== knobsSaved && ++knobsStable >= 2) {
        host_write_file(KNOBS_FILE, j);
        knobsSaved = j;
    }
}

function pollState() {
    if (tickN - lastEdit < 45) return;       /* a knob was turned in the last ~0.75 s */
    const s = getp("state");
    if (!s) return;
    try {
        const o = JSON.parse(s);
        saveKnobs(o);
        for (const e of ENC) if (o[e.key] !== undefined) vals[e.key] = e.kind === "enum" ? o[e.key] : parseInt(o[e.key], 10);
        if (o.preset !== undefined) vals.preset = o.preset;
        if (o.vocut !== undefined) vals.vocut = parseInt(o.vocut, 10);
        if (o.vocutMono !== undefined) vocutMono = o.vocutMono === "1";
        if (o.vocutMel !== undefined) vocutMel = o.vocutMel === "1";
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

/* what the sound comes out of, twice a second: when it changes, the DSP listens for loudspeakers afresh. Steady for
 * 2 s first (the reading can jump), then told again now and then: writes can be dropped, and a repeat does nothing. */
function pollJack() {
    if (typeof host_speaker_active !== "function") return;
    const own = !!host_speaker_active();
    if (own !== ownSpeaker) { ownSpeaker = own; ownTicks = 0; return; }
    if (++ownTicks >= 4 && ownTicks % 20 === 4) host_module_set_param("jack", own ? "1" : "0");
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
    if (f.length > 12) {
        const why = +f[12];
        if (why !== spkWhy) {
            if (why > 0) speakerOn = true;
            if (why > 0 && spkWhy >= 0 && SPK_WHY[why]) showToast("Speaker mode on\n" + SPK_WHY[why] + "\nShift+Back: off", 150);
            spkWhy = why;
            dirty = true;
        }
    }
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
    brk = f.length > 14 ? { left: +f[13], len: +f[14] } : { left: -1, len: -1 };
    const bt = breakText();
    if (bt !== brkBar || (bt && tickN % 8 === 0)) { brkBar = bt; dirty = true; }    /* and the bar, now and then */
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
        showOverlay(ENC.length);                      /* not a knob: PRESET_SHOWN */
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
    resetArm.delete(i);
    if (shift && i === ENC.length - 1) {              /* Shift + Mix: the vocal cut */
        lastEdit = tickN;
        showOverlay(VOCUT_IDX);
        vals.vocut = Math.max(0, Math.min(100, vals.vocut + (Math.abs(d) > 1 ? d * 2 : d)));
        setp("vocut", vals.vocut);
        return;
    }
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
    if (showTV && !browsing && tv.state === 6) {
        code[codeAt] = ((code[codeAt] + d) % 10 + 10) % 10;
        dirty = true;
        return;
    }
    if (showTV && !browsing) {
        tvCur = Math.max(0, Math.min(tv.names.length, tvCur + d));    /* the last line: look again */
        dirty = true;
        return;
    }
    if (!browsing) { browsing = true; cursor = st.song >= 0 ? st.song : cursor; }
    if (st.count > 0 && shift) {                             /* by the letter */
        const to = parseInt(getp("jump:" + (d < 0 ? "-" : "") + cursor), 10);
        if (to >= 0) cursor = to;
    } else if (st.count > 0) cursor = Math.max(0, Math.min(st.count - 1, cursor + d));
    dirty = true;
}

/* the right arrow: the next singer. A song being sung needs a second press, so a knock doesn't end it. */
function skipSong() {
    if (!queue.n && !st.playing) { showToast("Nobody is waiting"); return; }
    if (st.playing && tickN > skipUntil) {
        skipUntil = tickN + 150;
        const who = nextWho || (queue.n ? splitName(queue.name)[1] : "");
        showToast((queue.n ? "Skip to " + clip(who, 60) + "?" : "Stop? Nobody's next") + "\nPress > again", 150);
        return;
    }
    skipUntil = 0;
    toast = "";
    if (queue.n) host_module_set_param("queue_next", "1");
    else host_module_set_param("transport", "stop");
    browsing = false;
    dirty = true;
}

function jogClick() {
    if (prompt || (shift && (clash || ours))) { toggleMute(); return; }
    if (showJoin && !browsing) { tvClick(); return; }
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
        if (d1 === MoveShift) { shift = d2 > 63; if (showJoin) dirty = true; return; }
        if (d1 >= MoveKnob1 && d1 < MoveKnob1 + 8) { turnEncoder(d1 - MoveKnob1, d2 < 64 ? d2 : d2 - 128); return; }
        if (d1 === MoveMainKnob) { if (scoreCard) closeScore(); else jogTurn(d2 < 64 ? d2 : d2 - 128); return; }
        if (d2 < 64) return;                               /* buttons: act on press only */
        if (scoreCard) {                                   /* the score card goes; Play still plays */
            closeScore();
            if (d1 !== MovePlay && d1 !== MoveRight) return;
        }
        if (d1 === MoveMainButton) jogClick();
        else if (d1 === MoveRight) skipSong();
        else if (d1 === MoveLeft) toggleDuel();
        else if (d1 === MovePlay) host_module_set_param("transport", shift ? "stop" : "toggle");
        else if (d1 === MoveBack && shift) {
            speakerOn = !speakerOn;
            setp("speaker", speakerOn ? "1" : "0");
            lastEdit = tickN;
            showToast(speakerOn ? "Speaker mode on" : "Speaker mode off");
        }
        else if (d1 === MoveBack) { if (prompt) dismissPrompt(); else if (!browsing) tvBack(); browsing = false; overlay = -1; dirty = true; }
        else if (d1 === MoveMenu) {
            if (shift) host_module_set_param("rescan", "1");
            else if (browsing && st.count > 0) { bigTitle = !bigTitle; dirty = true; }
            else nextScreen();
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
            if (shift) resetArm.add(i);
            showOverlay(i);
        } else {
            touched.delete(i);
            if (resetArm.delete(i)) { host_module_set_param("reset", ENC[i].key); lastEdit = tickN - 40; }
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

/* text too long for w: waits a moment, moves along a character every 6 ticks to its end, waits, and starts again */
function roll(text, w, t) {
    if (text_width(text) <= w) return text;
    let over = 1;
    while (over < text.length - 1 && text_width(text.slice(over)) > w) over++;
    const k = Math.floor(t / 6) % (over + 16), from = Math.max(0, Math.min(over, k - 8));
    let s = text.slice(from);
    while (s.length > 1 && text_width(s) > w) s = s.slice(0, -1);
    return s;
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
    else line = st.playing ? (nowWho ? clip("> " + nowWho, W - 22) : "> Playing") : "|| Paused";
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
    /* only with an artist and a title after it: "UB40 - Kingston Town" is no disc code (as kar_sort_name in library.c) */
    n = n.replace(/^[A-Z]{2,}[A-Z0-9]*[-_. ]?\d+[A-Z0-9]*\s*-\s+(?=.* - )/, "");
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
    if (!st.count) { drawTopBar(); print(0, 12, "Songs 0/0", 1); return; }
    if (bigTitle && drawBigSong()) return;
    if (cursor !== curWas) { curWas = cursor; curAt = tickN; }
    const key = keyAt(cursor), pos = (key ? key + "  " : "") + (cursor + 1) + "/" + st.count;
    print(1, 1, "Songs", 1);
    print(W - text_width(pos) - 1, 1, pos, 1);
    fill_rect(0, 10, W, 1, 1);
    const rows = 5, top = Math.max(0, Math.min(cursor - 2, st.count - rows)), wide = W - 6;
    if (st.count > rows) {                                   /* where in the list this is */
        const h = Math.max(4, Math.round(51 * rows / st.count));
        fill_rect(W - 2, 12 + Math.round((51 - h) * top / (st.count - rows)), 2, h, 1);
    }
    for (let r = 0; r < rows; r++) {
        const i = top + r;
        if (i >= st.count) break;
        const y = 13 + r * 10, nm = (i === st.song ? "* " : "") + splitName(songAt(i)).filter(Boolean).join(" - ");
        if (i === cursor) { fill_rect(0, y - 1, W - 3, 10, 1); print(2, y, roll(nm, wide, tickN - curAt), 0); }
        else print(2, y, clip(nm, wide), 1);
    }
}

const PRESET_SHOWN = { key: "preset", label: "Vocal preset", kind: "enum", options: PRESETS };
function drawOverlay() {
    const e = overlay === VOCUT_IDX ? VOCUT : ENC[overlay] || PRESET_SHOWN;
    const v = vals[e.key];
    fill_rect(4, 13, W - 8, 46, 0);
    draw_rect(4, 13, W - 8, 46, 1);
    let label = e.label;
    if (e.key === "mix" && blendOn) {
      label = "Mix  auto " + (blendDb >= 0 ? "+" : "") + Math.round(blendDb) + " dB";
      if (blendCut <= -0.5) label += "  trk " + Math.round(blendCut);
    }
    if (e.key === "echo" && echoSync && songBpm) label = "Echo  in time " + songBpm;
    if (e.key === "vocut" && vocutMel) label = "Melody cut";
    print(10, 17, clip(label, W - 20), 1);
    const txt = e.key === "vocut" && v && vocutMono ? "Mono song: can't" : e.fmt ? e.fmt(v) : e.kind === "pct" ? v + "%" : String(v);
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

/* a star, 11 x 11: full, or just its middle dot */
const STAR = [0x020, 0x020, 0x070, 0x070, 0x7ff, 0x3fe, 0x1fc, 0x0f8, 0x1dc, 0x18c, 0x306];
function drawStar(x, y, on) {
    if (!on) { fill_rect(x + 4, y + 5, 3, 3, 1); return; }
    STAR.forEach((row, j) => {
        for (let i = 0; i < 11; i++) {
            if (!(row >> (10 - i) & 1)) continue;
            let n = 1;
            while (i + n < 11 && row >> (10 - i - n) & 1) n++;
            fill_rect(x + i, y + j, n, 1, 1);
            i += n;
        }
    });
}

function drawScore() {
    const c = scoreCard, d = c.duel;
    const mid = t => Math.max(0, (W - text_width(t)) >> 1);
    const head = !d ? scoreWord(c.score) : d.a === d.b ? "A draw!" : clip(d.names[d.a > d.b ? 0 : 1], 90) + " wins!";
    print(mid(head), 1, head, 1);
    const num = String(c.score), big = useFont(BIG[0]);
    const x = Math.max(0, (W - text_width(num) - 69) >> 1), at = x + text_width(num) + 10;     /* the number, then five stars of 12 */
    print(x, big ? 13 : 20, num, 1);
    if (big) useFont(0);
    for (let i = 0; i < 5; i++) drawStar(at + 12 * i, 18, i < c.stars);
    const parts = (c.level ? c.level + "  " : "") + "Tune " + c.tune + "%" + (c.words >= 0 && !c.level ? "  Words " + c.words + "%" : "");
    if (d) {
        const pts = n => n >= 0 ? " " + n : " -";
        d.names.forEach((who, i) => { const t = clip(who, 100) + pts(i ? d.b : d.a); print(mid(t), 38 + 13 * i, t, 1); });
        return;
    }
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
    if (showJoin && !showTV && !scoreCard) {       /* clear of the QR code */
        fill_rect(66, 53, W - 66, 11, 1);
        print(68, 55, "Next in " + queue.secs, 0);
        return;
    }
    fill_rect(0, 53, W, 11, 1);
    print(2, 55, clip((nextWho ? queue.secs + "s: " + nextWho + " - " : "Next in " + queue.secs + "s: ") + splitName(queue.name)[1], W - 4), 0);
}

/* ------------------------------------------------------------------ the join screen */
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

let qrFor = null, qrIs = null;
function drawJoin() {
    const url = joinUrl + (shift ? "/host" : "");     /* 32 letters at most: just fits */
    if (qrFor !== url) { qrFor = url; qrIs = qrCode(url); }
    fill_rect(0, 0, 64, 64, 1);                          /* dark on light, with light all round, as scanners want it */
    if (qrIs) qrIs.forEach((row, y) => {
        for (let x = 0; x < row.length;) {
            let w = 0;
            while (row[x + w] === 1) w++;
            if (w) fill_rect(7 + 2 * x, 7 + 2 * y, 2 * w, 2, 0);
            x += w || 1;
        }
    });
    const X = 68;
    if (shift) {
        print(X, 2, "Host PIN", 1);
        print(X, 14, joinPin, 1);
        print(X, 30, "Scan,", 1);
        print(X, 40, "or add", 1);
        print(X, 50, "/host", 1);
        return;
    }
    print(X, 2, "Join the", 1);
    print(X, 12, "queue:", 1);
    /* the address on as many lines as it needs, broken after a dot or before the port */
    let line = "", y = 26;
    for (const part of joinUrl.replace("http://", "").match(/[^.:]+\.?|:\d+/g) || []) {
        if (line && text_width(line + part) > W - X) { print(X, y, line, 1); y += 10; line = ""; }
        line += part;
    }
    print(X, y, line, 1);
    print(X, 55, tv.state === 4 ? "TV is on" : tv.state === 6 ? "Click: code" : "Click: TV", 1);
}

/* text on as many lines as it needs, from y down */
function printLines(text, y) {
    let line = "";
    for (const w of text.split(" ")) {
        if (line && text_width(line + " " + w) > W) { print(0, y, line, 1); y += 10; line = ""; }
        line += (line ? " " : "") + w;
    }
    print(0, y, clip(line, W), 1);
}

function drawTV() {
    print(0, 0, "Lyrics on a TV", 1);
    fill_rect(0, 9, W, 1, 1);
    if (tv.state === 1) print(0, 14, "Looking for TVs...", 1);
    else if (tv.state === 2 && tv.names.length) {
        const list = tv.names.concat("Look again"), top = Math.max(0, Math.min(tvCur - 1, list.length - 4));
        list.slice(top, top + 4).forEach((t, i) => {
            const on = top + i === tvCur;
            if (on) fill_rect(0, 12 + 10 * i, W, 10, 1);
            print(2, 13 + 10 * i, clip(t, W - 4), on ? 0 : 1);
        });
    } else if (tv.state === 6) {
        print(0, 13, codeSent ? "Wrong. Its new code:" : "The code on the TV:", 1);
        code.forEach((n, i) => {
            const x = 22 + 22 * i, on = i === codeAt;
            if (on) fill_rect(x, 25, 16, 16, 1); else draw_rect(x, 25, 16, 16, 1);
            print(x + 5, 29, i > codeAt ? "-" : String(n), on ? 0 : 1);
        });
        print(0, 45, "Turn, click: next", 1);
        print(0, 55, codeAt ? "Back: one back" : "Back: stop", 1);
    } else if (tv.state === 3 || tv.state === 4) {
        print(0, 14, tv.state === 3 ? "Starting on" : "Now on", 1);
        print(0, 24, clip(tv.text || "the TV", W), 1);
        print(0, 40, tv.state === 3 ? "Click: cancel" : "Click: stop", 1);
    } else {
        printLines(tv.state === 5 ? tv.text : tv.state === 2 ? "None found. Is it on, on the same Wi-Fi?" : "Not casting", 14);
        print(0, 42, "Click: look for TVs", 1);
    }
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
    else if (showTV && !browsing) drawTV();
    else if (showJoin && !browsing) drawJoin();
    else if (!browsing && showLyrics && st.song >= 0 && (lyrInk || (st.playing && !st.loading && !st.buffering))) drawLyrics();   /* full screen; blank between pages, as on a disc (not the title bar) */
    else if (browsing) drawBrowser();             /* the top bar only if the big view can't draw */
    else {
        drawTopBar();
        drawHud();
    }
    drawNext();
    drawDuel();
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
    restoreKnobs();
    knobsSeen = knobsSaved = null;
    knobsStable = 0;
};

globalThis.onUnload = function () { if (ours) unmuteOurs(); };

globalThis.onResume = function () { dirty = true; st.rev = -1; padSent.fill(-1); };

globalThis.tick = function () {
    tickN++;
    marquee++;
    flush();
    if (tickN % 6 === 1) pollStatus();
    if (tickN % 20 === 7) pollQueue();
    if (tickN % 60 === 33) pollJoin();
    if (tickN % 12 === 4) pollDuel();
    if (showJoin && tickN % (showTV ? 12 : 60) === 5) pollCast();
    if (tickN % 120 === 9) scanSlots();           /* slot reads are slow round trips: every few seconds */
    if (tickN % 60 === 3) pollState();
    if (tickN % 30 === 17) pollJack();
    if (tickN % 3 === 2 && (st.song >= 0 || lyrInk)) pollLyrics();
    if (!browsing && tickN % 2 === 0) pollPads();
    if (scoreCard && tickN - scoreAt > SCORE_TICKS) closeScore();
    if (tickN % 2 === 0) { if (browsing) padsSongs(); else if (scoreCard) padsScore(); else padsPlaying(); }
    sendPads();
    if (overlay >= 0 && touched.size === 0 && tickN > overlayUntil) { overlay = -1; dirty = true; }
    if (toast && tickN > toastUntil) { toast = ""; dirty = true; }
    if (songName && tickN % 8 === 0) dirty = true;           /* marquee */
    if (browsing && !bigTitle && tickN % 6 === 0) dirty = true;
    if (scoreCard && queue.secs >= 0 && tickN % 120 === 0) dirty = true;
    if (dirty) { draw(); dirty = false; }
};
