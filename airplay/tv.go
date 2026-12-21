// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

// The TV page (sidecar/web/stage.js, lyrics.js, notes.js) in Go: told what the page is told, it works out the same
// picture at any moment. Keep the two alike. Times are ms on this program's clock (msgs) and in the song (ms).

import (
	"encoding/json"
	"fmt"
	"math"
	"regexp"
	"strings"
	"sync"

	"doubletake/internal/lyricvideo"
)

type tvState struct {
	Connected bool
	URL       string
	Now       struct {
		Gen, Cdg        uint32
		DurMs           float64 `json:"dur_ms"`
		Playing         bool
		Loading         bool
		NextIn          int `json:"next_in"`
		Best            int
		Song, Name, Who string
	}
	Queue  []struct{ Who, Name string }
	Params map[string]any
	Score  struct {
		ID, Score, Tune, Words, Notes, Best, New, A, B, Bonus, Stars int
		Level, Who                                                  string
	}
	Turns  []float64
	Breaks [][2]float64
	Tops   []struct {
		Who, Name string
		Score     int
	}
	WordsRev uint64 `json:"words_rev"`
}

type tvLive struct {
	On, Cents, Keyed, Score, Tune, Words, Notes, A, B, Hit, Line, Q, Run, Stars int
	Sung, Since                                                                float64
}

type tvPos struct {
	Gen     uint32
	PosMs   float64 `json:"pos_ms"`
	Playing bool
	AgeMs   float64 `json:"age_ms"`
}

type tvWords struct {
	Gen   uint32
	Lines []json.RawMessage
	Notes [][4]float64
}

// playhead: the Move says where it is once a second; in between it runs on this clock. A small difference is
// worked off over a second, a big one (a seek, a new song) is a jump.
type playhead struct {
	gen                    uint32
	playing                bool
	base, at, off, offAt float64
}

func (p *playhead) now(t float64) float64 {
	v := p.base + p.off*math.Max(0, 1-(t-p.offAt)/1000)
	if p.playing {
		v += t - p.at
	}
	return math.Max(0, v)
}

func (p *playhead) set(q tvPos, t float64) {
	was, same := p.now(t), q.Gen == p.gen && p.playing && q.Playing
	p.gen, p.playing, p.base, p.at, p.off = q.Gen, q.Playing, q.PosMs, t, 0
	if q.Playing {
		p.base += q.AgeMs
	}
	if d := was - p.base; same && math.Abs(d) < 400 {
		p.off, p.offAt = d, t
	}
}

// keyGauge: how much of the last few seconds of singing was in key, 0 to 1, above what any old note scores.
type keyGauge struct {
	mid, avg, level, t float64
	good               bool
}

func newGauge() keyGauge { return keyGauge{mid: -1, avg: -1} }

func (g *keyGauge) move(cents *int, keyed bool, t float64) {
	dt, luck := math.Min(100, math.Max(0, t-g.t)), 0.7
	if keyed {
		luck = 0.41
	}
	k := 1 - math.Exp(-dt/1200)
	g.t = t
	if cents == nil {
		return
	}
	ok := math.Max(0, math.Min(1, (50-math.Abs(float64(*cents)))/30))
	if g.mid < 0 {
		g.mid, g.avg = (luck+0.95)/2, (luck+0.95)/2
	}
	g.mid += k * (ok - g.mid)
	g.avg += k * (g.mid - g.avg)
	g.level = math.Max(0, math.Min(1, (g.avg-luck)/(0.95-luck)))
	edge := 0.65
	if g.good {
		edge = 0.5
	}
	g.good = g.level >= edge
}

func praise(q int) string {
	switch {
	case q >= 90:
		return "Perfect!"
	case q >= 75:
		return "Great!"
	case q >= 50:
		return "Good"
	}
	return ""
}

func clockText(ms float64) string {
	s := int(math.Max(0, math.Ceil(ms/1000)))
	h, m, r := s/3600, s/60%60, s%60
	if h > 0 {
		return fmt.Sprintf("%d:%02d:%02d", h, m, r)
	}
	return fmt.Sprintf("%d:%02d", m, r)
}

