// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

import (
	"encoding/binary"
	"fmt"
	"os"
	"testing"
	"time"
)

// TK_CDG=<disc> TK_OUT=<folder> TK_AT=<s> TK_N=<pictures>: writes the stream with each picture's planes, for a
// browser's decoder to be compared with.
func TestDump(t *testing.T) {
	d, err := os.ReadFile(os.Getenv("TK_CDG"))
	if err != nil {
		t.Skip("no TK_CDG")
	}
	at, n := 30.0, 120
	fmt.Sscan(os.Getenv("TK_AT"), &at)
	fmt.Sscan(os.Getenv("TK_N"), &n)
	s := NewStage()
	s.SetSong(d)
	f, _ := os.Create(os.Getenv("TK_OUT") + "/aus.bin")
	p, _ := os.Create(os.Getenv("TK_OUT") + "/pics.bin")
	defer f.Close()
	defer p.Close()
	total, big, pcm := 0, 0, 0
	var work, worst time.Duration
	for i := 0; i < n; i++ {
		b := time.Now()
		s.Draw(at+float64(i)/30, Info{Who: "Zoë", Title: "A Singer - A Song", Next: "Next: Bob, Another One", Join: "Join at 10.0.0.7:8088", Say: []string{"", "Sing in 3"}[i/30%2], Score: 70 + i/60})
		au := s.E.Encode(i == 0)
		el := time.Since(b)
		work += el
		if i > 0 {
			worst = max(worst, el)
			big = max(big, len(au))
		}
		total += len(au)
		pcm = max(pcm, s.E.Stats.PCM)
		if i == 0 {
			t.Logf("first picture %d bytes, %v", len(au), el)
		}
		binary.Write(f, binary.LittleEndian, uint32(len(au)))
		f.Write(au)
		if i%10 == 0 {
			p.Write(s.E.Pic.Y)
			p.Write(s.E.Pic.Cb)
			p.Write(s.E.Pic.Cr)
		}
	}
	t.Logf("%d pictures: %.2f Mbit/s, biggest after the first %d bytes, %.2f ms each, worst %v, most samples %d blocks", n, float64(total)*8/(float64(n)/30)/1e6, big, work.Seconds()*1000/float64(n), worst, pcm)
}

// a tile of a disc lands in the picture, only what changed is sent, and a disc that goes takes its picture along
func TestStage(t *testing.T) {
	tile := make([]byte, 24)
	tile[0], tile[1] = 9, 6
	copy(tile[4:], []byte{0, 1, 5, 10})
	for i := 8; i < 20; i++ {
		tile[i] = 63
	}
	pal := make([]byte, 24)
	pal[0], pal[1], pal[6], pal[7] = 9, 30, 63, 63 // colour 1 is white
	disc := append(append(append([]byte{}, pal...), make([]byte, 24*299)...), tile...)
	s := NewStage()
	s.Draw(0, Info{Score: -1})
	first := s.E.Encode(true)
	x, y := lyrX+(10*6-6)*4, lyrY+(5*12-12)*4
	at := func(x, y int) uint8 { return s.E.Pic.Y[y*s.E.Pic.MW*16+x] }
	s.SetSong(disc)
	s.Draw(0.5, Info{Score: -1})
	s.E.Encode(false)
	if at(x+8, y+8) > 60 {
		t.Fatal("too early")
	}
	s.Draw(1.1, Info{Score: -1})
	s.E.Encode(false)
	if at(x+8, y+8) != 235 || at(x-8, y+8) > 60 || s.E.Stats.PCM+s.E.Stats.Copy == 0 || s.E.Stats.Skip < 8000 {
		t.Fatal(at(x+8, y+8), at(x-8, y+8), s.E.Stats)
	}
	s.Draw(1.2, Info{Score: -1})
	if still := s.E.Encode(false); s.E.Stats.Skip != s.E.Pic.MW*s.E.Pic.MH || len(still) > 40 || len(still) >= len(first) {
		t.Fatal("a still picture costs", len(still), s.E.Stats)
	}
	s.SetSong(nil)
	s.Draw(0, Info{Score: -1})
	if at(x+8, y+8) > 60 {
		t.Fatal("the old song is still there")
	}
}
