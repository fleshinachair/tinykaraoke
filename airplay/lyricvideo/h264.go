// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

// Package lyricvideo draws karaoke lyrics and encodes them as H.264 with next to no work: lyrics are
// flat colour that hardly changes, so a macroblock is either "as before" (P_Skip), a copy of its left or
// top neighbour's edge (Intra 16x16, no residual), or sent as plain samples (I_PCM). No transform, no
// motion search, no quantiser: lossless, and cheap enough for a small ARM core beside the audio.
package lyricvideo

import "bytes"

type bitw struct {
	b   []byte
	cur uint64
	n   uint
}

func (w *bitw) u(v uint32, n uint) {
	w.cur = w.cur<<n | uint64(v)
	w.n += n
	for w.n >= 8 {
		w.n -= 8
		w.b = append(w.b, byte(w.cur>>w.n))
	}
}

func (w *bitw) ue(v uint32) {
	v++
	n := uint(0)
	for x := v; x > 1; x >>= 1 {
		n++
	}
	w.u(0, n)
	w.u(v, n+1)
}

func (w *bitw) trail() {
	w.u(1, 1)
	w.align()
}

func (w *bitw) align() {
	if w.n > 0 {
		w.u(0, 8-w.n)
	}
}

// Frame is a 4:2:0 picture, its planes padded to whole macroblocks.
type Frame struct {
	MW, MH    int
	Y, Cb, Cr []byte
}

func newFrame(w, h int) *Frame {
	mw, mh := (w+15)/16, (h+15)/16
	return &Frame{mw, mh, make([]byte, mw*mh*256), make([]byte, mw*mh*64), make([]byte, mw*mh*64)}
}

// Encoder keeps the last picture sent, to see what has changed.
type Encoder struct {
	W, H     int
	Pic      *Frame // draw here, then Encode
	prev     *Frame
	dirty    []bool // macroblocks drawn on since the last picture
	pcm      []bool // this picture's macroblocks sent as samples (for the neighbours' coefficient counts)
	frameNum uint32
	idr      uint32
	started  bool
	w        bitw
	Stats    struct{ Skip, Copy, PCM int } // of the last picture
}

func NewEncoder(w, h int) *Encoder {
	e := &Encoder{W: w, H: h, Pic: newFrame(w, h), prev: newFrame(w, h)}
	e.pcm = make([]bool, e.Pic.MW*e.Pic.MH)
	e.dirty = make([]bool, len(e.pcm))
	return e
}

// Touch says these pixels were drawn on.
func (e *Encoder) Touch(x0, y0, x1, y1 int) {
	for y := y0 / 16; y*16 < y1 && y < e.Pic.MH; y++ {
		for x := x0 / 16; x*16 < x1 && x < e.Pic.MW; x++ {
			e.dirty[y*e.Pic.MW+x] = true
		}
	}
}

func nal(out []byte, hdr byte, rbsp []byte) []byte {
	out = append(out, 0, 0, 0, 1, hdr)
	zeros := 0
	for _, b := range rbsp {
		if zeros >= 2 && b <= 3 {
			out = append(out, 3)
			zeros = 0
		}
		out = append(out, b)
		if b == 0 {
			zeros++
		} else {
			zeros = 0
		}
	}
	return out
}

func (e *Encoder) params(out []byte) []byte {
	var s bitw
	s.b = append(s.b, 66, 0xC0, 40) // constrained baseline, level 4.0
	s.ue(0)
	s.ue(4) // frame_num: 8 bits
	s.ue(2) // output order is decoding order
	s.ue(1)
	s.u(0, 1)
	s.ue(uint32(e.Pic.MW - 1))
	s.ue(uint32(e.Pic.MH - 1))
	s.u(1, 1) // frames only
	s.u(1, 1)
	cx, cy := e.Pic.MW*16-e.W, e.Pic.MH*16-e.H
	if cx|cy != 0 {
		s.u(1, 1)
		s.ue(0)
		s.ue(uint32(cx / 2))
		s.ue(0)
		s.ue(uint32(cy / 2))
	} else {
		s.u(0, 1)
	}
	s.u(1, 1) // VUI
	s.u(0, 1)
	s.u(0, 1)
	s.u(1, 1) // BT.709, video range
	s.u(5, 3)
	s.u(0, 1)
	s.u(1, 1)
	s.u(1, 8)
	s.u(1, 8)
	s.u(1, 8)
	s.u(0, 1)
	s.u(0, 1) // timing
	s.u(0, 1)
	s.u(0, 1)
	s.u(0, 1)
	s.u(1, 1) // nothing is reordered: show each picture at once
	s.u(1, 1)
	s.ue(0)
	s.ue(0)
	s.ue(10)
	s.ue(10)
	s.ue(0)
	s.ue(1)
	s.trail()
	out = nal(out, 0x67, s.b)
	var p bitw
	p.ue(0)
	p.ue(0)
	p.u(0, 2)
	p.ue(0)
	p.ue(0)
	p.ue(0)
	p.u(0, 3)
	p.ue(0)
	p.ue(0)
	p.ue(0)
	p.u(1, 1) // the deblocking filter can be switched off
	p.u(0, 2)
	p.trail()
	return nal(out, 0x68, p.b)
}