// lineAt: the line to show at ms (spans from, to): the one being sung, or the next once the last is well over. -1 before any.
func lineAt(n int, span func(int) (float64, float64), ms float64) int {
	lo, hi := 0, n
	for lo < hi {
		m := (lo + hi) / 2
		if a, _ := span(m); a <= ms {
			lo = m + 1
		} else {
			hi = m
		}
	}
	i := lo - 1
	if i+1 < n {
		next, _ := span(i + 1)
		over := i < 0
		if !over {
			_, end := span(i)
			over = ms > end+300
		}
		if over && next-ms < 2500 {
			i++
		}
	}
	return i
}

func duelOf(who string) []string {
	i := strings.Index(who, " vs ")
	if i > 0 && len(who) > i+4 {
		return []string{who[:i], who[i+4:]}
	}
	return nil
}

type turn struct {
	side        int
	next, since float64
}

func duelAt(turns []float64, ms float64) turn {
	i := 0
	for i < len(turns) && turns[i] <= ms {
		i++
	}
	t := turn{side: i & 1, next: -1, since: -1e9}
	if i < len(turns) {
		t.next = turns[i]
	}
	if i > 0 {
		t.since = turns[i-1]
	}
	return t
}

func breakAt(breaks [][2]float64, ms float64) *[2]float64 {
	for i, b := range breaks {
		from := b[0]
		if from > 0 {
			from += 1000
		}
		if ms >= from && ms < b[1] {
			return &breaks[i]
		}
	}
	return nil
}

func duelPts(n int) string {
	if n >= 0 {
		return fmt.Sprint(n)
	}
	return "didn't sing"
}

func part(n int, label string) string {
	if n >= 0 {
		return fmt.Sprintf("%s %d%%", label, n)
	}
	return ""
}

func join(a ...string) string {
	var b []string
	for _, s := range a {
		if s != "" {
			b = append(b, s)
		}
	}
	return strings.Join(b, "  ·  ")
}

// ---------------------------------------------------------------- the notes (notes.js)

const (
	laneLag   = 60 // the Move judges the singer this much behind the music
	laneLate  = 180
	laneWhole = 0.75
	kindFree  = 2
	kindRap   = 3
)

type laneNote struct {
	t0, t1, row float64
	kind        int
	hits        [][2]float64
	hit         float64
}

type laneSeg struct {
	t0, t1, lo, hi float64
	notes          []*laneNote
	off            [][3]float64
}

type noteLane struct {
	segs   []*laneSeg
	seen   float64 // where in the song the last piece ended; NaN none
	sung   float64 // the last report: the pitch sung (0 none), and whether it was the note
	hit    bool
	said   string
	saidAt float64
}

func newLane(notes [][4]float64, lines [][2]float64) *noteLane {
	l := &noteLane{seen: math.NaN()}
	j := 0
	for i := range lines {
		to := math.Inf(1)
		if i+1 < len(lines) {
			to = lines[i+1][0] - 100
		}
		var a [][4]float64
		for ; j < len(notes) && notes[j][0] < to; j++ {
			a = append(a, notes[j])
		}
		if len(a) == 0 {
			continue
		}
		lo, hi := math.Inf(1), math.Inf(-1)
		for _, n := range a {
			lo, hi = math.Min(lo, n[2]), math.Max(hi, n[2])
		}
		pad := math.Max(1, (12-(hi-lo))/2)
		g := &laneSeg{t0: a[0][0], t1: a[len(a)-1][1], lo: lo - pad, hi: hi + pad}
		for _, n := range a {
			g.notes = append(g.notes, &laneNote{t0: n[0], t1: n[1], row: n[2], kind: int(n[3])})
		}
		l.segs = append(l.segs, g)
	}
	return l
}

func (l *noteLane) live(v *tvLive) {
	at := v.Since - laneLag
	if !math.IsNaN(l.seen) && at > l.seen && at < l.seen+3000 {
		l.run(at)
	}
	l.sung, l.hit = 0, false
	if v.Sung > 0 {
		l.sung, l.hit = v.Sung, v.Hit == 1
	}
}

func rowOf(sung, row float64) float64 {
	d := sung - 60 - row
	return row + math.Round(2*(d-12*math.Round(d/12)))/2
}

