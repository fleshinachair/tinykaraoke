// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

import (
	"image/png"
	"os"
	"path/filepath"
	"testing"
)

// scenes as the TV page has them; TK_PNG=<folder> writes each picture, to look at.
var scenes = map[string]Scene{
	"singing": Demo(10, false),
	"tune":    Demo(40, true),
	"duel": {Title: "A Singer - A Song", Prog: 0.4, Left: "-1:58", Score: -1, Duel: []string{"Ann", "Zoe"}, DuelPts: [2]int{64, -1}, DuelOn: 1,
		Say: "Pass the mic to Ann: 4", SayCol: Cyan, Meter: true, Label: "In key", Bar: true, Gauge: 0.7, Good: true, On: true, Join: "http://192.168.1.169:8088", Wait: -1},
	"result": {Who: "TinyKaraoke", Prog: -1, Score: -1, DuelOn: -1, Wait: -1, Join: "http://192.168.1.169:8088",
		Card: &Card{Result: true, Who: "Zoë", Side: -1, Pts: 87, Stars: 40, Say: "New best for this song! It was 80", Stats: "In tune 88%  ·  Words sung 95%  ·  Line bonus +4",
			Tops: []Top{{"Zoë", "A Singer - A Song", 87}, {"Bob", "Another Artist - Another Song", 75}, {"Ann", "Somebody - Something", 61}}},
		Next: []Seg{{"Nobody is waiting: pick a song!", Dim, false}}},
	"invite": {Who: "TinyKaraoke", Prog: -1, Score: -1, DuelOn: -1, Wait: -1, Join: "http://192.168.1.169:8088",
		Card: &Card{Invite: "http://192.168.1.169:8088", Side: -1, Tops: []Top{{"Zoë", "A Singer - A Song", 87}}},
		Next: []Seg{{"Nobody is waiting: pick a song!", Dim, false}}},
	"nomove": {Who: "TinyKaraoke", Prog: -1, Score: -1, DuelOn: -1, Wait: -1, Note: "The lyrics show here when a song is loaded.",
		Next: []Seg{{"Open TinyKaraoke on the Move", Dim, false}}},
}

func TestScenes(t *testing.T) {
	disc, _ := os.ReadFile(os.Getenv("TK_CDG"))
	out := os.Getenv("TK_PNG")
	for name, sc := range scenes {
		s := NewStage()
		s.SetSong(disc)
		s.Draw(31, sc)
		s.E.Encode(true)
		s.Draw(31.1, sc) // the same again: nothing to send
		if s.E.Encode(false); sc.Lane == nil && s.E.Stats.Skip != s.E.Pic.MW*s.E.Pic.MH {
			t.Errorf("%s: a still picture sends %+v", name, s.E.Stats)
		}
		if out != "" {
			f, err := os.Create(filepath.Join(out, name+".png"))
			if err != nil {
				t.Fatal(err)
			}
			png.Encode(f, s.img)
			f.Close()
		}
	}
}

// what is new on the screen is all that is sent: a moving cursor and gauge are a few blocks, not the whole lane
func TestSmallChanges(t *testing.T) {
	s := NewStage()
	s.Draw(30, Demo(0, true))
	s.E.Encode(true)
	worst := 0
	for i := 1; i < 60; i++ {
		s.Draw(30+float64(i)/30, Demo(i, true))
		au := s.E.Encode(false)
		if i%30 != 0 && i%45 != 0 { // the countdown's text, the praise come and go
			worst = max(worst, len(au))
		}
	}
	if worst > 60000 {
		t.Errorf("a picture of small changes is %d bytes", worst)
	}
	t.Logf("biggest picture %d bytes", worst)
}

// go test -bench Picture -cpuprofile: the costliest moment, a tune's notes over the lyrics
func BenchmarkPicture(b *testing.B) {
	disc, _ := os.ReadFile(os.Getenv("TK_CDG"))
	s := NewStage()
	s.SetSong(disc)
	for i := 0; i < b.N; i++ {
		s.Draw(30+float64(i)/30, Demo(i, true))
		s.E.Encode(i == 0)
	}
}
