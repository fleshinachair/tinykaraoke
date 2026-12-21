// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package main

import (
	"bytes"
	"encoding/binary"
	"encoding/json"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

// id3Tag: an ID3v2.3 header with the given text frames (UTF-8)
func id3Tag(frames ...[2]string) []byte {
	var body bytes.Buffer
	for _, f := range frames {
		v := append([]byte{3}, f[1]...)
		body.WriteString(f[0])
		binary.Write(&body, binary.BigEndian, uint32(len(v)))
		body.Write([]byte{0, 0})
		body.Write(v)
	}
	n := body.Len()
	h := []byte{'I', 'D', '3', 3, 0, 0, byte(n >> 21 & 0x7F), byte(n >> 14 & 0x7F), byte(n >> 7 & 0x7F), byte(n & 0x7F)}
	return append(h, body.Bytes()...)
}

// cbrMP3: frames of MPEG-1 layer III, 128 kbit/s, 44.1 kHz, lasting about secs (nothing in them but headers)
func cbrMP3(tag []byte, secs float64) []byte {
	b := slices.Clone(tag)
	frame := make([]byte, 417) // 144 * 128000 / 44100
	copy(frame, []byte{0xFF, 0xFB, 0x90, 0x00})
	for i := 0; i < int(secs*44100/1152); i++ {
		b = append(b, frame...)
	}
	return b
}

func wavFile(secs float64) []byte {
	data := int(secs * 44100 * 4)
	var b bytes.Buffer
	b.WriteString("RIFF")
	binary.Write(&b, binary.LittleEndian, uint32(36+data))
	b.WriteString("WAVEfmt ")
	for _, v := range []any{uint32(16), uint16(1), uint16(2), uint32(44100), uint32(44100 * 4), uint16(4), uint16(16)} {
		binary.Write(&b, binary.LittleEndian, v)
	}
	b.WriteString("data")
	binary.Write(&b, binary.LittleEndian, uint32(data))
	b.Write(make([]byte, data))
	return b.Bytes()
}

func flacFile(secs float64, comments ...string) []byte {
	var b bytes.Buffer
	b.WriteString("fLaC")
	si := make([]byte, 34)
	rate, total := uint64(44100), uint64(secs*44100)
	v := rate<<44 | uint64(1)<<41 | uint64(15)<<36 | total // rate (20), channels-1 (3), bits-1 (5), samples (36)
	binary.BigEndian.PutUint64(si[10:], v)
	b.Write([]byte{0, 0, 0, 34})
	b.Write(si)
	var vc bytes.Buffer
	binary.Write(&vc, binary.LittleEndian, uint32(2))
	vc.WriteString("tk")
	binary.Write(&vc, binary.LittleEndian, uint32(len(comments)))
	for _, c := range comments {
		binary.Write(&vc, binary.LittleEndian, uint32(len(c)))
		vc.WriteString(c)
	}
	n := vc.Len()
	b.Write([]byte{0x84, byte(n >> 16), byte(n >> 8), byte(n)})
	b.Write(vc.Bytes())
	return b.Bytes()
}

func putFile(t *testing.T, path string, b []byte) {
	t.Helper()
	if err := os.MkdirAll(filepath.Dir(path), 0o755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(path, b, 0o644); err != nil {
		t.Fatal(err)
	}
}

func TestAudioInfo(t *testing.T) {
	d := t.TempDir()
	putFile(t, filepath.Join(d, "a.mp3"), cbrMP3(id3Tag([2]string{"TPE1", "ABBA"}, [2]string{"TIT2", "Waterloo"}, [2]string{"TALB", "Gold"}), 30))
	putFile(t, filepath.Join(d, "b.wav"), wavFile(2.5))
	putFile(t, filepath.Join(d, "c.flac"), flacFile(200, "ARTIST=Queen", "title=Bohemian Rhapsody"))
	for _, c := range []struct {
		file string
		tags songTags
		secs float64
	}{
		{"a.mp3", songTags{"ABBA", "Waterloo", "Gold"}, 30},
		{"b.wav", songTags{}, 2.5},
		{"c.flac", songTags{"Queen", "Bohemian Rhapsody", ""}, 200},
	} {
		tags, secs := audioInfo(filepath.Join(d, c.file))
		if tags != c.tags || secs < c.secs-0.1 || secs > c.secs+0.1 {
			t.Errorf("%s: %+v %.2f s, want %+v %.1f s", c.file, tags, secs, c.tags, c.secs)
		}
	}
}

func TestWhoWhat(t *testing.T) {
	for _, c := range []struct{ name, artist, title string }{
		{"VSPH01-101 - 10CC - I'm Not in Love", "10CC", "I'm Not in Love"},
		{"SF001-01 - Abba - Waterloo", "Abba", "Waterloo"},
		{"Abba - Waterloo", "Abba", "Waterloo"},
		{"Blur - Song 2 - Live", "Blur", "Song 2 - Live"},
		{"Just_a_Title", "", "Just a Title"},
		{"Adele - Hello(2015)", "Adele", "Hello"},
		{"Chic - Le Freak(1978) Am", "Chic", "Le Freak"},
		{"Elton John & Dua Lipa - Cold Heart(PNAU Remix)2021 Bm", "Elton John & Dua Lipa", "Cold Heart(PNAU Remix)"},
		{"Tones & I ft Major Lazer- Dance Monkey", "Tones & I ft Major Lazer", "Dance Monkey"},
		{"Van Halen - 1984", "Van Halen", "1984"},
		{"Artist: Gerry Rafferty - Title: Baker Street", "Gerry Rafferty", "Baker Street"},
	} {
		if a, ti, _ := whoWhat(c.name, songTags{}); a != c.artist || ti != c.title {
			t.Errorf("%q: %q / %q", c.name, a, ti)
		}
	}
	if a, ti, al := whoWhat("Track 01", songTags{"Queen", "Innuendo (1991)", "Innuendo"}); a != "Queen" || ti != "Innuendo" || al != "Innuendo" {
		t.Errorf("the tags first: %q / %q / %q", a, ti, al)
	}
}

func TestFindBare(t *testing.T) {
	d := t.TempDir()
	for _, f := range []string{"Has - Disc.mp3", "Has - Disc.cdg", "Has - Words.ogg", "Has - Words.LRC", "Twin - Song.mp3", "Twin - Song.ogg",
		"Bare - One.mp3", "sub/Bare - Two.flac", "sub/a/b/Bare - Deep.wav", "sub/a/b/c/Too - Deep.mp3", ".hidden.mp3",
		"chart/Star - Song.mp3", "chart/Star - Song [Instrumental].mp3"} {
		putFile(t, filepath.Join(d, f), []byte("x"))
	}
	putFile(t, filepath.Join(d, "chart", "Star - Song.txt"), []byte("#TITLE:Song\n#ARTIST:Star\n#MP3:Star - Song.mp3\n"))
	var got []string
	for _, b := range findBare([]string{d, ""}) {
		rel, _ := filepath.Rel(d, b.Path)
		got = append(got, filepath.ToSlash(rel))
	}
	slices.Sort(got)
	want := []string{"Bare - One.mp3", "Twin - Song.mp3", "sub/Bare - Two.flac", "sub/a/b/Bare - Deep.wav"}
	if !slices.Equal(got, want) {
		t.Errorf("bare songs %q, want %q", got, want)
	}
}

// lrclib.net as the tests have it: ABBA's Waterloo by artist, title and length; a search finds Queen
type fakeLrclib struct {
	mu     sync.Mutex
	asked  []string
	agents []string
	busy   int // answers 429 this many times first
}

func (f *fakeLrclib) ServeHTTP(w http.ResponseWriter, r *http.Request) {
	f.mu.Lock()
	f.asked = append(f.asked, r.URL.Path+"?"+r.URL.RawQuery)
	f.agents = append(f.agents, r.UserAgent())
	busy := f.busy > 0
	if busy {
		f.busy--
	}
	f.mu.Unlock()
	if busy {
		w.Header().Set("Retry-After", "1")
		w.WriteHeader(http.StatusTooManyRequests)
		return
	}
	q := r.URL.Query()
	switch r.URL.Path {
	case "/api/get":
		if q.Get("artist_name") == "ABBA" && q.Get("track_name") == "Waterloo" && q.Get("duration") == "30" {
			json.NewEncoder(w).Encode(lrclibRecord{TrackName: "Waterloo", ArtistName: "ABBA", Duration: 30, SyncedLyrics: "[00:01.00]My my\n[00:03.00]At Waterloo"})
			return
		}
		w.WriteHeader(http.StatusNotFound)
		w.Write([]byte(`{"name":"TrackNotFound"}`))
	case "/api/search":
		var rs []lrclibRecord
		if q.Get("artist_name") == "Queen" {
			rs = []lrclibRecord{
				{TrackName: "Innuendo", Duration: 391, SyncedLyrics: "[00:05.00]too long"},
				{TrackName: "Innuendo", Duration: 200, Instrumental: true},
				{TrackName: "Innuendo", Duration: 201, SyncedLyrics: "[00:02.00]While the sun hangs in the sky"},
			}
		}
		json.NewEncoder(w).Encode(rs)
	}
}

func TestFindLyrics(t *testing.T) {
	fake := &fakeLrclib{busy: 1}
	ls := httptest.NewServer(fake)
	defer ls.Close()
	old, oldGap := lrclibURL, lyricsGap
	lrclibURL, lyricsGap = ls.URL, 10*time.Millisecond
	defer func() { lrclibURL, lyricsGap = old, oldGap }()

	dir := tempDir(t)
	songs := filepath.Join(dir, "songs")
	t.Setenv("TK_SONG_DIRS", songs)
	putFile(t, filepath.Join(songs, "SF001-01 - Abba - Waterloo.mp3"), cbrMP3(id3Tag([2]string{"TPE1", "ABBA"}, [2]string{"TIT2", "Waterloo"}), 30))
	putFile(t, filepath.Join(songs, "Queen - Innuendo.flac"), flacFile(200))
	putFile(t, filepath.Join(songs, "Nobody - Unknown.wav"), wavFile(1))
	putFile(t, filepath.Join(dir, "module.json"), []byte(`{"id":"tinykaraoke","version":"9.9.9"}`))

	r := start(t, dir)
	d := dial(t, r.sock, "s1", "A")
	guest := r.phone()
	guest.want(403, "GET", "/api/lyrics/find", "")
	guest.want(403, "POST", "/api/lyrics/find", `{}`)
	host := r.phone()
	host.login()
	var v struct {
		Running       bool
		Total, Done   int
		Bare          int
		Found, Missed []string
		Error         string
	}
	json.Unmarshal([]byte(host.want(200, "GET", "/api/lyrics/find", "")), &v)
	if v.Bare != 3 || v.Running {
		t.Fatalf("before: %+v", v)
	}
	host.want(200, "POST", "/api/lyrics/find", `{}`)
	until(t, "the look-up ends", func() bool {
		json.Unmarshal([]byte(host.want(200, "GET", "/api/lyrics/find", "")), &v)
		return !v.Running
	})
	slices.Sort(v.Found)
	if v.Total != 3 || v.Done != 3 || !slices.Equal(v.Found, []string{"Queen - Innuendo", "SF001-01 - Abba - Waterloo"}) ||
		!slices.Equal(v.Missed, []string{"Nobody - Unknown"}) || v.Error != "" || v.Bare != 1 {
		t.Errorf("after: %+v", v)
	}
	b, err := os.ReadFile(filepath.Join(songs, "SF001-01 - Abba - Waterloo.lrc"))
	if err != nil || string(b) != "[ar:ABBA]\n[ti:Waterloo]\n[00:01.00]My my\n[00:03.00]At Waterloo\n" {
		t.Errorf("Waterloo's words: %q %v", b, err)
	}
	if b, _ := os.ReadFile(filepath.Join(songs, "Queen - Innuendo.lrc")); !strings.Contains(string(b), "While the sun") {
		t.Errorf("the search's match nearest in length: %q", b)
	}
	until(t, "the module rescans", func() bool { return d.saw("rescan") != nil })
	fake.mu.Lock()
	for _, a := range fake.agents {
		if a != "TinyKaraoke v9.9.9 (https://github.com/fleshinachair/tinykaraoke)" {
			t.Errorf("user agent %q", a)
		}
	}
	if len(fake.asked) < 5 || fake.asked[0] != fake.asked[1] {
		t.Errorf("asked (the first again after a 429): %q", fake.asked)
	}
	fake.mu.Unlock()
	// the Remote UI asks through the module: the line is told as it goes, and when it ends
	until(t, "told what is missing", func() bool { return d.found("0") != "" && d.found("1") != "" })
	d.say(msg{"ev": "cast", "do": "lyrics", "n": 0})
	until(t, "told it is done", func() bool { return strings.HasPrefix(d.found("0"), "Found 0 of 1.") })
	// again: the songs found have words now; an .lrc there is never written over
	putFile(t, filepath.Join(songs, "Nobody - Unknown.lrc"), []byte("mine"))
	json.Unmarshal([]byte(host.want(200, "GET", "/api/lyrics/find", "")), &v)
	if v.Bare != 0 {
		t.Errorf("all have words: %+v", v)
	}
}
