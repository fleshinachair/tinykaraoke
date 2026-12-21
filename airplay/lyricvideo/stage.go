// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

import (
	"fmt"
	"image"
	"image/color"
	"image/draw"
	"math"
	"strconv"

	"golang.org/x/image/font"
	"golang.org/x/image/font/gofont/gobold"
	"golang.org/x/image/font/gofont/goregular"
	"golang.org/x/image/font/opentype"
	"golang.org/x/image/math/fixed"
	"golang.org/x/image/vector"
)

// Colours of the TV page (sidecar/web/style.css), by number in a Scene.
const (
	Ink = iota
	Dim
	Cyan
	Pink
	Amber
	Gold
)

// Scene is the whole picture in words, as the TV page (sidecar/web/stage.js) would show it at that moment.
type Scene struct {
	// the header: who sings and how far through, a countdown in the middle, the score on the right
	Who, Title string
	Prog       float64 // how far through the song, 0-1; < 0: no bar
	Left       string  // the time left
	Say        string  // "Sing in 4", "Pass the mic to Zoe: 3"
	SayCol     int
	Big        bool    // the last seconds of a countdown
	Wait       float64 // the countdown bar's share left; < 0: none
	Score      int     // < 0: none
	Stars      int     // tenths of a star, 0-50
	Beat       string  // "best 80", "3 good lines in a row!"
	Duel       []string
	DuelPts    [2]int // < 0: none yet
	DuelOn     int    // whose turn it is: 0, 1; -1 nobody's

	Lane *Lane  // the song has a tune: its notes above the lyrics
	Card *Card  // in place of the lyrics
	Note string // in place of the lyrics, when there are none

	// under the lyrics, while somebody sings
	Meter    bool
	Label    string
	Bar      bool    // the in-key gauge (not with a lane)
	Gauge    float64 // 0-1
	Good, On bool    // in key; sung in the last moments
	Stats    string

	Next []Seg  // who is next, in colours
	Join string // the address for the guests' QR code in the corner; "" none
}

// Seg is a piece of text in one colour.
type Seg struct {
	Text string
	Col  int
	Bold bool
}

// Card is shown in place of the lyrics: the last song's score, the guests' QR code, the best scores so far.
type Card struct {
	Result     bool
	Who        string
	Side       int // a duel's winner, for the colour; -1
	Pts, Stars int // Stars in tenths
	Say, Stats string
	Invite     string // the address, for a big QR code
	Tops       []Top
}

type Top struct {
	Who, Song string
	Score     int
}

// Lane is the line being sung as notes (sidecar/web/notes.js): ms in the song, rows in semitones from C4.
type Lane struct {
	On       bool // nothing in it while nobody sings
	Lo, Hi   float64
	T0, Span float64
	Notes    []LaneNote
	Off      [][3]float64 // sung but not the note: from, to, row
	Cursor   float64      // < 0: none
	Praise   string
}

type LaneNote struct {
	T0, T1, Row float64
	Kind        int // 1 golden, 2 free, 3 rap
	Hits        [][2]float64
	Whole       bool // held long enough to count whole
}

const (
	W, H    = 1920, 1080
	headH   = 160
	laneY1  = 368
	footY   = 1008
	cornerX = 1584 // the QR code's corner, under the lyrics' right
	cornerY = 688
)

var (
	bg     = color.RGBA{11, 10, 16, 255}
	ink    = color.RGBA{244, 241, 251, 255}
	dim    = color.RGBA{164, 157, 184, 255}
	pink   = color.RGBA{255, 61, 148, 255}
	cyan   = color.RGBA{63, 224, 255, 255}
	amber  = color.RGBA{255, 182, 61, 255}
	gold   = color.RGBA{255, 203, 61, 255}
	raise  = color.RGBA{32, 29, 42, 255}
	track  = mix(color.RGBA{255, 255, 255, 255}, bg, 0.133) // #fff2 over the background
	white  = color.RGBA{255, 255, 255, 255}
	cols   = [...]color.RGBA{Ink: ink, Dim: dim, Cyan: cyan, Pink: pink, Amber: amber, Gold: gold}
	sides  = [2]color.RGBA{cyan, amber}
	gridC  = color.RGBA{29, 26, 38, 255}
	noteC  = color.RGBA{58, 53, 73, 255}
	goldC  = color.RGBA{77, 61, 16, 255}
	freeC  = color.RGBA{26, 23, 34, 255}
	maxCol = len(cols) - 1
)