func addPiece(list [][2]float64, a, b float64) [][2]float64 {
	if n := len(list); n > 0 && a-list[n-1][1] < 30 {
		list[n-1][1] = b
		return list
	}
	return append(list, [2]float64{a, b})
}

func addOff(list [][3]float64, a, b, row float64) [][3]float64 {
	if n := len(list); n > 0 && a-list[n-1][1] < 30 && math.Abs(list[n-1][2]-row) < 0.6 {
		list[n-1][1] = b
		return list
	}
	return append(list, [3]float64{a, b, row})
}

// run carries the last report on to t.
func (l *noteLane) run(t float64) {
	a := l.seen
	if math.IsNaN(a) || t < a-1000 || t > a+3000 { // a seek
		l.seen = t
		l.clear(t)
		return
	}
	if t <= a {
		return
	}
	l.seen = t
	if l.sung <= 0 {
		return
	}
	for _, g := range l.segs {
		if g.t1 <= a {
			continue
		}
		if g.t0 >= t {
			break
		}
		for _, n := range g.notes {
			b, e := math.Max(a, n.t0), math.Min(t, n.t1)
			if e <= b {
				continue
			}
			if l.hit {
				n.hits = addPiece(n.hits, b, e)
				n.hit += e - b
			} else if n.kind != kindFree && n.kind != kindRap {
				g.off = addOff(g.off, b, e, rowOf(l.sung, n.row))
			}
		}
	}
}

func (l *noteLane) clear(t float64) {
	for _, g := range l.segs {
		if g.t1 > t {
			g.off = nil
			for _, n := range g.notes {
				n.hits, n.hit = nil, 0
			}
		}
	}
}

// view is the line to show at ms, as the stage draws it.
func (l *noteLane) view(ms float64, playing bool) *lyricvideo.Lane {
	i := lineAt(len(l.segs), func(i int) (float64, float64) { return l.segs[i].t0, l.segs[i].t1 }, ms)
	l.run(ms - laneLag - laneLate)
	if l.said != "" && (ms < l.saidAt || ms > l.saidAt+1600) {
		l.said = ""
	}
	v := &lyricvideo.Lane{On: true, Cursor: -1, Praise: l.said}
	if i < 0 || i >= len(l.segs) {
		return v
	}
	g := l.segs[i]
	v.Lo, v.Hi, v.T0, v.Span = g.lo, g.hi, g.t0, math.Max(2000, g.t1-g.t0)
	v.Notes = make([]lyricvideo.LaneNote, len(g.notes))
	for k, n := range g.notes {
		v.Notes[k] = lyricvideo.LaneNote{T0: n.t0, T1: n.t1, Row: n.row, Kind: n.kind, Hits: append([][2]float64(nil), n.hits...), Whole: n.hit >= laneWhole*(n.t1-n.t0)}
	}
	v.Off = append([][3]float64(nil), g.off...)
	if playing && ms > g.t0-100 && ms < g.t1+400 {
		v.Cursor = math.Min(ms, g.t0+v.Span)
	}
	return v
}

// ---------------------------------------------------------------- the page

type tv struct {
	mu      sync.Mutex
	st      *tvState
	head    playhead
	live    *tvLive
	lines   int
	gotLine bool
	gauge   keyGauge
	seen    int
	gotSeen bool
	card    uint32 // the song whose score card is up
	gen     uint32
	gotGen  bool
	run     int
	sang    float64
	said    float64 // when the numbers were last put up: they change every 2 s, to be read
	duel    []string
	words   tvWords
	wordsN  uint64 // words came in
	lane    *noteLane
	laneFor string
	// the numbers as they were put up
	shownScore bool
	score      int
	stars      int
	beat       string
	label      string
	stats      string
	duelPts    [2]int
}

func newTV() *tv { return &tv{gauge: newGauge(), sang: -1e9, said: -1e9, duelPts: [2]int{-1, -1}} }

