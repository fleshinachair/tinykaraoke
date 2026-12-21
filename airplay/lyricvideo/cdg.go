// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

// CDG decodes a CD+G stream (as src/dsp/cdg.c).
type CDG struct {
	Data       []byte
	px         [216][300]uint8
	pal        [16][3]uint8
	hoff, voff int
	pkt        int
	x0, y0     int // what has changed since Take
	x1, y1     int
	palNew     bool
}

func (c *CDG) reset() {
	d := c.Data
	*c = CDG{Data: d}
	c.all()
}
func (c *CDG) all() { c.x0, c.y0, c.x1, c.y1 = 0, 0, 300, 216 }
func (c *CDG) touch(x, y, w, h int) {
	if c.x1 == 0 {
		c.x0, c.y0, c.x1, c.y1 = x, y, x+w, y+h
		return
	}
	c.x0, c.y0, c.x1, c.y1 = min(c.x0, x), min(c.y0, y), max(c.x1, x+w), max(c.y1, y+h)
}

// Seek runs the stream to a time in seconds.
func (c *CDG) Seek(t float64) {
	to := min(int(t*300), len(c.Data)/24)
	if to < c.pkt {
		c.reset()
	}
	for ; c.pkt < to; c.pkt++ {
		p := c.Data[c.pkt*24:]
		if p[0]&63 != 9 {
			continue
		}
		d := p[4:20]
		switch op := p[1] & 63; op {
		case 1:
			for y := range c.px {
				for x := range c.px[y] {
					c.px[y][x] = d[0] & 15
				}
			}
			c.all()
		case 2:
			for y := range c.px {
				for x := range c.px[y] {
					if y < 12 || y >= 204 || x < 6 || x >= 294 {
						c.px[y][x] = d[0] & 15
					}
				}
			}
		case 6, 38:
			row, col := int(d[2]&31), int(d[3]&63)
			if row >= 18 || col >= 50 {
				continue
			}
			for y := 0; y < 12; y++ {
				for x := 0; x < 6; x++ {
					v := d[0] & 15
					if d[4+y]>>(5-x)&1 != 0 {
						v = d[1] & 15
					}
					if op == 38 {
						c.px[row*12+y][col*6+x] ^= v
					} else {
						c.px[row*12+y][col*6+x] = v
					}
				}
			}
			c.touch(col*6, row*12, 6, 12)
		case 20, 24:
			h, v := int(d[1]&63), int(d[2]&63)
			c.hoff, c.voff = min(h&7, 5), min(v&15, 11)
			dx, dy := [4]int{0, 6, -6, 0}[h>>4], [4]int{0, 12, -12, 0}[v>>4]
			old := c.px
			for y := 0; y < 216; y++ {
				for x := 0; x < 300; x++ {
					sx, sy := x-dx, y-dy
					if op == 20 && (sx < 0 || sx >= 300 || sy < 0 || sy >= 216) {
						c.px[y][x] = d[0] & 15
					} else {
						c.px[y][x] = old[(sy+216)%216][(sx+300)%300]
					}
				}
			}
			c.all()
		case 30, 31:
			for i := 0; i < 8; i++ {
				a, b := d[2*i]&63, d[2*i+1]&63
				rgb := [3]uint8{(a >> 2) * 17, (a&3<<2 | b>>4) * 17, (b & 15) * 17}
				if q := &c.pal[i+int(op-30)*8]; *q != rgb {
					*q = rgb
					c.palNew = true
				}
			}
		}
	}
	if c.palNew {
		c.palNew = false
		c.all()
	}
}

func (c *CDG) at(x, y int) uint8 { // in the visible 288 x 192
	x, y = min(max(x, 0), 287)+6+c.hoff, min(max(y, 0), 191)+12+c.voff
	return c.px[min(y, 215)][min(x, 299)]
}

// scale2x doubles an index picture, rounding the corners of its edges.
func scale2x(src []uint8, w, h int) []uint8 {
	out := make([]uint8, w*h*4)
	g := func(x, y int) uint8 { return src[min(max(y, 0), h-1)*w+min(max(x, 0), w-1)] }
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			p, u, d, l, r := g(x, y), g(x, y-1), g(x, y+1), g(x-1, y), g(x+1, y)
			a, b, cc, dd := p, p, p, p
			if u != d && l != r {
				if l == u {
					a = l
				}
				if u == r {
					b = r
				}
				if l == d {
					cc = l
				}
				if d == r {
					dd = r
				}
			}
			o := y*4*w + x*2
			out[o], out[o+1], out[o+2*w], out[o+2*w+1] = a, b, cc, dd
		}
	}
	return out
}

// scale3x triples an index picture, as scale2x does (AdvMAME3x).
func scale3x(src []uint8, w, h int) []uint8 {
	out := make([]uint8, w*h*9)
	g := func(x, y int) uint8 { return src[min(max(y, 0), h-1)*w+min(max(x, 0), w-1)] }
	W := w * 3
	for y := 0; y < h; y++ {
		for x := 0; x < w; x++ {
			a, b, c := g(x-1, y-1), g(x, y-1), g(x+1, y-1)
			d, e, f := g(x-1, y), g(x, y), g(x+1, y)
			gg, hh, i := g(x-1, y+1), g(x, y+1), g(x+1, y+1)
			o := [9]uint8{e, e, e, e, e, e, e, e, e}
			if b != hh && d != f {
				if d == b {
					o[0] = d
				}
				if (d == b && e != c) || (b == f && e != a) {
					o[1] = b
				}
				if b == f {
					o[2] = f
				}
				if (d == b && e != gg) || (d == hh && e != a) {
					o[3] = d
				}
				if (b == f && e != i) || (hh == f && e != c) {
					o[5] = f
				}
				if d == hh {
					o[6] = d
				}
				if (d == hh && e != i) || (hh == f && e != gg) {
					o[7] = hh
				}
				if hh == f {
					o[8] = f
				}
			}
			p := y*3*W + x*3
			copy(out[p:p+3], o[0:3])
			copy(out[p+W:p+W+3], o[3:6])
			copy(out[p+2*W:p+2*W+3], o[6:9])
		}
	}
	return out
}