func mix(a, b color.RGBA, k float64) color.RGBA {
	f := func(x, y uint8) uint8 { return uint8(math.Round(float64(x)*k + float64(y)*(1-k))) }
	return color.RGBA{f(a.R, b.R), f(a.G, b.G), f(a.B, b.B), 255}
}

func col(i int) color.RGBA { return cols[min(max(i, 0), maxCol)] }

// Stage draws the TV picture into an encoder's frame, touching only what changed.
type Stage struct {
	E      *Encoder
	song   *CDG // nil: none
	img    *image.RGBA
	shadow *image.RGBA // the picture as it was last converted
	cache  map[string]*image.RGBA
	faces  map[int]font.Face
	keys   map[string]string // what each part of the picture shows now
	layout string
	blank  bool // the lyrics' place has to be cleared
	scale  int  // the disc's pixels: 4 x 4, or 3 x 3 under a lane
	all    bool // the next commit converts all it is given, changed or not
	lyrX   int
	lyrY   int
}

func NewStage() *Stage {
	return &Stage{E: NewEncoder(W, H), img: image.NewRGBA(image.Rect(0, 0, W, H)), shadow: image.NewRGBA(image.Rect(0, 0, W, H)),
		cache: map[string]*image.RGBA{}, faces: map[int]font.Face{}, keys: map[string]string{}, blank: true, scale: 4, all: true}
}

// SetSong takes a disc; with none the lyrics' place is left empty.
func (s *Stage) SetSong(cdg []byte) {
	s.song = nil
	if len(cdg) >= 24 {
		s.song = &CDG{Data: cdg}
		s.song.reset()
	}
	s.blank = true
}

func (s *Stage) face(size int, bold bool) font.Face {
	k := size * 2
	if bold {
		k++
	}
	if f := s.faces[k]; f != nil {
		return f
	}
	ttf := goregular.TTF
	if bold {
		ttf = gobold.TTF
	}
	f, err := opentype.Parse(ttf)
	var face font.Face
	if err == nil {
		face, err = opentype.NewFace(f, &opentype.FaceOptions{Size: float64(size), DPI: 72, Hinting: font.HintingFull})
	}
	if err != nil {
		panic(err) // the fonts are built in
	}
	s.faces[k] = face
	return face
}

func (s *Stage) fill(r image.Rectangle, c color.RGBA) {
	draw.Draw(s.img, r, image.NewUniform(c), image.Point{}, draw.Src)
}

const (
	left = iota
	right
	centre
)

func (s *Stage) measure(f font.Face, t string) int { return font.MeasureString(f, t).Ceil() }

// text at a baseline, shortened to fit width; x is its left, right or centre. It returns the width drawn.
func (s *Stage) text(f font.Face, x, y, width int, c color.RGBA, t string, align int) int {
	if t == "" {
		return 0
	}
	if s.measure(f, t) > width {
		r := []rune(t)
		for len(r) > 0 && s.measure(f, string(r)+"…") > width {
			r = r[:len(r)-1]
		}
		t = string(r) + "…"
	}
	w := s.measure(f, t)
	switch align {
	case right:
		x -= w
	case centre:
		x -= w / 2
	}
	d := font.Drawer{Dst: s.img, Src: image.NewUniform(c), Face: f, Dot: fixed.P(x, y)}
	d.DrawString(t)
	return w
}

// shape fills a path (in pixels from r.Min) inside r, and only where it meets clip.
func (s *Stage) shape(r, clip image.Rectangle, c color.RGBA, path func(z *vector.Rasterizer)) {
	if r.Empty() {
		return
	}
	z := vector.NewRasterizer(r.Dx(), r.Dy())
	path(z)
	m := image.NewAlpha(image.Rect(0, 0, r.Dx(), r.Dy()))
	z.Draw(m, m.Bounds(), image.Opaque, image.Point{})
	cr := r.Intersect(clip)
	draw.DrawMask(s.img, cr, image.NewUniform(c), image.Point{}, m, cr.Min.Sub(r.Min), draw.Over)
}

