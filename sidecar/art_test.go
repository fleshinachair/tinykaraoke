// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package main

import (
	"archive/zip"
	"bytes"
	"encoding/binary"
	"encoding/json"
	"image"
	"image/color"
	"image/jpeg"
	"image/png"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"strings"
	"sync"
	"testing"
	"time"
)

// picture: a w x h PNG of one colour
func picture(w, h int, c color.RGBA) []byte {
	m := image.NewRGBA(image.Rect(0, 0, w, h))
	for i := 0; i < len(m.Pix); i += 4 {
		m.Pix[i], m.Pix[i+1], m.Pix[i+2], m.Pix[i+3] = c.R, c.G, c.B, 255
	}
	var b bytes.Buffer
	png.Encode(&b, m)
	return b.Bytes()
}

// apicTag: an ID3v2.3 tag holding pictures (type, image), and a title
func apicTag(pics ...[]byte) []byte {
	var frames [][2]string
	tag := id3Tag(append(frames, [2]string{"TIT2", "x"})...)
	var body bytes.Buffer
	body.Write(tag[10:])
	for i, p := range pics {
		kind := byte(0) // "other", then the front cover
		if i == len(pics)-1 {
			kind = 3
		}
		v := append([]byte{0}, "image/png\x00"...)
		v = append(v, kind)
		v = append(v, "desc\x00"...)
		v = append(v, p...)
		body.WriteString("APIC")
		binary.Write(&body, binary.BigEndian, uint32(len(v)))
		body.Write([]byte{0, 0})
		body.Write(v)
	}
	n := body.Len()
	h := []byte{'I', 'D', '3', 3, 0, 0, byte(n >> 21 & 0x7F), byte(n >> 14 & 0x7F), byte(n >> 7 & 0x7F), byte(n & 0x7F)}
	return append(h, body.Bytes()...)
}

func flacWithPicture(pic []byte) []byte {
	b := flacFile(10)
	b[4+4+34] &^= 0x80 // the comments block isn't the last one now
	var blk bytes.Buffer
	for _, v := range []uint32{3, 9} {
		binary.Write(&blk, binary.BigEndian, v)
	}
	blk.WriteString("image/png")
	binary.Write(&blk, binary.BigEndian, uint32(0))
	blk.Write(make([]byte, 16))
	binary.Write(&blk, binary.BigEndian, uint32(len(pic)))
	blk.Write(pic)
	n := blk.Len()
	return append(append(b, 0x86, byte(n>>16), byte(n>>8), byte(n)), blk.Bytes()...)
}

func zipOf(t *testing.T, files map[string][]byte) []byte {
	var b bytes.Buffer
	z := zip.NewWriter(&b)
	for n, data := range files {
		w, err := z.Create(n)
		if err != nil {
			t.Fatal(err)
		}
		w.Write(data)
	}
	z.Close()
	return b.Bytes()
}

// colourOf: the middle pixel of what art/<id>.jpg holds, and its size
func colourOf(t *testing.T, b []byte) (color.RGBA, image.Point) {
	t.Helper()
	m, err := jpeg.Decode(bytes.NewReader(b))
	if err != nil {
		t.Fatalf("not a JPEG: %v", err)
	}
	r := m.Bounds()
	cr, cg, cb, _ := m.At(r.Dx()/2, r.Dy()/2).RGBA()
	return color.RGBA{uint8(cr >> 8), uint8(cg >> 8), uint8(cb >> 8), 255}, r.Size()
}

func near(a, b color.RGBA) bool {
	d := func(x, y uint8) bool { return x > y-12 && x < y+12 || x == y }
	return d(a.R, b.R) && d(a.G, b.G) && d(a.B, b.B)
}

var (
	red   = color.RGBA{200, 30, 30, 255}
	green = color.RGBA{30, 200, 30, 255}
	blue  = color.RGBA{30, 30, 200, 255}
	gold  = color.RGBA{220, 180, 40, 255}
	grey  = color.RGBA{120, 120, 120, 255}
)

