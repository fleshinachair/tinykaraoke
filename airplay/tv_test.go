// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"encoding/json"
	"strings"
	"testing"

	"doubletake/internal/lyricvideo"
)

func send(v *tv, t float64, line string) {
	var m map[string]json.RawMessage
	if err := json.Unmarshal([]byte(line), &m); err != nil {
		panic(line)
	}
	v.message(m, t)
}

const url = "http://192.168.1.169:8088"

func stateJSON(now, extra string) string {
	return `{"state":{"connected":true,"url":"` + url + `","now":{` + now + `},"queue":[],"params":{"level":"Medium"},"score":{"id":0},` +
		`"turns":[],"breaks":[],"tops":[]` + extra + `}}`
}

// a song: who sings, the score once the 2 s are up, the meter, the QR code in the corner, a countdown in a gap
func TestTVSong(t *testing.T) {
	v := newTV()
	send(v, 0, stateJSON(`"gen":3,"cdg":7,"dur_ms":200000,"playing":true,"best":80,"song":"a","name":"Ann - A Song","who":"Zoë"`,
		`,"breaks":[[0,9000],[60000,72000]],"queue":[{"who":"Bob","name":"B - Other"},{"who":"Cy","name":"C"}]`))
	send(v, 0, `{"pos":{"gen":3,"pos_ms":10000,"playing":true,"age_ms":0}}`)
	send(v, 0, `{"live":{"on":1,"cents":5,"keyed":1,"score":77,"tune":80,"words":90,"notes":-1,"a":-1,"b":-1,"line":1,"q":0,"run":0,"stars":35}}`)
	sc, cdg, ms := v.frame(100)
	if sc.Who != "Zoë" || sc.Title != "A Song  ·  Ann" || cdg != 7 || ms != 10100 || sc.Score != 77 || sc.Stars != 35 || sc.Beat != "best 80" ||
		!sc.Meter || !sc.Bar || sc.Label != "In key" || sc.Stats != "In tune 80%  ·  Words 90%" || sc.Join != url || sc.Card != nil || sc.Lane != nil {
		t.Fatalf("%+v", sc)
	}
	if sc.Left != "-3:10" || sc.Prog < 0.05 || sc.Prog > 0.051 || len(sc.Next) != 5 || sc.Next[1].Text != "Bob" || sc.Next[2].Text != "Other" || sc.Next[3].Text != "B" || sc.Next[4].Text != "+ 1 more" || sc.Say != "" {
		t.Fatalf("%+v", sc)
	}
	send(v, 500, `{"live":{"on":1,"cents":5,"keyed":1,"score":79,"tune":80,"words":90,"notes":-1,"line":1,"stars":35}}`)
	if sc, _, _ = v.frame(1000); sc.Score != 77 {
		t.Fatal("the score changes as soon as it comes, not every 2 s", sc.Score)
	}
	if sc, _, _ = v.frame(2200); sc.Score != 79 {
		t.Fatal(sc.Score)
	}
	send(v, 3000, `{"pos":{"gen":3,"pos_ms":68000,"playing":true}}`) // a seek into the gap
	if sc, _, _ = v.frame(3000); sc.Say != "Sing in 4" || sc.SayCol != lyricvideo.Pink || !sc.Big || sc.Wait <= 0.3 || sc.Wait >= 0.34 {
		t.Fatalf("%+v", sc)
	}
}

// a duel: both names and scores, the one with the mic lit, the hand-over counted down; then who won
func TestTVDuel(t *testing.T) {
	v := newTV()
	song := `"gen":4,"cdg":1,"dur_ms":100000,"song":"a","name":"A","who":"Ann vs Zoe"`
	send(v, 0, stateJSON(song+`,"playing":true`, `,"turns":[30000]`))
	send(v, 0, `{"pos":{"gen":4,"pos_ms":26000,"playing":true}}`)
	send(v, 0, `{"live":{"on":1,"score":60,"a":60,"b":-1,"line":0}}`)
	sc, _, _ := v.frame(0)
	if sc.Who != "" || len(sc.Duel) != 2 || sc.DuelOn != 0 || sc.DuelPts != [2]int{60, -1} || sc.Score >= 0 || sc.Say != "Pass the mic to Zoe: 4" || sc.SayCol != lyricvideo.Amber {
		t.Fatalf("%+v", sc)
	}
	if sc, _, _ = v.frame(5000); sc.DuelOn != 1 || sc.Say != "Zoe's turn!" {
		t.Fatalf("%+v", sc)
	}
	send(v, 9000, stateJSON(song, `,"score":{"id":5,"score":70,"a":60,"b":70,"who":"Ann vs Zoe","stars":3,"notes":-1},"tops":[{"who":"Zoe","name":"A","score":70},{"who":"Ann","name":"A","score":60}]`))
	sc, _, _ = v.frame(9000)
	if c := sc.Card; c == nil || !c.Result || c.Who != "Zoe wins!" || c.Side != 1 || c.Pts != 70 || c.Stars != 30 || c.Say != "Ann 60  ·  Zoe 70" || len(c.Tops) != 2 || sc.Join != url {
		t.Fatalf("%+v %+v", sc, sc.Card)
	}
}