// rounded adds a rounded rectangle to a path, clockwise or not (a hole).
func rounded(z *vector.Rasterizer, x0, y0, x1, y1, rad float64, hole bool) {
	rad = math.Max(0, math.Min(rad, math.Min(x1-x0, y1-y0)/2))
	const k = 0.5523
	type pt struct{ x, y float64 }
	// the corners clockwise from the top left: where each arc starts, its two handles and where it ends
	arcs := [4][4]pt{
		{{x0, y0 + rad}, {x0, y0 + rad - k*rad}, {x0 + rad - k*rad, y0}, {x0 + rad, y0}},
		{{x1 - rad, y0}, {x1 - rad + k*rad, y0}, {x1, y0 + rad - k*rad}, {x1, y0 + rad}},
		{{x1, y1 - rad}, {x1, y1 - rad + k*rad}, {x1 - rad + k*rad, y1}, {x1 - rad, y1}},
		{{x0 + rad, y1}, {x0 + rad - k*rad, y1}, {x0, y1 - rad + k*rad}, {x0, y1 - rad}},
	}
	f := func(v float64) float32 { return float32(v) }
	if !hole {
		z.MoveTo(f(arcs[0][0].x), f(arcs[0][0].y))
		for i, a := range arcs {
			if i > 0 {
				z.LineTo(f(a[0].x), f(a[0].y))
			}
			z.CubeTo(f(a[1].x), f(a[1].y), f(a[2].x), f(a[2].y), f(a[3].x), f(a[3].y))
		}
		z.ClosePath()
		return
	}
	z.MoveTo(f(arcs[3][3].x), f(arcs[3][3].y))
	for i := 3; i >= 0; i-- {
		a := arcs[i]
		if i < 3 {
			z.LineTo(f(a[3].x), f(a[3].y))
		}
		z.CubeTo(f(a[2].x), f(a[2].y), f(a[1].x), f(a[1].y), f(a[0].x), f(a[0].y))
	}
	z.ClosePath()
}

func box(x0, y0, x1, y1 float64) image.Rectangle {
	return image.Rect(int(math.Floor(x0)), int(math.Floor(y0)), int(math.Ceil(x1)), int(math.Ceil(y1)))
}

// rrect fills a rounded rectangle; ring > 0 makes it an outline that wide.
func (s *Stage) rrect(x0, y0, x1, y1, rad, ring float64, c color.RGBA, clip image.Rectangle) {
	r := box(x0, y0, x1, y1)
	ox, oy := float64(r.Min.X), float64(r.Min.Y)
	s.shape(r, clip, c, func(z *vector.Rasterizer) {
		rounded(z, x0-ox, y0-oy, x1-ox, y1-oy, rad, false)
		if ring > 0 && x1-x0 > 2*ring && y1-y0 > 2*ring {
			rounded(z, x0-ox+ring, y0-oy+ring, x1-ox-ring, y1-oy-ring, rad-ring, true)
		}
	})
}

// stars: five, filled up to tenths (0-50), of size px from x (their left), y (their top)
func (s *Stage) stars(x, y, size, tenths int) {
	pts := [...]float64{50, 2, 64, 35, 99, 38, 72, 61, 81, 96, 50, 77, 19, 96, 28, 61, 1, 38, 36, 35}
	gap := size * 15 / 100
	for i := 0; i < 5; i++ {
		r := image.Rect(x+i*(size+gap), y, x+i*(size+gap)+size, y+size)
		path := func(z *vector.Rasterizer) {
			for j := 0; j < len(pts); j += 2 {
				px, py := float32(pts[j]*float64(size)/100), float32(pts[j+1]*float64(size)/100)
				if j == 0 {
					z.MoveTo(px, py)
				} else {
					z.LineTo(px, py)
				}
			}
			z.ClosePath()
		}
		s.shape(r, r, track, path)
		if k := math.Max(0, math.Min(1, float64(tenths)/10-float64(i))); k > 0 {
			s.shape(r, image.Rect(r.Min.X, r.Min.Y, r.Min.X+int(math.Round(k*float64(size))), r.Max.Y), gold, path)
		}
	}
}