func TestOwnArt(t *testing.T) {
	d := t.TempDir()
	putFile(t, filepath.Join(d, "tagged.mp3"), cbrMP3(apicTag(picture(8, 8, grey), picture(8, 8, red)), 5)) // the front cover wins
	putFile(t, filepath.Join(d, "flac.flac"), flacWithPicture(picture(8, 8, green)))
	putFile(t, filepath.Join(d, "beside.mp3"), cbrMP3(apicTag(picture(8, 8, red)), 5))
	putFile(t, filepath.Join(d, "Beside.PNG"), picture(8, 8, blue)) // a picture with the song's name beats its tag
	putFile(t, filepath.Join(d, "disc.zip"), zipOf(t, map[string][]byte{"disc.mp3": cbrMP3(nil, 1), "disc.cdg": {0}, "cover.png": picture(8, 8, gold)}))
	putFile(t, filepath.Join(d, "star", "song.txt"), []byte("#TITLE:Song\n#ARTIST:Star\n#COVER:Star - Song [CO].png\n#MP3:song.mp3\n"))
	putFile(t, filepath.Join(d, "star", "Star - Song [CO].png"), picture(8, 8, green))
	putFile(t, filepath.Join(d, "song.kar"), []byte("MThd"))
	putFile(t, filepath.Join(d, "plain.mp3"), cbrMP3(nil, 1))
	for _, c := range []struct {
		path, path2 string
		want        *color.RGBA
	}{
		{"tagged.mp3", "", &red}, {"flac.flac", "", &green}, {"beside.mp3", "", &blue}, {"disc.zip", "", &gold},
		{"star/song.txt", "star/song.mp3", &green}, {"song.kar", "", nil}, {"plain.mp3", "", nil},
	} {
		p2 := ""
		if c.path2 != "" {
			p2 = filepath.Join(d, c.path2)
		}
		b := ownArt(filepath.Join(d, c.path), p2)
		switch {
		case c.want == nil && b != nil:
			t.Errorf("%s: a picture, but it has none", c.path)
		case c.want != nil && b == nil:
			t.Errorf("%s: no picture found", c.path)
		case c.want != nil:
			m, _, err := image.Decode(bytes.NewReader(b))
			if err != nil {
				t.Errorf("%s: %v", c.path, err)
				continue
			}
			r, g, bl, _ := m.At(4, 4).RGBA()
			if got := (color.RGBA{uint8(r >> 8), uint8(g >> 8), uint8(bl >> 8), 255}); got != *c.want {
				t.Errorf("%s: %v, want %v", c.path, got, *c.want)
			}
		}
	}
}

func TestShrink(t *testing.T) {
	m, _, _ := image.Decode(bytes.NewReader(picture(1000, 500, red)))
	if s := shrink(m, artSize).Bounds().Size(); s != (image.Point{320, 160}) {
		t.Errorf("1000x500 -> %v", s)
	}
}

// the iTunes search as the tests have it: Queen's Innuendo, and its picture
type fakeItunes struct {
	mu    sync.Mutex
	terms []string
	url   string
}

func (f *fakeItunes) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	if strings.HasPrefix(r.URL.Path, "/img/") {
		if !strings.Contains(r.URL.Path, "600x600bb") {
			http.NotFound(w, r)
			return
		}
		w.Write(picture(600, 600, gold))
		return
	}
	f.mu.Lock()
	f.terms = append(f.terms, r.URL.Query().Get("term"))
	f.mu.Unlock()
	var res []itunesResult
	if strings.Contains(r.URL.Query().Get("term"), "Innuendo") {
		res = []itunesResult{
			{ArtistName: "Someone Else", TrackName: "Innuendo", ArtworkURL: f.url + "/img/a/100x100bb.jpg"},
			{ArtistName: "Queen", TrackName: "Innuendo (Remastered 2011)", ArtworkURL: f.url + "/img/b/100x100bb.jpg"},
		}
	}
	json.NewEncoder(w).Encode(map[string]any{"resultCount": len(res), "results": res})
}

