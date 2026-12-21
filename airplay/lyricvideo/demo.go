// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

import "fmt"

// Demo is picture i (30 a second) of a busy moment: a song with a tune, the cursor going over its notes, the
// score going up, a countdown, the gauge moving. For timing (tinykaraoke-airplay -time) and the tests.
func Demo(i int, tune bool) Scene {
	ms := 30000 + float64(i)*1000/30
	sc := Scene{Who: "Zoë", Title: "A Singer - A Song", Prog: ms / 200000, Left: fmt.Sprintf("-%d:%02d", int(200-ms/1000)/60, int(200-ms/1000)%60),
		Score: 70 + i/60%20, Stars: 30 + i/30%20, Beat: "best 82", Say: []string{"", "Sing in 3"}[i/30%2], Wait: float64(30-i%30) / 30,
		Meter: true, Label: "In key", Bar: !tune, Gauge: 0.5 + 0.4*float64(i%40)/40, Good: i%80 < 40, On: true, Stats: "In tune 81%  ·  Words 92%",
		Next: []Seg{{"Next", Dim, false}, {"Bob", Cyan, true}, {"Another Artist - Another Song", Ink, false}, {"+ 2 more", Dim, false}},
		Join: "http://192.168.1.169:8088", DuelOn: -1}
	if tune {
		sc.Label = "Scoring: Medium"
		l := &Lane{On: true, Lo: -3, Hi: 9, T0: 30000, Span: 6000, Cursor: ms}
		for k := 0; k < 8; k++ {
			n := LaneNote{T0: 30000 + float64(k)*700, T1: 30000 + float64(k)*700 + 600, Row: float64(k * 5 % 9), Kind: k % 4 / 3}
			if a, b := n.T0, min(n.T1, ms); b > a {
				n.Hits = [][2]float64{{a, b}}
				n.Whole = b-a > 0.75*(n.T1-n.T0)
			}
			l.Notes = append(l.Notes, n)
		}
		if i%90 < 45 {
			l.Praise = "Great! ×3"
		}
		sc.Lane = l
	}
	return sc
}