// qr draws an address's code, dark on white with the quiet zone a camera needs, px a module, centred on x.
func (s *Stage) qr(x, y, px int, url string) int {
	m := QR(url)
	if m == nil {
		return 0
	}
	n := (len(m) + 8) * px
	x -= n / 2
	s.fill(image.Rect(x, y, x+n, y+n), white)
	for j, row := range m {
		for i, v := range row {
			if v {
				s.fill(image.Rect(x+(i+4)*px, y+(j+4)*px, x+(i+5)*px, y+(j+5)*px), bg)
			}
		}
	}
	return n
}

// commit converts what changed in a rectangle of the picture to the encoder's BT.709 video-range planes, in
// pieces of 32 pixels: a panel drawn again whole costs little where it looks the same.
func (s *Stage) commit(r image.Rectangle) {
	r = image.Rect(r.Min.X&^1, r.Min.Y&^1, (r.Max.X+1)&^1, (r.Max.Y+1)&^1).Intersect(s.img.Rect)
	if r.Empty() {
		return
	}
	for y := r.Min.Y; y < r.Max.Y; y += 2 { // two rows at a time: they share their colour samples
		for x := r.Min.X; x < r.Max.X; x += 32 {
			x1 := min(x+32, r.Max.X)
			a, b := s.img.PixOffset(x, y), s.img.PixOffset(x1, y)
			if !s.all && string(s.img.Pix[a:b]) == string(s.shadow.Pix[a:b]) &&
				string(s.img.Pix[a+s.img.Stride:b+s.img.Stride]) == string(s.shadow.Pix[a+s.img.Stride:b+s.img.Stride]) {
				continue
			}
			copy(s.shadow.Pix[a:b], s.img.Pix[a:b])
			copy(s.shadow.Pix[a+s.img.Stride:b+s.img.Stride], s.img.Pix[a+s.img.Stride:b+s.img.Stride])
			s.convert(image.Rect(x, y, x1, y+2))
		}
	}
	if r.Max.Y == H { // the rows that pad the last macroblocks
		f := s.E.Pic
		ys, cs := f.MW*16, f.MW*8
		for y := H; y < f.MH*16; y++ {
			copy(f.Y[y*ys:(y+1)*ys], f.Y[(H-1)*ys:H*ys])
		}
		for y := H / 2; y < f.MH*8; y++ {
			copy(f.Cb[y*cs:(y+1)*cs], f.Cb[(H/2-1)*cs:H/2*cs])
			copy(f.Cr[y*cs:(y+1)*cs], f.Cr[(H/2-1)*cs:H/2*cs])
		}
	}
}

func (s *Stage) convert(r image.Rectangle) {
	s.E.Touch(r.Min.X, r.Min.Y, r.Max.X, r.Max.Y)
	f := s.E.Pic
	ys, cs := f.MW*16, f.MW*8
	var lr, lg, lb uint8
	ly, lu, lv := yuv(0, 0, 0)
	for y := r.Min.Y; y < r.Max.Y; y++ {
		p := s.img.Pix[y*s.img.Stride+r.Min.X*4:]
		yo, co := y*ys, y/2*cs
		for x := r.Min.X; x < r.Max.X; x, p = x+1, p[4:] {
			if p[0] != lr || p[1] != lg || p[2] != lb {
				lr, lg, lb = p[0], p[1], p[2]
				ly, lu, lv = yuv(int(lr), int(lg), int(lb))
			}
			f.Y[yo+x] = ly
			if x&1 == 0 && y&1 == 0 {
				f.Cb[co+x/2], f.Cr[co+x/2] = lu, lv
			}
		}
	}
}

func yuv(r, g, b int) (y, u, v uint8) {
	return uint8((11966*r+40254*g+4064*b+32768)>>16 + 16),
		uint8((-6596*r-22189*g+28784*b+32768)>>16 + 128),
		uint8((28784*r-26145*g-2639*b+32768)>>16 + 128)
}

