// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// Keeps a phone's screen on while the lyrics are up: Awake.on(true / false). A page over plain http (ours, on the home
// network) gets no screen wake lock, but a phone stays awake while a video plays in view: a second of silence, muted and
// looping (NoSleep.js's way and its clips, MIT, (c) Rich Tibbett). Chrome only counts a muted video that is over 75% on
// screen and covers over 20% of it (VideoWakeLock in Chromium; a 4 px one stopped the dimming but not the screen going off),
// so it fills the screen, behind the page, nearly clear. iPhones want it started from a tap;
// one that didn't start tries again at the next tap. The wake lock is still asked for where there is one (https, localhost).
"use strict";
var Awake = (function () {
  var v = null, lock = null, want = false;
  function make() {
    v = document.createElement("video");
    v.muted = true;
    v.setAttribute("muted", "");
    v.setAttribute("playsinline", "");
    v.setAttribute("aria-hidden", "true");
    v.setAttribute("title", "Keeps the screen on");
    ["webm", "mp4"].forEach(function (t) {
      var s = document.createElement("source");
      s.src = "/static/awake." + t;
      s.type = "video/" + t;
      v.appendChild(s);
    });
    v.addEventListener("loadedmetadata", function () {
      if (v.duration <= 1) v.loop = true;
      else v.addEventListener("timeupdate", function () { if (v.currentTime > 0.5) v.currentTime = Math.random() * 0.5; });
    });
    v.style.cssText = "position:fixed;left:0;top:0;width:100%;height:100%;object-fit:cover;opacity:.01;pointer-events:none;z-index:-1";
    document.body.appendChild(v);
  }
  function start() {
    if (!want) return;
    if (!v) make();
    if (v.paused) { var p = v.play(); if (p && p.catch) p.catch(function () {}); }
    try {
      if (navigator.wakeLock && !lock && document.visibilityState === "visible")
        navigator.wakeLock.request("screen").then(function (l) {
          if (!want) { l.release(); return; }
          lock = l;
          l.addEventListener("release", function () { if (lock === l) lock = null; });
        }).catch(function () {});
    } catch (e) {}
  }
  function stop() {
    if (v) v.pause();
    if (lock) { var l = lock; lock = null; l.release().catch(function () {}); }
  }
  document.addEventListener("click", start, true);          // a tap that the first try lacked
  document.addEventListener("visibilitychange", function () { if (document.visibilityState === "visible") start(); });
  return { on: function (b) { want = !!b; if (want) start(); else stop(); } };
})();
