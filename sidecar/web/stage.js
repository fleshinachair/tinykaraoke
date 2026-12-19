// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// /lyrics: for a tablet or a TV. The lyrics, who sings and how well, and who is next.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var view = new LyricView($("lyricbox"));
  var st = null, seen = null, gen = -1, card = 0;   // the last score's id; the song whose score card is up
  var live = null, gauge = new KeyGauge(), sang = -1e9, said = -1e9;

  function part(n, label) { return n >= 0 ? label + " " + n + "%" : ""; }
  function join(a) { return a.filter(Boolean).join("  \u00b7  "); }
  function row(cls, text) { var e = document.createElement("span"); e.className = cls; e.textContent = text; return e; }

  function drawCard(s) {
    var c = s.score, n = s.now, mine = card && card === n.gen && !n.playing, idle = !s.connected || !n.name;
    var tops = s.tops || [];
    $("st_card").hidden = !mine && !(idle && tops.length);
    $("lyricbox").style.visibility = $("st_card").hidden ? "" : "hidden";
    if ($("st_card").hidden) return;
    $("k_result").hidden = !mine;
    if (mine) {
      $("k_who").textContent = c.who || "Your score";
      $("k_pts").textContent = c.score;
      $("k_say").textContent = c["new"] ? (c.best >= 0 ? "New best for this song! It was " + c.best : "The first score for this song")
        : "Best for this song: " + c.best;
      $("k_stats").textContent = join([part(c.tune, "In tune"), part(c.words, "Words sung")]);
    }
    $("k_tops").hidden = mine ? tops.length < 2 : !tops.length;
    $("k_list").textContent = "";
    tops.forEach(function (t) {
      var li = document.createElement("li");
      li.append(row("who", t.who), row("pts", t.score), row("song", t.name));
      $("k_list").appendChild(li);
    });
  }
  function drawLive() {
    var on = st && st.connected && st.now.name && st.now.playing, sc = on && live ? live.score : -1;
    $("st_meter").hidden = !on;
    if (sc < 0) { $("st_score").hidden = true; $("st_pts").textContent = ""; }
    if (!on) return;
    if (performance.now() - said < 2000) return;      // numbers that can be read, not a blur
    said = performance.now();
    $("m_label").textContent = live && !live.keyed ? "In tune" : "In key";      // its key isn't known: any note will do
    if (sc >= 0) {
      $("st_score").hidden = false;
      $("st_pts").textContent = sc;
      $("st_beat").textContent = st.now.best >= 0 ? (sc > st.now.best ? "beating the best, " : "best ") + st.now.best : "score so far";
    }
    $("m_stats").textContent = live ? join([part(live.tune, "In tune"), part(live.words, "Words")]) : "";
  }
  (function frame(t) {
    var on = !!(live && live.on);
    gauge.move(on ? live.cents : null, !!(live && live.keyed), t || 0);
    if (on) sang = t;
    $("m_fill").style.transform = "scaleX(" + gauge.level.toFixed(4) + ")";
    $("m_fill").className = (gauge.good ? "good" : "") + (t - sang < 1500 ? " on" : "");
    requestAnimationFrame(frame);
  })(0);

  connect({
    state: function (s) {
      var n = s.now, q = s.queue, on = s.connected && n.name;
      st = s;
      if (seen !== null && s.score.id !== seen && s.score.id) card = n.gen;
      seen = s.score.id;
      if (n.playing) card = 0;
      if (n.gen !== gen) { gen = n.gen; gauge = new KeyGauge(); sang = said = -1e9; }    // a new singer starts afresh
      if (!s.connected) live = null;
      $("st_who").textContent = on ? n.who || n.name : "TinyKaraoke";
      $("st_title").textContent = on && n.who ? n.name : "";
      $("st_next").textContent = "";
      if (!s.connected) $("st_next").textContent = "Open TinyKaraoke on the Move";
      else if (q.length) $("st_next").append(row("when", n.next_in >= 0 ? "Next in " + n.next_in + " s" : "Next"), row("who", q[0].who), row("song", q[0].name),
        row("more", q.length > 1 ? "+ " + (q.length - 1) + " more" : ""));
      else $("st_next").textContent = "Nobody is waiting: pick a song!";
      $("st_join").textContent = s.url ? "Join at " + s.url.replace("http://", "") : "";
      drawCard(s);
      drawLive();
      view.state(s);
    },
    pos: function (p) { view.head.set(p, performance.now()); },
    live: function (l) { live = l; drawLive(); }
  });
  addEventListener("resize", function () { view.line = -2; });
  document.addEventListener("click", function () {
    if (document.fullscreenElement) document.exitFullscreen();
    else if (document.documentElement.requestFullscreen) document.documentElement.requestFullscreen().catch(function () {});
  });
})();