// panel redraws a part of the picture when what it shows (key) has changed.
func (s *Stage) panel(name string, r image.Rectangle, key string, paint func()) {
	if k, ok := s.keys[name]; ok && k == key {
		return
	}
	s.keys[name] = key
	s.fill(r, bg)
	paint()
	s.commit(r)
}

// Draw brings the picture to t seconds into the song.
func (s *Stage) Draw(t float64, sc Scene) {
	mode := "lyrics"
	if sc.Card != nil {
		mode = "card"
	} else if sc.Note != "" {
		mode = "note"
	}
	lane := sc.Lane != nil && mode == "lyrics"
	corner := sc.Join != "" && (sc.Card == nil || sc.Card.Invite == "")
	if l := fmt.Sprint(mode, lane, corner); l != s.layout { // start from a clean picture
		first := s.layout == ""
		s.layout = l
		clear(s.keys)
		s.fill(s.img.Rect, bg)
		s.all = first
		s.commit(s.img.Rect)
		s.all = false
		s.scale, s.lyrX, s.lyrY = 4, (W-288*4)/2, 176
		if lane {
			s.scale, s.lyrX, s.lyrY = 3, (W-288*3)/2, 384
		}
		s.blank = true
	}
	lyrBottom := s.lyrY + 192*s.scale

	s.header(sc)
	if lane {
		r := image.Rect(0, headH, W, laneY1)
		l := *sc.Lane
		cur := -1
		if l.On && l.Cursor >= 0 {
			cur = int(math.Round(laneX(&l, l.Cursor)))
		}
		l.Cursor = float64(cur)
		s.panel("lane", r, fmt.Sprint(l), func() { s.lane(r, sc.Lane, cur) })
	}
	switch mode {
	case "lyrics":
		s.lyrics(t)
	case "card":
		s.panel("card", image.Rect(0, headH, W, footY), fmt.Sprint(*sc.Card), func() { s.card(sc.Card) })
		if corner {
			delete(s.keys, "corner") // drawn over
		}
	case "note":
		s.panel("note", image.Rect(0, headH, cornerX, cornerY), sc.Note, func() {
			s.text(s.face(34, false), (s.lyrX+W-s.lyrX)/2, (headH+cornerY)/2, W-2*s.lyrX, dim, sc.Note, centre)
		})
	}
	if mode == "lyrics" {
		s.meter(image.Rect(0, lyrBottom, cornerX, footY), sc)
	}
	s.panel("next", image.Rect(0, footY, cornerX, H), fmt.Sprint(sc.Next), func() {
		x, end := 48, cornerX-48
		for _, g := range sc.Next {
			if g.Text == "" || x >= end {
				continue
			}
			x += s.text(s.face(28, g.Bold), x, footY+44, end-x, col(g.Col), g.Text, left) + 17
		}
	})
	if corner {
		s.panel("corner", image.Rect(cornerX, cornerY, W, H), sc.Join, func() {
			cx := (cornerX + W) / 2
			s.qr(cx, cornerY+12, 8, sc.Join)
			s.text(s.face(26, true), cx, cornerY+312, W-cornerX-16, ink, "Scan to join", centre)
			s.text(s.face(22, false), cx, cornerY+346, W-cornerX-16, dim, trimHTTP(sc.Join), centre)
		})
	}
}

func trimHTTP(u string) string {
	if len(u) > 7 && u[:7] == "http://" {
		return u[7:]
	}
	return u
}