// nothing on: the guests are asked to scan, and the corner's QR code goes; the first score seen is an old one
func TestTVIdle(t *testing.T) {
	v := newTV()
	send(v, 0, stateJSON(`"gen":2,"song":"","name":""`, `,"score":{"id":9,"score":50,"who":"Old"}`))
	sc, _, _ := v.frame(0)
	if sc.Card == nil || sc.Card.Result || sc.Card.Invite != url || sc.Join != "" || sc.Who != "TinyKaraoke" || sc.Next[0].Text != "Nobody is waiting: pick a song!" {
		t.Fatalf("%+v %+v", sc, sc.Card)
	}
	send(v, 0, `{"state":{"connected":false,"url":"`+url+`","now":{}}}`)
	if sc, _, _ = v.frame(0); sc.Card != nil || sc.Note == "" || sc.Next[0].Text != "Open TinyKaraoke on the Move" {
		t.Fatalf("%+v", sc)
	}
}

// a song with a tune: its notes, filled where the singer hit them, the cursor, praise for a good line
func TestTVLane(t *testing.T) {
	v := newTV()
	send(v, 0, `{"words":{"gen":6,"lines":[[1000,3000,[[1000,0,"la"]]],[5000,7000,[[5000,0,"lo"]]]],"notes":[[1000,2000,0,0],[2000,3000,4,1],[5000,7000,2,0]]}}`)
	send(v, 0, stateJSON(`"gen":6,"cdg":1,"dur_ms":60000,"playing":true,"song":"a","name":"A"`, ""))
	send(v, 0, `{"pos":{"gen":6,"pos_ms":900,"playing":true}}`)
	v.frame(0) // the lane is drawn before the first report comes, as in the browser
	send(v, 0, `{"live":{"on":1,"score":-1,"line":0,"sung":60,"hit":1,"since":1000}}`)
	send(v, 900, `{"live":{"on":1,"score":-1,"line":0,"sung":61,"hit":0,"since":1900}}`)
	sc, _, _ := v.frame(1600) // 2500 in the song
	l := sc.Lane
	if l == nil || !l.On || len(l.Notes) != 2 || l.T0 != 1000 || l.Span != 2000 || l.Cursor != 2500 || sc.Bar || sc.Label != "Scoring: Medium" {
		t.Fatalf("%+v", sc)
	}
	if h := l.Notes[0].Hits; len(h) != 1 || h[0][0] != 1000 || h[0][1] != 1840 || !l.Notes[0].Whole || len(l.Off) != 1 {
		t.Fatalf("%+v", l)
	}
	send(v, 1700, `{"live":{"on":1,"score":80,"line":1,"q":92,"run":3}}`)
	if sc, _, _ = v.frame(1800); sc.Lane.Praise != "Perfect! ×3" {
		t.Fatalf("%+v", sc.Lane)
	}
	if sc, _, _ = v.frame(4000); sc.Lane.Praise != "" || sc.Lane.T0 != 5000 || !strings.HasSuffix(sc.Beat, "in a row!") {
		t.Fatalf("%+v %q", sc.Lane, sc.Beat)
	}
	send(v, 4000, stateJSON(`"gen":6,"cdg":1,"dur_ms":60000,"playing":false,"song":"a","name":"A"`, ""))
	if sc, _, _ = v.frame(4000); sc.Lane == nil || sc.Lane.On || sc.Meter {
		t.Fatalf("paused: %+v", sc)
	}
}

// songParts is lyrics.js's: a disc code goes only with an artist and a title after it.
func TestSongParts(t *testing.T) {
	for _, c := range [][3]string{
		{"VSPH01-102 - Abba - Dancing Queen", "Abba", "Dancing Queen"},
		{"UB40 - Red Red Wine", "UB40", "Red Red Wine"},
		{"SF001-01 - Abba - Waterloo", "Abba", "Waterloo"},
		{"Daft Punk ft. Pharrell - Get Lucky - Radio Edit", "Daft Punk ft. Pharrell", "Get Lucky - Radio Edit"},
		{"Twinkle Test", "", "Twinkle Test"},
	} {
		if a, ti := songParts(c[0]); a != c[1] || ti != c[2] {
			t.Errorf("%q: %q / %q", c[0], a, ti)
		}
	}
}