// message takes a line from the service: {"state":..}, {"pos":..}, {"live":..} or {"words":..}, at time t.
func (v *tv) message(m map[string]json.RawMessage, t float64) {
	v.mu.Lock()
	defer v.mu.Unlock()
	if b := m["words"]; b != nil {
		var w tvWords
		if json.Unmarshal(b, &w) == nil {
			v.words = w
			v.wordsN++
			v.newSong()
		}
	}
	if b := m["state"]; b != nil {
		var s tvState
		if json.Unmarshal(b, &s) == nil {
			v.state(&s)
		}
	}
	if b := m["pos"]; b != nil {
		var p tvPos
		if json.Unmarshal(b, &p) == nil {
			v.head.set(p, t)
		}
	}
	if b := m["live"]; b != nil {
		var l tvLive
		if json.Unmarshal(b, &l) == nil {
			v.onLive(&l, t)
		}
	}
}

func (v *tv) state(s *tvState) {
	n := &s.Now
	v.st = s
	if v.gotSeen && s.Score.ID != v.seen && s.Score.ID != 0 {
		v.card = n.Gen
	}
	v.seen, v.gotSeen = s.Score.ID, true
	if n.Playing {
		v.card = 0
	}
	if !v.gotGen || n.Gen != v.gen { // a new singer starts afresh
		v.gen, v.gotGen = n.Gen, true
		v.gauge, v.run, v.sang, v.said = newGauge(), 0, -1e9, -1e9
	}
	if !s.Connected {
		v.live = nil
	}
	var two []string
	if s.Connected && n.Name != "" {
		two = duelOf(n.Who)
	}
	if fmt.Sprint(two) != fmt.Sprint(v.duel) {
		v.duel = two
		v.shownScore = false
		v.duelPts = [2]int{-1, -1}
	}
	v.newSong()
}

// newSong makes the notes' lane for the song on, once its words have come.
func (v *tv) newSong() {
	s := v.st
	key := ""
	if s != nil && s.Connected && s.Now.Song != "" {
		key = fmt.Sprint(s.Now.Gen, "/", v.wordsN)
	}
	if key == v.laneFor {
		return
	}
	v.laneFor, v.lane = key, nil
	if key == "" || v.words.Gen != s.Now.Gen || len(v.words.Notes) == 0 || len(v.words.Lines) == 0 {
		return
	}
	lines := make([][2]float64, 0, len(v.words.Lines))
	for _, b := range v.words.Lines {
		var l []json.RawMessage
		var a, e float64
		if json.Unmarshal(b, &l) != nil || len(l) < 2 || json.Unmarshal(l[0], &a) != nil || json.Unmarshal(l[1], &e) != nil {
			return
		}
		lines = append(lines, [2]float64{a, e})
	}
	v.lane = newLane(v.words.Notes, lines)
}

func (v *tv) onLive(l *tvLive, t float64) {
	news := v.gotLine && l.Line != v.lines
	v.live, v.lines, v.gotLine = l, l.Line, true
	if v.lane != nil {
		v.lane.live(l)
	}
	if news && v.st != nil && v.st.Now.Playing { // a line is over and the Move has judged it
		v.run = l.Run
		if p := praise(l.Q); p != "" && v.lane != nil {
			if v.run >= 3 && l.Q >= 75 {
				p += fmt.Sprintf(" ×%d", v.run)
			}
			v.lane.said, v.lane.saidAt = p, v.head.now(t)
		}
		v.said = -1e9
	}
}