func (s *Stage) header(sc Scene) {
	prog := -1
	if sc.Prog >= 0 {
		prog = int(math.Round(math.Min(1, sc.Prog) * 336))
	}
	s.panel("id", image.Rect(0, 0, 800, headH), fmt.Sprint(sc.Who, "|", sc.Title, "|", prog, sc.Left), func() {
		s.text(s.face(52, true), 48, 66, 720, cyan, sc.Who, left)
		s.text(s.face(30, false), 48, 106, 720, dim, sc.Title, left)
		if prog >= 0 {
			s.rrect(48, 125, 384, 134, 4.5, 0, track, s.img.Rect)
			if prog > 0 {
				s.rrect(48, 125, float64(48+prog), 134, 4.5, 0, mix(cyan, bg, 0.75), s.img.Rect)
			}
			s.text(s.face(24, false), 404, 138, 200, dim, sc.Left, left)
		}
	})
	wait := -1
	if sc.Wait >= 0 && sc.Say != "" {
		wait = int(math.Round(math.Min(1, sc.Wait) * 336))
	}
	c := col(sc.SayCol)
	s.panel("say", image.Rect(800, 0, 1400, 100), fmt.Sprint(sc.Say, "|", sc.SayCol, sc.Big), func() {
		size := 54
		if sc.Big {
			size = 70
		}
		s.text(s.face(size, true), 1100, 84, 590, c, sc.Say, centre)
	})
	s.panel("wait", image.Rect(800, 100, 1400, headH), fmt.Sprint(wait, sc.SayCol), func() {
		if wait >= 0 {
			s.rrect(932, 104, 1268, 111, 3.5, 0, track, s.img.Rect)
			if wait > 0 {
				s.rrect(932, 104, float64(932+wait), 111, 3.5, 0, c, s.img.Rect)
			}
		}
	})
	s.panel("score", image.Rect(1400, 0, W, headH), fmt.Sprint(sc.Score, sc.Stars, sc.Beat, sc.Duel, sc.DuelPts, sc.DuelOn), func() {
		if len(sc.Duel) == 2 {
			x := W - 48
			for i := 1; i >= 0; i-- {
				pts := "–"
				if sc.DuelPts[i] >= 0 {
					pts = strconv.Itoa(sc.DuelPts[i])
				}
				c := sides[i]
				if sc.DuelOn != i {
					c = mix(c, bg, 0.5)
				}
				fn, fp := s.face(34, true), s.face(46, true)
				nw := min(s.measure(fn, sc.Duel[i]), 150)
				pw := max(s.measure(fp, pts), 30)
				x0 := x - 20 - pw - 14 - nw - 20
				if sc.DuelOn == i {
					s.rrect(float64(x0), 40, float64(x), 118, 12, 4, c, s.img.Rect)
				}
				s.text(fn, x0+20, 92, nw, c, sc.Duel[i], left)
				s.text(fp, x-20, 96, pw, c, pts, right)
				x = x0 - 16
			}
			return
		}
		if sc.Score < 0 {
			return
		}
		s.text(s.face(76, true), W-48, 72, 400, pink, strconv.Itoa(sc.Score), right)
		s.stars(W-48-5*30-4*4, 84, 30, sc.Stars)
		s.text(s.face(24, false), W-48, 144, 480, dim, sc.Beat, right)
	})
}

func laneX(l *Lane, ms float64) float64 {
	side := W * 0.04
	return side + (ms-l.T0)/l.Span*(W-2*side)
}