func same(a, b []byte, off, stride, w, h int) bool {
	for y := 0; y < h; y++ {
		if !bytes.Equal(a[off:off+w], b[off:off+w]) {
			return false
		}
		off += stride
	}
	return true
}

// does every row repeat the sample to its left / every column the sample above it?
func fromLeft(p []byte, off, stride, n int) bool {
	for y := 0; y < n; y++ {
		v := p[off-1]
		for _, q := range p[off : off+n] {
			if q != v {
				return false
			}
		}
		off += stride
	}
	return true
}

func fromTop(p []byte, off, stride, n int) bool {
	top := p[off-stride : off-stride+n]
	for y := 0; y < n; y++ {
		if !bytes.Equal(p[off:off+n], top) {
			return false
		}
		off += stride
	}
	return true
}

// Encode returns the next picture as an Annex B access unit. key sends a whole one.
func (e *Encoder) Encode(key bool) []byte {
	if !e.started {
		key, e.started = true, true
	}
	var out []byte
	f, mw := e.Pic, e.Pic.MW
	ys, cs := mw*16, mw*8
	w := &e.w
	w.b, w.cur, w.n = w.b[:0], 0, 0
	w.ue(0)
	if key {
		e.frameNum = 0
		w.ue(7)
	} else {
		w.ue(5)
	}
	w.ue(0)
	w.u(e.frameNum, 8)
	if key {
		w.ue(e.idr)
		e.idr = (e.idr + 1) & 1
		w.u(0, 2)
	} else {
		w.u(0, 1)
		w.u(0, 1)
		w.u(0, 1)
	}
	w.ue(0)
	w.ue(1) // no deblocking: what is sent is what shows
	e.Stats.Skip, e.Stats.Copy, e.Stats.PCM = 0, 0, 0
	run, base := uint32(0), uint32(5)
	if key {
		base = 0
	}
	for my := 0; my < f.MH; my++ {
		for mx := 0; mx < mw; mx++ {
			i := my*mw + mx
			yo, co := my*16*ys+mx*16, my*8*cs+mx*8
			e.pcm[i] = false
			if !key {
				if !e.dirty[i] || same(f.Y, e.prev.Y, yo, ys, 16, 16) && same(f.Cb, e.prev.Cb, co, cs, 8, 8) && same(f.Cr, e.prev.Cr, co, cs, 8, 8) {
					run++
					e.Stats.Skip++
					continue
				}
				w.ue(run)
				run = 0
			}
			luma, chroma := -1, uint32(0)
			if mx > 0 && fromLeft(f.Y, yo, ys, 16) {
				luma = 1
			} else if my > 0 && fromTop(f.Y, yo, ys, 16) {
				luma = 0
			}
			if luma >= 0 {
				if mx > 0 && fromLeft(f.Cb, co, cs, 8) && fromLeft(f.Cr, co, cs, 8) {
					chroma = 1
				} else if my > 0 && fromTop(f.Cb, co, cs, 8) && fromTop(f.Cr, co, cs, 8) {
					chroma = 2
				} else {
					luma = -1
				}
			}
			if luma >= 0 {
				e.Stats.Copy++
				w.ue(base + 1 + uint32(luma))
				w.ue(chroma)
				w.ue(0) // QP as it was
				// "no coefficients", in the code the neighbours' counts pick
				nc, have := 0, 0
				if mx > 0 {
					have++
					if e.pcm[i-1] {
						nc += 16
					}
				}
				if my > 0 {
					have++
					if e.pcm[i-mw] {
						nc += 16
					}
				}
				if have == 2 {
					nc = (nc + 1) >> 1
				}
				if nc >= 8 {
					w.u(3, 6)
				} else {
					w.u(1, 1)
				}
				continue
			}
			e.Stats.PCM++
			e.pcm[i] = true
			w.ue(base + 25)
			w.align()
			for y, o := 0, yo; y < 16; y, o = y+1, o+ys {
				w.b = append(w.b, f.Y[o:o+16]...)
			}
			for _, p := range [][]byte{f.Cb, f.Cr} {
				for y, o := 0, co; y < 8; y, o = y+1, o+cs {
					w.b = append(w.b, p[o:o+8]...)
				}
			}
		}
	}
	if run > 0 {
		w.ue(run)
	}
	w.trail()
	if key {
		out = e.params(out)
		out = nal(out, 0x65, w.b)
	} else {
		out = nal(out, 0x41, w.b)
	}
	e.frameNum = (e.frameNum + 1) & 255
	for i, d := range e.dirty {
		if d || key {
			e.dirty[i] = false
			yo, co := i/mw*16*ys+i%mw*16, i/mw*8*cs+i%mw*8
			for y := 0; y < 16; y++ {
				copy(e.prev.Y[yo+y*ys:yo+y*ys+16], f.Y[yo+y*ys:])
			}
			for y := 0; y < 8; y++ {
				copy(e.prev.Cb[co+y*cs:co+y*cs+8], f.Cb[co+y*cs:])
				copy(e.prev.Cr[co+y*cs:co+y*cs+8], f.Cr[co+y*cs:])
			}
		}
	}
	return out
}