func TestArt(t *testing.T) {
	fake := &fakeItunes{}
	is := httptest.NewServer(fake)
	defer is.Close()
	fake.url = is.URL
	old, oldGap := itunesURL, itunesGap
	itunesURL, itunesGap = is.URL+"/search", 10*time.Millisecond
	defer func() { itunesURL, itunesGap = old, oldGap }()

	dir := tempDir(t)
	songs := filepath.Join(dir, "songs")
	putFile(t, filepath.Join(songs, "Red - Song.mp3"), cbrMP3(apicTag(picture(900, 900, red)), 5))
	putFile(t, filepath.Join(songs, "Red - Song.cdg"), []byte{0})
	putFile(t, filepath.Join(songs, "Queen - Innuendo.mp3"), cbrMP3(nil, 5))
	putFile(t, filepath.Join(songs, "Queen - Innuendo.cdg"), []byte{0})
	putFile(t, filepath.Join(songs, "Nobody - Nothing.mp3"), cbrMP3(nil, 5))
	const red1, queen, nobody = "00000000000000a1", "00000000000000b2", "00000000000000c3"

	r := start(t, dir)
	d := dial(t, r.sock, "s1")
	d.say(msg{"ev": "library", "songs": [][4]string{
		{red1, "Red - Song", filepath.Join(songs, "Red - Song.mp3"), filepath.Join(songs, "Red - Song.cdg")},
		{queen, "Queen - Innuendo", filepath.Join(songs, "Queen - Innuendo.mp3"), filepath.Join(songs, "Queen - Innuendo.cdg")},
		{nobody, "Nobody - Nothing", filepath.Join(songs, "Nobody - Nothing.mp3"), ""},
	}})
	guest := r.phone()
	until(t, "the song's own picture", func() bool { return r.s.art.has(red1) })
	a, err := guest.h.Get(r.web.URL + "/api/art/" + red1)
	if err != nil {
		t.Fatal(err)
	}
	b := new(bytes.Buffer)
	b.ReadFrom(a.Body)
	a.Body.Close()
	if c, size := colourOf(t, b.Bytes()); a.Header.Get("Content-Type") != "image/jpeg" || !near(c, red) || size != (image.Point{320, 320}) {
		t.Errorf("red's picture: %s %v %v", a.Header.Get("Content-Type"), c, size)
	}
	guest.want(404, "GET", "/api/art/"+queen, "")
	guest.want(404, "GET", "/api/art/../queue.json", "")
	if !strings.Contains(guest.want(200, "GET", "/api/songs", ""), "Red - Song") || strings.Contains(guest.want(200, "GET", "/api/songs", ""), "songs/") {
		t.Error("the phones get names, not the files")
	}
	// the queue says which have pictures
	d.mu.Lock()
	d.queue = []queued{{ID: 1, Song: red1, Who: "Ann"}, {ID: 2, Song: queen, Who: "Bob"}}
	d.mu.Unlock()
	d.state()
	until(t, "the queue's pictures", func() bool {
		var v struct {
			Queue  []struct{ Art bool }
			ArtRev int `json:"art_rev"`
		}
		json.Unmarshal([]byte(guest.want(200, "GET", "/api/state", "")), &v)
		return len(v.Queue) == 2 && v.Queue[0].Art && !v.Queue[1].Art && v.ArtRev > 0
	})

	// online, for the host only: Queen's found (the result whose artist fits), Nobody's not
	until(t, "every song looked at", func() bool { return len(r.s.art.missing()) == 2 })
	guest.want(403, "POST", "/api/art/find", `{}`)
	host := r.phone()
	host.login()
	host.want(200, "POST", "/api/art/find", `{}`)
	var v struct {
		Running       bool
		Found, Missed []string
		Bare          int
	}
	until(t, "the look-up ends", func() bool {
		json.Unmarshal([]byte(host.want(200, "GET", "/api/art/find", "")), &v)
		return !v.Running
	})
	if len(v.Found) != 1 || v.Found[0] != "Queen - Innuendo" || len(v.Missed) != 1 || v.Bare != 0 {
		t.Errorf("online: %+v", v)
	}
	a, _ = guest.h.Get(r.web.URL + "/api/art/" + queen)
	b.Reset()
	b.ReadFrom(a.Body)
	a.Body.Close()
	if c, _ := colourOf(t, b.Bytes()); !near(c, gold) {
		t.Errorf("Queen's picture %v", c)
	}
	fake.mu.Lock()
	if len(fake.terms) != 2 || fake.terms[0] == fake.terms[1] {
		t.Errorf("asked %q", fake.terms)
	}
	fake.mu.Unlock()
	// remembered: a new service doesn't look again
	idx, _ := os.ReadFile(filepath.Join(dir, "art", "index.txt"))
	a2 := newArtStore(dir)
	if !a2.has(red1) || !a2.has(queen) || a2.have[nobody] != 'y' || !strings.Contains(string(idx), red1+" e\n") {
		t.Errorf("index %q", idx)
	}
}