// lane draws the notes of the line being sung (as NoteLane.draw in notes.js); cur: the cursor's x, -1 none.
func (s *Stage) lane(r image.Rectangle, l *Lane, cur int) {
	if !l.On || l.Notes == nil {
		return
	}
	w, h := float64(r.Dx()), float64(r.Dy())
	oy := float64(r.Min.Y)
	side := w * 0.04
	span := l.Hi - l.Lo
	bar := math.Max(8, math.Min(h/7, h/(span+1)*1.7))
	X := func(t float64) float64 { return laneX(l, t) }
	Y := func(row float64) float64 {
		row = math.Max(l.Lo, math.Min(l.Hi, row))
		return oy + h - bar/2 - 2 - (row-l.Lo)/span*(h-bar-4)
	}
	for row := math.Ceil(l.Lo); row <= l.Hi; row += 2 {
		y := int(math.Round(Y(row)))
		s.fill(image.Rect(int(side), y, int(w-side), y+1), gridC)
	}
	pill := func(a, b, row, tall, ring float64, c color.RGBA, clip image.Rectangle) {
		x := X(a)
		ww := math.Max(tall, X(b)-x-2)
		s.rrect(x, Y(row)-tall/2, x+ww, Y(row)+tall/2, tall/2, ring, c, clip)
	}
	for _, n := range l.Notes {
		c := noteC
		switch n.Kind {
		case 1:
			c = goldC
		case 2:
			c = freeC
		}
		pill(n.T0, n.T1, n.Row, bar, 0, c, r)
		hc := cyan
		if n.Kind == 1 {
			hc = gold
		}
		for _, p := range n.Hits {
			x0, x1 := X(p[0]), math.Max(X(p[0])+1, X(p[1]))
			pill(n.T0, n.T1, n.Row, bar, 0, hc, image.Rect(int(math.Floor(x0)), r.Min.Y, int(math.Ceil(x1)), r.Max.Y))
		}
		if n.Kind == 1 || n.Whole {
			oc := gold
			if n.Whole {
				oc = ink
			}
			pill(n.T0, n.T1, n.Row, bar, math.Max(2, bar/10), oc, r)
		}
	}
	for _, p := range l.Off {
		if p[1]-p[0] > 70 {
			pill(p[0], p[1], p[2], bar*0.4, 0, pink, r)
		}
	}
	if cur >= 0 {
		s.fill(image.Rect(cur-1, r.Min.Y, cur+2, r.Max.Y), ink)
	}
	if l.Praise != "" {
		p := s.outlined(l.Praise)
		x, y := int(w-side)-p.Rect.Dx(), r.Min.Y+(r.Dy()-p.Rect.Dy())/2
		draw.Draw(s.img, image.Rect(x, y, x+p.Rect.Dx(), y+p.Rect.Dy()), p, image.Point{}, draw.Over)
	}
}

// outlined is praise in gold, outlined in the background's colour, kept for the next time.
func (s *Stage) outlined(t string) *image.RGBA {
	if p := s.cache[t]; p != nil {
		return p
	}
	f := s.face(64, true)
	w, m := s.measure(f, t), f.Metrics()
	asc, desc := m.Ascent.Ceil(), m.Descent.Ceil()
	p := image.NewRGBA(image.Rect(0, 0, w+8, asc+desc+8))
	for _, d := range [][2]int{{-4, 0}, {4, 0}, {0, -4}, {0, 4}, {-3, -3}, {3, 3}, {-3, 3}, {3, -3}, {0, 0}} {
		c := bg
		if d == [2]int{} {
			c = gold
		}
		dr := font.Drawer{Dst: p, Src: image.NewUniform(c), Face: f, Dot: fixed.P(4+d[0], 4+asc+d[1])}
		dr.DrawString(t)
	}
	if len(s.cache) > 16 {
		clear(s.cache)
	}
	s.cache[t] = p
	return p
}

func (s *Stage) meter(r image.Rectangle, sc Scene) {
	g := -1
	if sc.Meter && sc.Bar {
		g = int(math.Round(math.Max(0, math.Min(1, sc.Gauge)) * 860))
	}
	y := (r.Min.Y+r.Max.Y)/2 + 9
	f := s.face(26, false)
	s.panel("label", image.Rect(0, r.Min.Y, 250, r.Max.Y), fmt.Sprint(sc.Meter, sc.Label), func() {
		if sc.Meter {
			s.text(f, 48, y, 200, dim, sc.Label, left)
		}
	})
	s.panel("gauge", image.Rect(250, r.Min.Y, 1130, r.Max.Y), fmt.Sprint(g, sc.Good, sc.On), func() {
		if g < 0 {
			return
		}
		by := float64(y - 19)
		s.rrect(260, by, 1120, by+20, 10, 0, raise, s.img.Rect)
		c := pink
		if sc.Good {
			c = cyan
		}
		if !sc.On {
			c = mix(c, raise, 0.4)
		}
		if g > 0 {
			s.rrect(260, by, float64(260+g), by+20, 10, 0, c, s.img.Rect)
		}
	})
	s.panel("stats", image.Rect(1130, r.Min.Y, cornerX, r.Max.Y), fmt.Sprint(sc.Meter, sc.Stats), func() {
		if sc.Meter {
			s.text(f, cornerX-48, y, cornerX-48-1140, dim, sc.Stats, right)
		}
	})
}