func (v *tv) frame(t float64) (sc lyricvideo.Scene, cdg uint32, ms float64) {
	v.mu.Lock()
	defer v.mu.Unlock()
	sc = lyricvideo.Scene{Who: "TinyKaraoke", Prog: -1, Wait: -1, Score: -1, DuelOn: -1}
	s := v.st
	ms = v.head.now(t)
	on := v.live != nil && v.live.On == 1
	var cents *int
	if on {
		cents = &v.live.Cents
		v.sang = t
	}
	v.gauge.move(cents, v.live != nil && v.live.Keyed == 1, t)
	if s == nil {
		sc.Note = "Waiting for the Move"
		return sc, 0, ms
	}
	n := &s.Now
	name := s.Connected && n.Name != ""
	playing := name && n.Playing

	// who sings (else the song's title), then the title and the artist, as stage.js
	artist, title := songParts(n.Name)
	if v.duel != nil {
		sc.Who = ""
	} else if name {
		sc.Who = title
		if n.Who != "" {
			sc.Who = n.Who
		}
	}
	if name {
		sc.Title = artist
		if n.Who != "" {
			sc.Title = join(title, artist)
		}
	}
	if name && n.DurMs > 0 && !n.Loading {
		sc.Prog = math.Min(1, ms/n.DurMs)
		sc.Left = "-" + clockText(n.DurMs-math.Min(ms, n.DurMs))
	}

	// a countdown in a long gap, and in a duel whose turn it is
	var turns []float64
	if v.duel != nil {
		turns = s.Turns
	}
	d := duelAt(turns, ms)
	left := (d.next - ms) / 1000
	var b *[2]float64
	if playing {
		b = breakAt(s.Breaks, ms)
	}
	side := d.side
	if v.duel != nil {
		sc.Duel, sc.DuelOn = v.duel, d.side
	}
	if b != nil {
		left = (b[1] - ms) / 1000
		side = duelAt(turns, b[1]).side
		secs := int(math.Ceil(left))
		switch {
		case v.duel == nil:
			sc.Say = fmt.Sprint("Sing in ", secs)
		case side != d.side:
			sc.Say = fmt.Sprintf("Pass the mic to %s: %d", v.duel[side], secs)
		default:
			sc.Say = fmt.Sprintf("%s sings in %d", v.duel[side], secs)
		}
		sc.Wait = math.Min(1, (b[1]-ms)/(b[1]-b[0]))
	} else if v.duel != nil && playing {
		if d.next >= 0 && left < 6 {
			sc.Say = fmt.Sprintf("Pass the mic to %s: %d", v.duel[1-d.side], int(math.Ceil(left)))
			side = 1 - d.side
		} else if ms-d.since < 3000 {
			sc.Say = v.duel[d.side] + "'s turn!"
		}
	}
	soon := b != nil && left <= 4
	sc.SayCol = lyricvideo.Cyan
	if side == 1 {
		sc.SayCol = lyricvideo.Amber
	} else if soon {
		sc.SayCol = lyricvideo.Pink
	}
	sc.Big = soon && v.duel == nil

	// the score and the meter: the numbers change every 2 s, to be read
	sco := -1
	if playing && v.live != nil {
		sco = v.live.Score
	}
	if sco < 0 {
		v.shownScore = false
	}
	if playing && t-v.said >= 2000 {
		v.said = t
		level, _ := s.Params["level"].(string)
		switch {
		case v.lane != nil:
			v.label = "Scoring: " + level
		case v.live != nil && v.live.Keyed == 0:
			v.label = "In tune"
		default:
			v.label = "In key"
		}
		if v.duel != nil {
			v.duelPts = [2]int{-1, -1}
			if v.live != nil {
				v.duelPts = [2]int{v.live.A, v.live.B}
			}
		} else if sco >= 0 {
			v.shownScore, v.score, v.stars = true, sco, v.live.Stars
			switch {
			case v.run >= 3:
				v.beat = fmt.Sprint(v.run, " good lines in a row!")
			case n.Best >= 0 && sco > n.Best:
				v.beat = fmt.Sprint("beating the best, ", n.Best)
			case n.Best >= 0:
				v.beat = fmt.Sprint("best ", n.Best)
			default:
				v.beat = "score so far"
			}
		}
		v.stats = ""
		if v.live != nil {
			notes := ""
			if v.lane != nil {
				notes = part(v.live.Notes, "Notes")
			}
			v.stats = join(notes, part(v.live.Tune, "In tune"), part(v.live.Words, "Words"))
		}
	}
	if v.duel != nil {
		sc.DuelPts = v.duelPts
	} else if v.shownScore {
		sc.Score, sc.Stars, sc.Beat = v.score, v.stars, v.beat
	}
	if playing {
		sc.Meter, sc.Label, sc.Stats, sc.Bar = true, v.label, v.stats, v.lane == nil
		sc.Gauge, sc.Good, sc.On = v.gauge.level, v.gauge.good, t-v.sang < 1500
	}

	// the guests' QR code; the score card, the invitation and the best so far, in place of the lyrics
	qr := ""
	if lyricvideo.QR(s.URL) != nil {
		qr = s.URL
	}
	c := s.Score
	mine := v.card != 0 && v.card == n.Gen && !n.Playing
	idle := !name
	invite := !mine && idle && s.Connected && qr != ""
	if mine || invite || idle && len(s.Tops) > 0 {
		k := &lyricvideo.Card{Side: -1}
		if mine {
			two := duelOf(c.Who)
			k.Result, k.Pts, k.Stars = true, c.Score, 10*c.Stars
			switch {
			case two == nil && c.Who != "":
				k.Who = c.Who
			case two == nil:
				k.Who = "Your score"
			case c.A == c.B:
				k.Who = "A draw!"
			default:
				k.Side = 1
				if c.A > c.B {
					k.Side = 0
				}
				k.Who = two[k.Side] + " wins!"
			}
			switch {
			case two != nil:
				k.Say = two[0] + " " + duelPts(c.A) + "  ·  " + two[1] + " " + duelPts(c.B)
			case c.New != 0 && c.Best >= 0:
				k.Say = fmt.Sprint("New best for this song! It was ", c.Best)
			case c.New != 0:
				k.Say = "The first score for this song"
				if c.Notes >= 0 {
					k.Say += " at " + c.Level
				}
			default:
				k.Say = fmt.Sprint("Best for this song: ", c.Best)
			}
			var st []string
			if c.Notes >= 0 {
				st = append(st, "Scoring: "+c.Level)
			}
			if two == nil {
				st = append(st, part(c.Tune, "In tune"), part(c.Words, "Words sung"))
			}
			if c.Bonus > 0 {
				st = append(st, fmt.Sprint("Line bonus +", c.Bonus))
			}
			k.Stats = join(st...)
		} else if invite {
			k.Invite = qr
		}
		if mine && len(s.Tops) >= 2 || !mine && len(s.Tops) > 0 {
			for _, x := range s.Tops {
				a, t := songParts(x.Name)
				k.Tops = append(k.Tops, lyricvideo.Top{Who: x.Who, Song: join(t, a), Score: x.Score})
			}
		}
		sc.Card = k
	} else if !s.Connected || n.Song == "" {
		sc.Note = "The lyrics show here when a song is loaded."
	}
	if !invite {
		sc.Join = qr
	}
	if v.lane != nil && sc.Card == nil && sc.Note == "" {
		sc.Lane = &lyricvideo.Lane{}
		if playing {
			sc.Lane = v.lane.view(ms, v.head.playing)
		}
	}

	// who is next
	switch {
	case !s.Connected:
		sc.Next = []lyricvideo.Seg{{Text: "Open TinyKaraoke on the Move", Col: lyricvideo.Dim}}
	case len(s.Queue) > 0:
		when := "Next"
		if n.NextIn >= 0 {
			when = fmt.Sprintf("Next in %d s", n.NextIn)
		}
		more := ""
		if len(s.Queue) > 1 {
			more = fmt.Sprintf("+ %d more", len(s.Queue)-1)
		}
		a, t := songParts(s.Queue[0].Name)
		sc.Next = []lyricvideo.Seg{{Text: when, Col: lyricvideo.Dim}, {Text: s.Queue[0].Who, Col: lyricvideo.Cyan, Bold: true},
			{Text: t, Col: lyricvideo.Ink}, {Text: a, Col: lyricvideo.Dim}, {Text: more, Col: lyricvideo.Dim}}
	default:
		sc.Next = []lyricvideo.Seg{{Text: "Nobody is waiting: pick a song!", Col: lyricvideo.Dim}}
	}
	if name {
		cdg = n.Cdg
	}
	return sc, cdg, ms
}

// discCode is a karaoke disc's code before "Artist - Title" ("VSPH01-102 - "), as lyrics.js's songParts and
// ui.js's splitName drop it: only with an artist and a title after it.
var discCode = regexp.MustCompile(`^[A-Z]{2,}[A-Z0-9]*[-_. ]?\d+[A-Z0-9]*\s*-\s+`)

// songParts splits a song's name into its artist and title, as lyrics.js does.
func songParts(n string) (artist, title string) {
	if m := discCode.FindString(n); m != "" && strings.Contains(n[len(m):], " - ") {
		n = n[len(m):]
	}
	if i := strings.Index(n, " - "); i > 0 {
		return n[:i], n[i+3:]
	}
	return "", n
}
