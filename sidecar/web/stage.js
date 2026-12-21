// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
// /lyrics: for a tablet or a TV. The lyrics, who sings and how well, and who is next; the guests' QR code.
"use strict";
(function () {
  var $ = function (id) { return document.getElementById(id); };
  var phone = /[?&]phone=/.test(location.search);     // on a phone that has joined already: no QR code
  document.body.classList.toggle("phone", phone);
  var view = new LyricView($("lyricbox"));
  var st = null, seen = null, gen = -1, card = 0;   // the last score's id; the song whose score card is up
  var live = null, gauge = new KeyGauge(), lines = null, run = 0, sang = -1e9, said = -1e9, lane = null, shown = "";
  view.onNotes = function (notes, lines) { lane = notes ? new NoteLane(notes, lines) : null; view.line = -2; drawLive(); };

  var amb = new Ambient($("st_bg")), vizRev = -1;
  function loadViz() {                               // the song's loudness, when the Move has it
    fetch("/api/viz").then(function (r) { return r.json(); }).then(function (j) {
      amb.setProfile(st && j.gen === st.now.gen ? vizDecode(j) : null);
    }).catch(function () {});
  }

  // a line is over and the Move has judged it (q, 0-100): a good one lights up the background, and says so among the notes
  function lineOver(l) {
    var ms = view.head.now(performance.now());
    run = l.run;
    amb.cheer(cheerOf(l.q), duel ? duelAt(st.turns || [], ms - 600).side : -1);
    if (lane) lane.say(praise(l.q) && praise(l.q) + (run >= 3 && l.q >= 75 ? " \u00d7" + run : ""), ms);
    said = -1e9;
  }

  var duel = null, dsay = "";                        // the two singers' names, when they pass the mic; what the banner says

  function part(n, label) { return n >= 0 ? label + " " + n + "%" : ""; }
  function join(a) { return a.filter(Boolean).join("  \u00b7  "); }
  function row(cls, text) { var e = document.createElement("span"); e.className = cls; e.textContent = text; return e; }
  // a song's picture (art.go), or "" when it has none
  function artOf(s, song, has) { return has && song ? "/api/art/" + song + "?r=" + s.art_rev : ""; }
  function setArt(img, src) {
    if (img.getAttribute("src") !== src) { if (src) img.src = src; else img.removeAttribute("src"); }
    img.hidden = !src;
  }
  function artImg(src) { var e = document.createElement("img"); e.alt = ""; e.src = src; return e; }

  function drawCard(s) {
    var c = s.score, n = s.now, mine = card && card === n.gen && !n.playing, idle = !s.connected || !n.name;
    var tops = s.tops || [];
    var invite = !mine && idle && s.connected && !!shown;
    $("st_card").hidden = !mine && !invite && !(idle && tops.length);
    $("k_invite").hidden = !invite;
    $("st_join").hidden = invite || !shown;
    $("lyricbox").style.visibility = $("st_card").hidden ? "" : "hidden";
    if ($("st_card").hidden) return;
    $("k_result").hidden = !mine;
    if (mine) {
      var two = duelOf(c.who);
      $("k_who").textContent = !two ? c.who || "Your score" : c.a === c.b ? "A draw!" : two[c.a > c.b ? 0 : 1] + " wins!";
      $("k_who").setAttribute("data-side", !two || c.a === c.b ? "" : c.a > c.b ? 0 : 1);
      $("k_pts").textContent = c.score;
      setStars($("k_stars"), 10 * (c.stars || 0));
      $("k_say").textContent = two ? two[0] + " " + duelPts(c.a) + "  \u00b7  " + two[1] + " " + duelPts(c.b) : c["new"] ? (c.best >= 0 ? "New best for this song! It was " + c.best : "The first score for this song" + (c.notes >= 0 ? " at " + c.level : ""))
        : "Best for this song: " + c.best;
      $("k_stats").textContent = join([c.notes >= 0 ? "Scoring: " + c.level : ""].concat(two ? [] : [part(c.tune, "In tune"), part(c.words, "Words sung")], c.bonus > 0 ? ["Line bonus +" + c.bonus] : []));
    }
    $("k_tops").hidden = mine ? tops.length < 2 : !tops.length;
    $("k_list").textContent = "";
    tops.forEach(function (t) {
      var li = document.createElement("li");
      var p = songParts(t.name);
      li.append(row("who", t.who), row("pts", t.score), row("song", p.title + (p.artist ? " \u00b7 " + p.artist : "")));
      $("k_list").appendChild(li);
    });
  }
  // A long gap in the singing: the seconds to the next line, and a bar running out. A duel: both names and scores,
  // the one whose turn it is lit; and the mic's next change of hands, in time.
  function drawSay(t) {
    var ms = view.head.now(t), turns = duel && st.turns || [], d = duelAt(turns, ms), say = "", left = (d.next - ms) / 1000;
    var b = st.connected && st.now.name && st.now.playing ? breakAt(st.breaks || [], ms) : null, side = d.side;
    if (duel) [0, 1].forEach(function (i) { $("st_duel").children[i].className = i === d.side ? "on" : ""; });
    if (b) {
      left = (b[1] - ms) / 1000;
      side = duelAt(turns, b[1]).side;
      say = (!duel ? "Sing in " : side !== d.side ? "Pass the mic to " + duel[side] + ": " : duel[side] + " sings in ") + Math.ceil(left);
      $("st_wait").firstChild.style.transform = "scaleX(" + Math.min(1, (b[1] - ms) / (b[1] - b[0])).toFixed(4) + ")";
    } else if (duel && st.now.playing) {
      if (d.next >= 0 && left < 6) say = "Pass the mic to " + duel[1 - d.side] + ": " + Math.ceil(left);
      else if (ms - d.since < 3000) say = duel[d.side] + "'s turn!";
    }
    if (say === dsay) return;
    dsay = say;
    $("st_say").textContent = say;
    $("st_wait").hidden = !b;
    $("st_pass").hidden = !say;
    $("st_pass").className = b && left <= 4 ? (duel ? "soon" : "soon big") : "";     // names leave no room to grow
    $("st_pass").setAttribute("data-side", b ? side : /^Pass/.test(say) ? 1 - d.side : d.side);
  }
  // how far through the song, and how long is left: a small bar and the time, under the title
  var progText = "";
  function drawProg(ms) {
    var n = st.now, dur = n.dur_ms, on = st.connected && n.name && dur > 0 && !n.loading;
    $("st_prog").style.visibility = on ? "visible" : "hidden";                    // it keeps its room: the lyrics don't move when a song loads
    if (!on) return;
    var left = "-" + clockText(dur - Math.min(ms, dur));
    if (left !== progText) { progText = left; $("st_prog").lastChild.textContent = left; }
    $("st_prog").firstChild.firstChild.style.transform = "scaleX(" + Math.min(1, ms / dur).toFixed(4) + ")";
  }
  function drawLive() {
    var on = st && st.connected && st.now.name && st.now.playing, sc = on && live ? live.score : -1;
    $("st_meter").hidden = !on;
    $("st_lane").hidden = !lane || !on;
    $("m_bar").hidden = !!lane;
    if (sc < 0) { $("st_score").hidden = true; $("st_pts").textContent = ""; }
    if (!on) return;
    if (performance.now() - said < 2000) return;      // numbers that can be read, not a blur
    said = performance.now();
    $("m_label").textContent = lane ? "Scoring: " + (st.params.level || "") : live && !live.keyed ? "In tune" : "In key";      // its key isn't known: any note will do
    if (duel) [0, 1].forEach(function (i) { var p = live ? live[i ? "b" : "a"] : -1; $("st_duel").children[i].lastChild.textContent = p >= 0 ? p : "\u2013"; });
    else if (sc >= 0) {
      $("st_score").hidden = false;
      $("st_pts").textContent = sc;
      setStars($("st_stars"), live.stars || 0);
      $("st_beat").textContent = run >= 3 ? run + " good lines in a row!" : st.now.best >= 0 ? (sc > st.now.best ? "beating the best, " : "best ") + st.now.best : "score so far";
    }
    $("m_stats").textContent = live ? join([lane ? part(live.notes, "Notes") : "", part(live.tune, "In tune"), part(live.words, "Words")]) : "";
  }
  (function frame(t) {
    var on = !!(live && live.on);
    if (st) {
      drawSay(performance.now());
      var ms = view.head.now(performance.now());
      drawProg(ms);
      amb.frame(t || 0, ms, !!(st.connected && st.now.name && st.now.playing), duel ? duelAt(st.turns || [], ms).side : -1);
    }
    gauge.move(on ? live.cents : null, !!(live && live.keyed), t || 0);
    if (on) sang = t;
    $("m_fill").style.transform = "scaleX(" + gauge.level.toFixed(4) + ")";
    $("m_fill").className = (gauge.good ? "good" : "") + (t - sang < 1500 ? " on" : "");
    if (lane && st && st.connected && st.now.name && st.now.playing) lane.draw($("st_lane"), view.head.now(performance.now()), view.head.playing);
    requestAnimationFrame(frame);
  })(0);

  connect({
    state: function (s) {
      var n = s.now, q = s.queue, on = s.connected && n.name;
      st = s;
      amb.setMode(s.bg);
      if (view.keyOut !== (s.bg !== "off")) { view.keyOut = s.bg !== "off"; if (view.cdg) view.cdg.dirty = true; }   // a disc lets the background through
      if (s.viz_rev !== vizRev) { vizRev = s.viz_rev; amb.setProfile(null); loadViz(); }
      if (seen !== null && s.score.id !== seen && s.score.id) card = n.gen;
      seen = s.score.id;
      if (n.playing) card = 0;
      if (n.gen !== gen) { gen = n.gen; gauge = new KeyGauge(); run = 0; sang = said = -1e9; }    // a new singer starts afresh
      if (!s.connected) live = null;
      var two = on && duelOf(n.who);
      if (String(two) !== String(duel)) {
        duel = two || null;
        $("st_score").hidden = true;
        $("st_duel").hidden = !duel;
        if (duel) duel.forEach(function (w, i) { var e = $("st_duel").children[i]; e.firstChild.textContent = w; e.lastChild.textContent = "\u2013"; });
      }
      var song = songParts(on ? n.name : ""), nx = q.length ? songParts(q[0].name) : null;
      $("st_who").textContent = duel ? "" : on ? n.who || song.title : "TinyKaraoke";   // the singer, else the song's title
      $("st_title").textContent = on && (n.who || duel) ? song.title : "";
      $("st_artist").textContent = song.artist;
      fitLine($("st_who"), 0.5);
      fitLine($("st_title"), 0.7);
      setArt($("st_art"), on ? artOf(s, n.song, n.art) : "");
      $("st_next").textContent = "";
      if (!s.connected) $("st_next").textContent = "Open TinyKaraoke on the Move";
      else if (q.length) $("st_next").append(row("when", n.next_in >= 0 ? "Next in " + n.next_in + " s" : "Next"), row("who", q[0].who),
        q[0].art ? artImg(artOf(s, q[0].song, true)) : "", row("song", nx.title), row("artist", nx.artist),
        row("more", q.length > 1 ? "+ " + (q.length - 1) + " more" : ""));
      else $("st_next").textContent = "Nobody is waiting: pick a song!";
      if (!phone && s.url !== shown) {
        shown = drawQR($("j_qr"), s.url) && drawQR($("i_qr"), s.url) ? s.url : "";
        $("j_url").textContent = $("i_url").textContent = shown.replace("http://", "");
      }
      drawCard(s);
      drawLive();
      view.state(s);
    },
    pos: function (p) { view.head.set(p, performance.now()); },
    live: function (l) {
      var news = lines !== null && l.line !== lines;
      live = l;
      lines = l.line;
      if (lane) lane.live(l);
      if (news && st && st.now.playing) lineOver(l);
      drawLive();
    }
  });
  // A Chromecast starts its screensaver when it thinks nothing is playing, and a web page plays nothing. The cast
  // address has ?tv=, and there a 2 px video of a canvas, muted and looping on its own, is something playing (and a screen wake lock where the TV has one).
  if (phone && window.top === window) Awake.on(true);  // "Just the lyrics" opened on its own (in the queue page's tab, that page keeps it awake)
  if (/[?&]tv=/.test(location.search)) (function keepAwake() {
    try { if (navigator.wakeLock) navigator.wakeLock.request("screen").catch(function () {}); } catch (e) {}
    try {
      var c = document.createElement("canvas"), v = document.createElement("video"), x, n = 0;
      c.width = c.height = 2;
      x = c.getContext("2d");
      if (!c.captureStream || !x) return;
      v.muted = true;
      v.setAttribute("playsinline", "");
      v.setAttribute("aria-hidden", "true");
      v.style.cssText = "position:fixed;right:0;bottom:0;width:2px;height:2px;opacity:.02;pointer-events:none";
      v.srcObject = c.captureStream(2);
      setInterval(function () { x.fillStyle = n++ & 1 ? "#000" : "#020202"; x.fillRect(0, 0, 2, 2); }, 500);
      document.body.appendChild(v);
      v.play().catch(function () {});
    } catch (e) {}
  })();
  addEventListener("resize", function () { view.line = -2; amb.fit(); fitLine($("st_who"), 0.5); fitLine($("st_title"), 0.7); });
  document.addEventListener("click", function () {
    if (document.fullscreenElement) document.exitFullscreen();
    else if (document.documentElement.requestFullscreen) document.documentElement.requestFullscreen().catch(function () {});
  });
})();