// card: the last song's score, the guests' invitation and the best so far, side by side and centred.
func (s *Stage) card(c *Card) {
	const resW, topW, invW, gap = 640, 420, 520, 100
	var widths []int
	if c.Result {
		widths = append(widths, resW)
	} else if c.Invite != "" {
		widths = append(widths, invW)
	}
	if len(c.Tops) > 0 {
		widths = append(widths, topW)
	}
	total := -gap
	for _, w := range widths {
		total += w + gap
	}
	x := W/2 - total/2
	mid := (headH + footY) / 2
	if c.Result {
		cx := x + resW/2
		y := mid - 210
		wc := cyan
		if c.Side >= 0 {
			wc = sides[c.Side&1]
		}
		s.text(s.face(56, true), cx, y, resW, wc, c.Who, centre)
		s.text(s.face(200, true), cx, y+200, resW, pink, strconv.Itoa(c.Pts), centre)
		s.stars(cx-(5*72+4*10)/2, y+232, 72, c.Stars)
		s.text(s.face(34, false), cx, y+360, resW, ink, c.Say, centre)
		s.text(s.face(28, false), cx, y+408, resW, dim, c.Stats, centre)
		x += resW + gap
	} else if c.Invite != "" {
		cx := x + invW/2
		n := s.qr(cx, mid-300, 14, c.Invite)
		s.text(s.face(40, true), cx, mid-300+n+56, invW, ink, "Scan to pick a song", centre)
		s.text(s.face(28, false), cx, mid-300+n+100, invW, dim, trimHTTP(c.Invite), centre)
		x += invW + gap
	}
	if len(c.Tops) > 0 {
		y := mid - (len(c.Tops)*78+56)/2 + 36
		s.text(s.face(36, true), x, y, topW, ink, "Best so far", left)
		y += 30
		for _, t := range c.Tops {
			p := strconv.Itoa(t.Score)
			fp := s.face(30, true)
			pw := s.measure(fp, p)
			s.text(fp, x, y+36, topW-pw-24, ink, t.Who, left)
			s.text(fp, x+topW, y+36, pw, pink, p, right)
			s.text(s.face(24, false), x, y+66, topW, dim, t.Song, left)
			y += 78
		}
	}
}

func (s *Stage) lyrics(t float64) {
	f := s.scale
	if s.blank {
		s.blank = false
		r := image.Rect(s.lyrX, s.lyrY, s.lyrX+288*f, s.lyrY+192*f)
		s.fill(r, bg)
		s.commit(r)
		if s.song != nil {
			s.song.all()
		}
	}
	c := s.song
	if c == nil {
		return
	}
	c.Seek(t)
	if c.x1 == 0 {
		return
	}
	// what changed, in the visible picture, and the 2 px its corners can reach
	x0, y0 := max(c.x0-6-c.hoff-2, 0), max(c.y0-12-c.voff-2, 0)
	x1, y1 := min(c.x1-6-c.hoff+2, 288), min(c.y1-12-c.voff+2, 192)
	c.x0, c.y0, c.x1, c.y1 = 0, 0, 0, 0
	if x0 >= x1 || y0 >= y1 {
		return
	}
	// 2 px more as context for the scaler
	w, h := x1-x0+4, y1-y0+4
	src := make([]uint8, w*h)
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			src[y*w+x] = c.at(x0-2+x, y0-2+y)
		}
	}
	var big []uint8
	if f == 4 {
		big = scale2x(scale2x(src, w, h), w*2, h*2)
	} else {
		big = scale3x(src, w, h)
	}
	for y := 0; y < (h-4)*f; y++ {
		o := s.img.PixOffset(s.lyrX+x0*f, s.lyrY+y0*f+y)
		row := big[(y+2*f)*w*f+2*f:]
		for x := 0; x < (w-4)*f; x++ {
			p := c.pal[row[x]]
			q := s.img.Pix[o+x*4 : o+x*4+3 : o+x*4+4]
			q[0], q[1], q[2] = p[0], p[1], p[2]
		}
	}
	s.commit(image.Rect(s.lyrX+x0*f, s.lyrY+y0*f, s.lyrX+x1*f, s.lyrY+y1*f))
}
