// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// The guests' page (/) and the host's (/host): the same one, with more on it once signed in.
"use strict";
(function () {
var $ = function (id) { return document.getElementById(id); };
var SHOW = 200;                                       // songs drawn at once: search for the rest
var hostPage = location.pathname === "/host";
var st = null, songs = [], songsRev = -1, es = null, picked = null, toastTimer = null;
var head = new Playhead();

function el(tag, cls, text) {
  var e = document.createElement(tag);
  if (cls) e.className = cls;
  if (text !== undefined) e.textContent = text;
  return e;
}
function button(text, label, on, cls) {
  var b = el("button", cls, text);
  b.type = "button";
  if (label) b.setAttribute("aria-label", label);
  b.addEventListener("click", on);
  return b;
}
function toast(text) {
  $("toast").textContent = text;
  $("toast").hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(function () { $("toast").hidden = true; }, 3500);
}
function mmss(ms) { var s = Math.max(0, Math.floor(ms / 1000)); return Math.floor(s / 60) + ":" + String(s % 60).padStart(2, "0"); }

function call(method, path, body) {
  var o = { method: method };
  if (method === "POST") { o.headers = { "Content-Type": "application/json" }; o.body = JSON.stringify(body || {}); }
  return fetch(path, o).then(function (r) {
    return r.json().then(function (j) { if (!r.ok) throw new Error(j.error || "It didn't work"); return j; });
  });
}
// act tells the Move something, and says so if it can't
function act(method, path, body, done) {
  return call(method, path, body).then(function (j) { if (done) toast(done); return j; },
    function (e) { toast(e instanceof TypeError ? "Can't reach the Move" : e.message); });
}
function control(action) { return act("POST", "/api/control", { action: action }); }

// ---------------------------------------------------------------- songs
function loadSongs() {
  fetch("/api/songs").then(function (r) { return r.json(); }).then(function (l) {
    songs = l.map(function (x) { return { id: x[0], name: x[1], low: fold(x[1]) }; });
    drawSongs();
  }).catch(function () { songsRev = -1; });
}
// "Beyonce" finds "Beyoncé"
function fold(s) { return s.normalize("NFD").replace(/[\u0300-\u036f]/g, "").toLowerCase(); }
function matches(q) {
  var words = fold(q).split(/\s+/).filter(Boolean);
  return songs.filter(function (s) { return words.every(function (w) { return s.low.indexOf(w) >= 0; }); });
}
function drawSongs() {
  var ul = $("songs"), hits = matches($("search").value);
  ul.textContent = "";
  hits.slice(0, SHOW).forEach(function (s) {
    var li = el("li"), p = songParts(s.name), b = button(p.title, "", function () { pick(s); });
    if (p.artist) b.appendChild(el("small", "", p.artist));
    li.appendChild(b);
    ul.appendChild(li);
  });
  $("s_count").textContent = !songs.length ? (st && st.connected ? "No songs on the Move yet." : "")
    : !hits.length ? "No song matches. Try fewer letters."
    : hits.length > SHOW ? hits.length + " songs. Showing " + SHOW + ": search for the rest." : hits.length + (hits.length === 1 ? " song" : " songs");
}
function pick(s) {
  picked = s;
  var p = songParts(s.name);
  $("a_song").textContent = p.title;
  if (p.artist) $("a_song").appendChild(el("small", "", p.artist));
  $("a_rival").value = "";
  try { $("a_who").value = hostPage ? "" : localStorage.getItem("singer") || ""; } catch (e) { /* private browsing */ }
  $("add").showModal();
  if (!$("a_who").value) $("a_who").focus();
}
$("add").addEventListener("submit", function (e) {
  e.preventDefault();
  var who = $("a_who").value.trim();
  if (!who) { $("a_who").focus(); return; }
  if (!hostPage) try { localStorage.setItem("singer", who); } catch (x) { /* private browsing */ }
  $("add").close();
  act("POST", "/api/queue", { song: picked.id, singer: who, rival: $("a_rival").value.trim() }, "Added: " + songParts(picked.name).title);
});
$("a_cancel").addEventListener("click", function () { $("add").close(); });
$("search").addEventListener("input", drawSongs);

// ---------------------------------------------------------------- the queue
function drawQueue() {
  var ol = $("queue"), q = st.queue;
  ol.textContent = "";
  q.forEach(function (x, i) {
    var li = el("li", x.mine ? "mine" : ""), d = el("div", "what");
    var p = songParts(x.name);
    d.append(el("b", "", x.who || "Anyone"), el("span", "", p.title));
    if (p.artist) d.appendChild(el("small", "", p.artist));
    if (x.art) { var im = el("img"); im.alt = ""; im.src = artOf(x.song); li.appendChild(im); }
    li.appendChild(d);
    if (st.host) {
      var up = button("\u2191", "Move " + x.name + " up", function () { act("POST", "/api/queue/" + x.id + "/move", { to: i - 1 }); });
      var down = button("\u2193", "Move " + x.name + " down", function () { act("POST", "/api/queue/" + x.id + "/move", { to: i + 1 }); });
      up.disabled = i === 0;
      down.disabled = i === q.length - 1;
      li.append(up, down);
    }
    if (st.host || x.mine) li.appendChild(button("\u2715", "Take " + x.name + " off the queue", function () { act("DELETE", "/api/queue/" + x.id); }));
    ol.appendChild(li);
  });
  $("q_n").textContent = q.length ? String(q.length) : "";
  $("q_empty").hidden = q.length > 0;
  $("q_clear").hidden = !(st.host && q.length);
}
$("q_clear").addEventListener("click", function () { if (confirm("Take every song off the queue?")) control("clear"); });

// ---------------------------------------------------------------- now playing
// a song's picture (art.go); the revision makes a picture that came later show
function artOf(song) { return "/api/art/" + song + "?r=" + st.art_rev; }
function drawNow() {
  var n = st.now, on = st.connected && n.name, sc = st.score;
  var duel = sc && sc.id && duelOf(sc.who);
  var scored = duel ? duel[0] + " " + duelPts(sc.a) + ", " + duel[1] + " " + duelPts(sc.b) : sc && sc.id && sc.score >= 0 ? "Scored " + sc.score + (sc.stars ? " (" + sc.stars + (sc.stars > 1 ? " stars)" : " star)") : "") + (sc["new"] ? ", a new best" : "") : "Finished";
  $("n_label").textContent = !on ? "Nothing playing" : n.loading ? "Loading" : n.ended ? scored : n.playing ? "Now playing" : "Paused";
  var parts = songParts(on ? n.name : "");
  $("n_artist").textContent = parts.artist;
  $("n_title").textContent = on ? parts.title : st.queue.length ? (st.host ? "Press Play to start" : "Waiting for the host to press Play") : "Pick the first song";
  fitLine($("n_title"), 0.62);
  $("n_who").textContent = on ? n.who : "";
  var art = on && n.art ? artOf(n.song) : "", img = $("n_art");
  if (img.getAttribute("src") !== art) { if (art) img.src = art; else img.removeAttribute("src"); }
  img.hidden = !art;
  $("now").classList.toggle("art", !!art);
  $("n_bar").hidden = !on;
  $("q_wait").textContent = st.connected && n.next_in >= 0 && st.queue.length ? "Next song in " + n.next_in + " s" : "";
  $("h_play").textContent = n.playing ? "Pause" : "Play";
  drawTime();
}
function drawTime() {
  if (!st) return;
  var d = st.now.dur_ms, p = Math.min(d, head.now(performance.now()));
  if (!st.connected || !st.now.name || !d) { $("n_time").textContent = ""; return; }
  $("n_time").textContent = mmss(p) + " / " + mmss(d);
  $("n_bar").firstElementChild.style.width = (100 * p / d).toFixed(1) + "%";
}
setInterval(drawTime, 250);

// ---------------------------------------------------------------- controls
var HOLD = 900, EVERY = 80;                           // ms: how long a moved control ignores the Move's echo; between sends
function signed(v, unit) { return (v > 0 ? "+" : "") + v + unit; }
var CONTROLS = [
  { key: "preset", kind: "pads", label: "Voice" },
  { key: "mix", label: "Balance", min: 0, max: 100, text: function (v) { return v === 50 ? "Both full" : v < 50 ? "Mic " + v * 2 + "%" : "Track " + (100 - v) * 2 + "%"; } },
  { key: "vocut", label: "Vocal cut", hint: "the song's own singer turned down", min: 0, max: 100, text: function (v) { return v ? "Cut " + v + "%" : "Off"; } },
  { key: "key", label: "Song key", min: -6, max: 6, text: function (v) { return v ? signed(v, " st") : "Original"; } },
  { key: "echo", label: "Echo", min: 0, max: 100 },
  { key: "reverb", label: "Reverb", min: 0, max: 100 },
  { key: "polish", label: "Polish", min: 0, max: 100 },
  { key: "tune", label: "Pitch tune", min: 0, max: 100 },
  { key: "formant", label: "Formant", min: -100, max: 100, text: function (v) { return v ? signed(v, "%") : "Natural"; } },
  { key: "harmony", kind: "pads", label: "Harmony" },
  { key: "level", kind: "pads", label: "Note scoring (songs with the tune in the file)", names: ["Easy", "Medium", "Hard"] },
  { key: "blend", kind: "switch", label: "Auto blend" },
  { key: "autokey", kind: "switch", label: "Auto key" },
  { key: "echosync", kind: "switch", label: "Echo in time" },
  { key: "mic_gain", label: "Mic gain", min: -12, max: 24, host: true, text: function (v) { return signed(v, " dB"); } },
  { key: "mic_mute", kind: "switch", label: "Mute mic", host: true },
  { key: "speaker", kind: "switch", label: "Speaker mode", host: true }
];
var held = {}, wait = {}, sendTimer = null, lastSend = 0, built = "";
function sendNow() {
  var w = wait;
  wait = {};
  sendTimer = null;
  lastSend = Date.now();
  for (var k in w) act("POST", "/api/param", { key: k, val: w[k] });
}
// a dragged slider sends its latest value every EVERY ms, and always the last
function param(key, val) {
  wait[key] = String(val);
  held[key] = Date.now() + HOLD;
  if (!sendTimer) sendTimer = setTimeout(sendNow, Math.max(0, EVERY - (Date.now() - lastSend)));
}
function buildControls() {
  var want = (st.host ? "h" : "g") + st.presets + st.harmonies;
  if (want === built) return;
  built = want;
  var box = $("controls");
  box.textContent = "";
  var grid = null;
  CONTROLS.forEach(function (c) {
    if (c.host && !st.host) return;
    var d = el("div", "c_" + (c.kind || "knob"));
    if (c.kind === "pads") {
      d.appendChild(el("h3", "", c.label));
      var g = el("div", "pads " + c.key);
      c.btn = (c.names || (c.key === "preset" ? st.presets : st.harmonies) || []).map(function (name) {
        var b = button(name, "", function () { param(c.key, name); c.set(name); });
        g.appendChild(b);
        return b;
      });
      c.set = function (v) { c.btn.forEach(function (b) { var on = b.textContent === v; b.className = on ? "on" : ""; b.setAttribute("aria-pressed", String(on)); }); };
      d.appendChild(g);
    } else if (c.kind === "switch") {
      var l = el("label", "switch"), i = el("input");
      i.type = "checkbox";
      i.addEventListener("change", function () { param(c.key, i.checked ? 1 : 0); });
      l.append(i, " " + c.label);
      d.appendChild(l);
      c.set = function (v) { i.checked = Number(v) === 1; };
    } else {
      knob(c, d);
      if (!grid) { grid = el("div", "c_knobs"); box.appendChild(grid); }       // every knob in one grid, where the first stands
      grid.appendChild(d);
      return;
    }
    box.appendChild(d);
  });
}
// A knob, not a slider: a tap does nothing, so a thumb that lands on one while scrolling can't push it to full.
// Dragging up or down turns it (relative to where it was), KNOB_PX of travel for the whole range.
var KNOB_PX = 220;
function knob(c, d) {
  var span = c.max - c.min, at = 0, now = c.min, y0 = 0, on = false;
  var k = el("div", "knob" + (c.key === "echo" || c.key === "reverb" || c.key === "polish" || c.key === "tune" || c.key === "formant" ? "" : " cool"));
  k.tabIndex = 0;
  k.setAttribute("role", "slider");
  k.setAttribute("aria-label", c.label + (c.hint ? ": " + c.hint : ""));
  k.innerHTML = '<svg viewBox="0 0 64 64"><path class="trk" d="M12.2 51.8A28 28 0 1 1 51.8 51.8"/>' +
    '<path class="val" pathLength="100" d="M12.2 51.8A28 28 0 1 1 51.8 51.8"/><circle class="cap" cx="32" cy="32" r="21"/>' +
    '<line class="ptr" x1="32" y1="14" x2="32" y2="22"/></svg>';
  var arc = k.querySelector(".val"), ptr = k.querySelector(".ptr");
  var lab = c.lab = el("div", "label", c.label), out = el("output");
  var show = function (v) {
    var f = (v - c.min) / span;
    now = v;
    arc.setAttribute("stroke-dasharray", (f * 100).toFixed(1) + " 100");
    ptr.setAttribute("transform", "rotate(" + (-135 + f * 270).toFixed(1) + " 32 32)");
    out.textContent = c.text ? c.text(v) : v + "%";
    k.setAttribute("aria-valuemin", c.min);
    k.setAttribute("aria-valuemax", c.max);
    k.setAttribute("aria-valuenow", v);
    k.setAttribute("aria-valuetext", out.textContent);
  };
  var turn = function (v) {
    v = Math.max(c.min, Math.min(c.max, Math.round(v)));
    held[c.key] = Date.now() + HOLD;
    if (v !== now) { show(v); param(c.key, v); }
  };
  var locked = function () { return $("controls").disabled; };
  k.addEventListener("pointerdown", function (e) {
    if (locked()) return;
    e.preventDefault();
    if (k.setPointerCapture) k.setPointerCapture(e.pointerId);
    on = true; y0 = e.clientY; at = now;
  });
  k.addEventListener("pointermove", function (e) {
    if (!on) return;
    at = Math.max(c.min, Math.min(c.max, at + (y0 - e.clientY) * span / KNOB_PX));     // kept unrounded: slow drags add up
    y0 = e.clientY;
    turn(at);
  });
  ["pointerup", "pointercancel"].forEach(function (t) { k.addEventListener(t, function () { on = false; }); });
  k.addEventListener("keydown", function (e) {
    var s = { ArrowUp: 1, ArrowRight: 1, ArrowDown: -1, ArrowLeft: -1, PageUp: 10, PageDown: -10, Home: -span, End: span }[e.key];
    if (!s || locked()) return;
    e.preventDefault();
    turn(now + s);
  });
  c.set = function (v) { show(Number(v)); };
  d.append(k, lab, out);
  show(c.min);
}
function drawControls() {
  buildControls();
  $("controls").disabled = !(st.connected && (st.host || !st.lock));
  $("c_locked").hidden = st.host || !st.lock;
  if (!st.params) return;
  CONTROLS.forEach(function (c) {
    if (!c.set || (c.host && !st.host) || Date.now() < (held[c.key] || 0)) return;
    if (st.params[c.key] !== undefined) c.set(st.params[c.key]);
    if (c.key === "vocut" && c.lab) c.lab.textContent = Number(st.params.vocut_mel) === 1 ? "Melody cut" : c.label;
  });
}

// ---------------------------------------------------------------- host
$("h_play").addEventListener("click", function () { control(st && st.now.playing ? "pause" : "play"); });
$("h_skip").addEventListener("click", function () { control("skip"); });
$("h_restart").addEventListener("click", function () { control("restart"); });
$("h_stop").addEventListener("click", function () { control("stop"); });
$("h_rescan").addEventListener("click", function () { act("POST", "/api/rescan", {}, "Looking for new songs"); lyricsLook(); });

// ---------------------------------------------------------------- looked up online for the songs that lack them
// (lyrics.go: words from lrclib.net; art.go: pictures from the iTunes search). The host presses; the names go out then.
function finder(name, path, say) {
  var timer = null, btn = $("h_" + name), out = $("h_" + name + "_s");
  function show(v) {
    btn.hidden = !v.running && !(v.bare > 0);
    btn.disabled = v.running;
    if (v.bare > 0) btn.textContent = say.button + " (" + v.bare + (v.bare === 1 ? " song has" : " songs have") + " none)";
    var t = "";
    if (v.running) t = say.going + ": " + v.done + " of " + v.total + ", found " + v.found.length + "\u2026";
    else if (v.total) {
      t = say.found + " " + v.found.length + " of " + v.total + (v.total === 1 ? " song" : " songs") + (v.found.length ? say.after : ".");
      if (v.missed.length) t += " None for: " + v.missed.slice(0, 8).join(", ") + (v.missed.length > 8 ? " and " + (v.missed.length - 8) + " more" : "") + ".";
      if (v.error) t += " (" + v.error + ")";
    } else if (v.bare > 0) t = say.what;
    out.textContent = t;
    out.hidden = !t;
    clearTimeout(timer);
    if (v.running) timer = setTimeout(look, 1500);
  }
  function look() { call("GET", path).then(show, function () {}); }
  btn.addEventListener("click", function () { act("POST", path, {}).then(function (v) { if (v) show(v); }); });
  return look;
}
var lyricsLook = finder("lyrics", "/api/lyrics/find", {
  button: "Find lyrics online", going: "Looking on lrclib.net", found: "Found words for", after: ": they're in the list now.",
  what: "Songs with no .cdg or .lrc beside them aren't in the list. This looks their names up on lrclib.net, a free lyrics site, and saves the timed words beside them." });
var artLook = finder("art", "/api/art/find", {
  button: "Find artwork online", going: "Looking on iTunes, a song every 3 s", found: "Found pictures for", after: ".",
  what: "Pictures come from the songs' own files when they have one. This looks the rest up by name in the iTunes search (Apple), a song every 3 seconds." });
$("h_bg").addEventListener("change", function () { act("POST", "/api/bg", { mode: $("h_bg").value }); });
$("h_lock").addEventListener("change", function () { act("POST", "/api/lock", { on: $("h_lock").checked }); });
// the lyrics on a TV: find the Chromecasts and Apple TVs, pick one; the same button stops it again
var castTo = "";
function findTVs() {
  askCode(false);
  $("v_say").textContent = "Looking for TVs\u2026";
  $("v_tvs").textContent = "";
  $("v_again").disabled = true;
  call("GET", "/api/cast/devices").then(function (j) {
    $("v_say").textContent = j.devices.length ? "Pick a TV:" : "No Chromecast, Google TV or Apple TV found. Check that it's switched on, and on the same Wi-Fi as the Move.";
    j.devices.forEach(function (d) {
      var li = el("li"), b = button(d.name, "", function () { $("cast").close(); startCast(d); });
      var what = d.kind === "airplay" ? (d.model || "AirPlay") + " \u00b7 experimental" : d.model;
      if (what && what !== d.name) b.appendChild(el("span", "", what));
      li.appendChild(b);
      $("v_tvs").appendChild(li);
    });
  }, function (e) { $("v_say").textContent = e instanceof TypeError ? "Can't reach the Move" : e.message; })
    .then(function () { $("v_again").disabled = false; });
}
function startCast(d) { castTo = d.name; act("POST", "/api/cast/start", { device: d.id }).then(castStep); }
// an Apple TV shows a code the first time: the reply says so, and again when it was the wrong one
function castStep(j, again) {
  if (!j) { if ($("cast").open) $("cast").close(); return; }
  if (!j.code) { if ($("cast").open) $("cast").close(); toast("The lyrics are on " + castTo); return; }
  askCode(true, again === true);
}
function askCode(on, again) {
  $("v_code").hidden = !on;
  $("v_tvs").hidden = $("v_again").hidden = on;
  if (!on) return;
  $("v_say").textContent = again ? "That wasn't it. " + castTo + " shows a new code." : castTo + " shows a code. Type it here: it's only needed once.";
  $("v_pin").value = "";
  if (!$("cast").open) $("cast").showModal();
  $("v_pin").focus();
}
$("v_code").addEventListener("submit", function (e) {
  e.preventDefault();
  var b = $("v_code").querySelector("button");
  b.disabled = true;
  act("POST", "/api/cast/code", { code: $("v_pin").value }).then(function (j) { b.disabled = false; castStep(j, true); });
});
function drawCast() {
  var c = st.cast;
  $("h_cast").textContent = !c ? "Cast lyrics to TV" : c.on ? "Stop casting to " + c.name : c.code ? c.name + " wants its code\u2026" : "Starting on " + c.name + "\u2026 (cancel)";
  $("h_cast").className = c && c.on ? "on" : "";
  if (!c && !$("v_code").hidden && $("cast").open) $("cast").close();      // it gave up waiting for the code
}
$("h_cast").addEventListener("click", function () {
  if (st.cast && st.cast.code) { castTo = st.cast.name; askCode(true); return; }
  if (st.cast) { act("POST", "/api/cast/stop"); return; }
  $("cast").showModal();
  findTVs();
});
$("v_again").addEventListener("click", findTVs);
$("v_close").addEventListener("click", function () {
  if (st && st.cast && st.cast.code) act("POST", "/api/cast/stop");
  $("cast").close();
});
$("h_out").addEventListener("click", function () { act("POST", "/api/logout").then(open); });
$("signin").addEventListener("submit", function (e) {
  e.preventDefault();
  act("POST", "/api/login", { pin: $("pin").value.trim() }).then(function (ok) { $("pin").value = ""; if (ok) open(); });
});

// ---------------------------------------------------------------- tabs and the live state
function show(name) {
  document.querySelectorAll("nav button").forEach(function (b) { b.setAttribute("aria-selected", String(b.dataset.tab === name)); });
  ["songs", "queue", "lyrics", "controls"].forEach(function (t) { $("t_" + t).hidden = t !== name; });
  document.body.classList.toggle("on_lyrics", name === "lyrics");
  // the lyrics are the TV's page without its QR code; there only while they are looked at, as it has the Move send the singer's meter
  var f = $("t_lyrics").querySelector("iframe");
  Awake.on(name === "lyrics");                        // the screen stays on while the words are up (awake.js); the tab's tap starts it
  if (name !== "lyrics") { if (f) f.remove(); return; }
  if (f) return;
  f = document.createElement("iframe");
  f.title = "Lyrics";
  f.allow = "fullscreen";
  f.src = "/lyrics?phone=1";
  $("t_lyrics").prepend(f);
  $("t_lyrics").scrollIntoView();                     // past the host's buttons
}
document.querySelectorAll("nav button").forEach(function (b) { b.addEventListener("click", function () { show(b.dataset.tab); }); });

function offline(text) { $("offline").textContent = text; $("offline").hidden = !text; }
function onState(s) {
  var was = st;
  if (!hostPage) s.host = false;                      // the guests' page is the same for everyone, the host's phone too
  st = s;
  offline(s.connected ? "" : "TinyKaraoke isn't open on the Move. Open it to add songs.");
  if ($("hostbar").hidden && hostPage && s.host) { lyricsLook(); artLook(); }   // signed in: how many songs have no words, no picture
  $("hostbar").hidden = !(hostPage && s.host);
  $("signin").hidden = !(hostPage && !s.host);
  $("h_lock").checked = s.lock;
  if (s.bg && document.activeElement !== $("h_bg")) $("h_bg").value = s.bg;
  if (s.songs_rev !== songsRev) { songsRev = s.songs_rev; loadSongs(); }
  if (!was || was.host !== s.host || JSON.stringify(was.queue) !== JSON.stringify(s.queue)) drawQueue();
  drawNow();
  drawControls();
  drawCast();
}
function open() {
  if (es) es.close();
  es = connect({
    state: onState,
    pos: function (p) { head.set(p, performance.now()); drawTime(); },
    down: function () { offline("Lost the Move. Trying again\u2026"); songsRev = -1; }
  });
}
show("songs");
open();
})();
