// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

import (
	"image"
	"image/color"
	"image/draw"
	"strconv"

	"golang.org/x/image/font"
	"golang.org/x/image/font/gofont/gobold"
	"golang.org/x/image/font/gofont/goregular"
	"golang.org/x/image/font/opentype"
	"golang.org/x/image/math/fixed"
)

// Info is what the picture shows around the lyrics.
type Info struct {
	Who, Title, Say, Next, Join string
	Score                       int // -1 none yet
}

const (
	W, H  = 1920, 1080
	headH = 144
	footY = 1008
	lyrW  = 288 * 4
	lyrH  = 192 * 4
	lyrX  = (W - lyrW) / 2 // both on the edge of a macroblock
	lyrY  = 192
)

var (
	bg     = color.RGBA{11, 10, 16, 255}
	ink    = color.RGBA{243, 240, 250, 255}
	dim    = color.RGBA{168, 160, 190, 255}
	pink   = color.RGBA{255, 61, 148, 255}
	cyan   = color.RGBA{62, 224, 255, 255}
	footBg = color.RGBA{22, 20, 31, 255}
)

// Stage draws the TV picture into an encoder's frame, touching only what changed.
type Stage struct {
	E     *Encoder
	song  *CDG // nil: none
	img   *image.RGBA
	last  Info
	faces map[string]font.Face
	first bool
	blank bool // the lyrics' place has to be cleared
}

func NewStage() *Stage {
	s := &Stage{E: NewEncoder(W, H), img: image.NewRGBA(image.Rect(0, 0, W, H)), first: true, blank: true, faces: map[string]font.Face{}}
	for n, v := range map[string]struct {
		ttf  []byte
		size float64
	}{"who": {gobold.TTF, 52}, "text": {goregular.TTF, 30}, "score": {gobold.TTF, 76}} {
		f, err := opentype.Parse(v.ttf)
		if err == nil {
			s.faces[n], err = opentype.NewFace(f, &opentype.FaceOptions{Size: v.size, DPI: 72, Hinting: font.HintingFull})
		}
		if err != nil {
			panic(err) // the fonts are built in
		}
	}
	return s
}

// SetSong takes a disc; with none the lyrics' place invites to pick a song.
func (s *Stage) SetSong(cdg []byte) {
	s.song = nil
	if len(cdg) >= 24 {
		s.song = &CDG{Data: cdg}
		s.song.reset()
	}
	s.blank = true
}

func (s *Stage) fill(r image.Rectangle, c color.RGBA) {
	draw.Draw(s.img, r, image.NewUniform(c), image.Point{}, draw.Src)
}

// text at a baseline; right-aligned when x is negative. Shortened to fit width.
func (s *Stage) text(face string, x, y, width int, c color.RGBA, t string) {
	f := s.faces[face]
	if font.MeasureString(f, t).Ceil() > width {
		r := []rune(t)
		for len(r) > 0 && font.MeasureString(f, string(r)+"…").Ceil() > width {
			r = r[:len(r)-1]
		}
		t = string(r) + "…"
	}
	if x < 0 {
		x = -x - font.MeasureString(f, t).Ceil()
	}
	d := font.Drawer{Dst: s.img, Src: image.NewUniform(c), Face: f, Dot: fixed.P(x, y)}
	d.DrawString(t)
}

// commit converts a rectangle of the picture to the encoder's BT.709 video-range planes.
func (s *Stage) commit(r image.Rectangle) {
	r = image.Rect(r.Min.X&^1, r.Min.Y&^1, (r.Max.X+1)&^1, (r.Max.Y+1)&^1).Intersect(s.img.Rect)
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
	if r.Max.Y == H { // the rows that pad the last macroblocks
		for y := H; y < f.MH*16; y++ {
			copy(f.Y[y*ys:(y+1)*ys], f.Y[(H-1)*ys:H*ys])
		}
		for y := H / 2; y < f.MH*8; y++ {
			copy(f.Cb[y*cs:(y+1)*cs], f.Cb[(H/2-1)*cs:H/2*cs])
			copy(f.Cr[y*cs:(y+1)*cs], f.Cr[(H/2-1)*cs:H/2*cs])
		}
	}
}

func yuv(r, g, b int) (y, u, v uint8) {
	return uint8((11966*r+40254*g+4064*b+32768)>>16 + 16),
		uint8((-6596*r-22189*g+28784*b+32768)>>16 + 128),
		uint8((28784*r-26145*g-2639*b+32768)>>16 + 128)
}

// Draw brings the picture to t seconds into the song.
func (s *Stage) Draw(t float64, in Info) {
	if s.first {
		s.first = false
		s.fill(s.img.Rect, bg)
		s.fill(image.Rect(0, footY, W, H), footBg)
		s.commit(s.img.Rect)
		s.last = Info{Score: -2}
	}
	if in.Who != s.last.Who || in.Title != s.last.Title || in.Say != s.last.Say || in.Score != s.last.Score {
		r := image.Rect(0, 0, W, headH)
		s.fill(r, bg)
		s.text("who", 48, 70, 1150, cyan, in.Who)
		s.text("text", 48, 118, 1150, dim, in.Title)
		s.text("who", -(W - 260), 86, 420, ink, in.Say)
		if in.Score >= 0 {
			s.text("score", -(W - 48), 92, 300, pink, strconv.Itoa(in.Score))
		}
		s.commit(r)
	}
	if in.Next != s.last.Next || in.Join != s.last.Join {
		r := image.Rect(0, footY, W, H)
		s.fill(r, footBg)
		s.text("text", 48, footY+46, 1200, dim, in.Next)
		s.text("text", -(W - 48), footY+46, 600, dim, in.Join)
		s.commit(r)
		if s.song == nil && in.Join != s.last.Join {
			s.blank = true
		}
	}
	s.last = in
	s.lyrics(t)
}

func (s *Stage) lyrics(t float64) {
	if s.blank {
		s.blank = false
		r := image.Rect(lyrX, lyrY, lyrX+lyrW, lyrY+lyrH)
		s.fill(r, bg)
		if s.song == nil {
			s.text("score", lyrX, lyrY+lyrH/2, lyrW, ink, "Pick a song!")
			s.text("text", lyrX, lyrY+lyrH/2+64, lyrW, dim, s.last.Join)
		}
		s.commit(r)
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
	big := scale2x(scale2x(src, w, h), w*2, h*2)
	for y := 0; y < (h-4)*4; y++ {
		o := s.img.PixOffset(lyrX+x0*4, lyrY+y0*4+y)
		row := big[(y+8)*w*4+8:]
		for x := 0; x < (w-4)*4; x++ {
			p := c.pal[row[x]]
			q := s.img.Pix[o+x*4 : o+x*4+3 : o+x*4+4]
			q[0], q[1], q[2] = p[0], p[1], p[2]
		}
	}
	s.commit(image.Rect(lyrX+x0*4, lyrY+y0*4, lyrX+x1*4, lyrY+y1*4))
}
