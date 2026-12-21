// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package main

// What a song file says about itself without being decoded: artist, title and album from its tags (ID3v2 in an
// MP3, Vorbis comments in a FLAC or an Ogg) and its length from its headers. For finding its words (lyrics.go).

import (
	"bytes"
	"encoding/binary"
	"io"
	"os"
	"strings"
	"unicode/utf16"
)

type songTags struct{ Artist, Title, Album string }

// audioInfo: the tags (any may be empty) and the length in seconds (0: unknown).
func audioInfo(path string) (songTags, float64) {
	f, err := os.Open(path)
	if err != nil {
		return songTags{}, 0
	}
	defer f.Close()
	st, err := f.Stat()
	if err != nil {
		return songTags{}, 0
	}
	head := make([]byte, 256<<10) // tags with a picture can be big; past this they are left unread
	n, _ := io.ReadFull(f, head)
	head = head[:n]
	switch {
	case bytes.HasPrefix(head, []byte("fLaC")):
		return flacInfo(head)
	case bytes.HasPrefix(head, []byte("OggS")):
		return oggInfo(f, st.Size(), head)
	case len(head) >= 12 && bytes.HasPrefix(head, []byte("RIFF")) && string(head[8:12]) == "WAVE":
		return songTags{}, wavSecs(head)
	}
	return mp3Info(f, st.Size(), head)
}

// ---------------------------------------------------------------- MP3

func syncsafe(b []byte) int { return int(b[0])<<21 | int(b[1])<<14 | int(b[2])<<7 | int(b[3]) }

func id3Text(b []byte) string {
	if len(b) == 0 {
		return ""
	}
	enc, b := b[0], b[1:]
	var s string
	switch enc {
	case 0: // Latin-1
		r := make([]rune, len(b))
		for i, c := range b {
			r[i] = rune(c)
		}
		s = string(r)
	case 1, 2: // UTF-16 (with a byte-order mark), UTF-16BE
		be := enc == 2
		if len(b) >= 2 && b[0] == 0xFE && b[1] == 0xFF {
			be, b = true, b[2:]
		} else if len(b) >= 2 && b[0] == 0xFF && b[1] == 0xFE {
			be, b = false, b[2:]
		}
		u := make([]uint16, len(b)/2)
		for i := range u {
			if be {
				u[i] = binary.BigEndian.Uint16(b[2*i:])
			} else {
				u[i] = binary.LittleEndian.Uint16(b[2*i:])
			}
		}
		s = string(utf16.Decode(u))
	default: // 3: UTF-8
		s = string(b)
	}
	if i := strings.IndexByte(s, 0); i >= 0 { // several values: the first
		s = s[:i]
	}
	return strings.TrimSpace(s)
}

// id3: the tags of an ID3v2.3 / 2.4 header at the start of b, and where the audio starts.
func id3(b []byte) (songTags, int) {
	var t songTags
	if len(b) < 10 || string(b[:3]) != "ID3" {
		return t, 0
	}
	ver, flags, size := b[3], b[5], syncsafe(b[6:10])
	end := 10 + size
	if flags&0x10 != 0 {
		end += 10
	}
	if ver < 3 || ver > 4 || flags&0x80 != 0 { // 2.2's three-letter frames, or unsynchronised: just skip it
		return t, end
	}
	p := 10
	if flags&0x40 != 0 && p+4 <= len(b) { // an extended header
		if ver == 4 {
			p += syncsafe(b[p:])
		} else {
			p += 4 + int(binary.BigEndian.Uint32(b[p:]))
		}
	}
	for p+10 <= len(b) && p+10 <= 10+size {
		id := string(b[p : p+4])
		if b[p] == 0 {
			break
		}
		n := int(binary.BigEndian.Uint32(b[p+4:]))
		if ver == 4 {
			n = syncsafe(b[p+4:])
		}
		if n < 0 || p+10+n > len(b) {
			break
		}
		v := b[p+10 : p+10+n]
		switch id {
		case "TPE1":
			t.Artist = id3Text(v)
		case "TIT2":
			t.Title = id3Text(v)
		case "TALB":
			t.Album = id3Text(v)
		}
		p += 10 + n
	}
	return t, end
}

var mp3Rates = [3][3]int{{44100, 48000, 32000}, {22050, 24000, 16000}, {11025, 12000, 8000}}
var mp3Kbps = [2][16]int{
	{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 0}, // MPEG-1 layer III
	{0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160, 0},     // MPEG-2 / 2.5 layer III
}

func mp3Info(f *os.File, size int64, head []byte) (songTags, float64) {
	t, start := id3(head)
	for i := start; i >= 0 && i+4 <= len(head) && i < start+64<<10; i++ {
		h := head[i:]
		if h[0] != 0xFF || h[1]&0xE6 != 0xE2 { // frame sync, layer III
			continue
		}
		v := (h[1] >> 3) & 3 // 3: MPEG-1, 2: MPEG-2, 0: MPEG-2.5
		bi, ri := h[2]>>4, (h[2]>>2)&3
		if v == 1 || bi == 0 || bi == 15 || ri == 3 {
			continue
		}
		vi, sv := 0, 1 // index into the tables; 1152 or 576 samples a frame
		if v != 3 {
			vi, sv = 1, 0
		}
		if v == 0 {
			vi = 2
		}
		rate, kbps := mp3Rates[vi][ri], mp3Kbps[min(vi, 1)][bi]
		spf := 576 * (sv + 1)
		mono := h[3]>>6 == 3
		side := 32
		switch {
		case v == 3 && mono:
			side = 17
		case v != 3 && !mono:
			side = 17
		case v != 3 && mono:
			side = 9
		}
		if x := i + 4 + side; x+12 <= len(head) && (string(head[x:x+4]) == "Xing" || string(head[x:x+4]) == "Info") {
			if binary.BigEndian.Uint32(head[x+4:])&1 != 0 {
				return t, float64(binary.BigEndian.Uint32(head[x+8:])) * float64(spf) / float64(rate)
			}
		}
		if x := i + 36; x+18 <= len(head) && string(head[x:x+4]) == "VBRI" {
			return t, float64(binary.BigEndian.Uint32(head[x+14:])) * float64(spf) / float64(rate)
		}
		audio := size - int64(i)
		tail := make([]byte, 128)
		if _, err := f.ReadAt(tail, size-128); err == nil && string(tail[:3]) == "TAG" {
			audio -= 128
		}
		return t, float64(audio) * 8 / float64(kbps*1000)
	}
	return t, 0
}

// ---------------------------------------------------------------- WAV, FLAC, Ogg

func wavSecs(b []byte) float64 {
	rate := 0
	for p := 12; p+8 <= len(b); {
		id, n := string(b[p:p+4]), int(binary.LittleEndian.Uint32(b[p+4:]))
		if id == "fmt " && p+16 <= len(b) {
			rate = int(binary.LittleEndian.Uint32(b[p+16:])) // bytes a second
		}
		if id == "data" {
			if rate == 0 {
				return 0
			}
			return float64(n) / float64(rate)
		}
		p += 8 + n + n&1
	}
	return 0
}

// vorbisComments: TITLE / ARTIST / ALBUM from a comment block (FLAC's, or an Ogg packet's after "\x03vorbis").
func vorbisComments(b []byte, t *songTags) {
	if len(b) < 4 {
		return
	}
	p := 4 + int(binary.LittleEndian.Uint32(b))
	if p+4 > len(b) || p < 4 {
		return
	}
	count := int(binary.LittleEndian.Uint32(b[p:]))
	p += 4
	for i := 0; i < count && p+4 <= len(b); i++ {
		n := int(binary.LittleEndian.Uint32(b[p:]))
		p += 4
		if n < 0 || p+n > len(b) {
			return
		}
		k, v, ok := strings.Cut(string(b[p:p+n]), "=")
		p += n
		if !ok {
			continue
		}
		switch strings.ToUpper(k) {
		case "ARTIST":
			if t.Artist == "" {
				t.Artist = strings.TrimSpace(v)
			}
		case "TITLE":
			if t.Title == "" {
				t.Title = strings.TrimSpace(v)
			}
		case "ALBUM":
			if t.Album == "" {
				t.Album = strings.TrimSpace(v)
			}
		}
	}
}

func flacInfo(b []byte) (songTags, float64) {
	var t songTags
	secs := 0.0
	for p := 4; p+4 <= len(b); {
		last, typ, n := b[p]&0x80 != 0, b[p]&0x7F, int(b[p+1])<<16|int(b[p+2])<<8|int(b[p+3])
		p += 4
		if p+n > len(b) {
			break
		}
		blk := b[p : p+n]
		if typ == 0 && n >= 18 { // STREAMINFO: 20-bit rate, 36-bit total samples
			rate := int(blk[10])<<12 | int(blk[11])<<4 | int(blk[12])>>4
			total := int64(blk[13]&0x0F)<<32 | int64(binary.BigEndian.Uint32(blk[14:]))
			if rate > 0 {
				secs = float64(total) / float64(rate)
			}
		}
		if typ == 4 {
			vorbisComments(blk, &t)
		}
		p += n
		if last {
			break
		}
	}
	return t, secs
}

func oggInfo(f *os.File, size int64, head []byte) (songTags, float64) {
	var t songTags
	rate := 0
	if i := bytes.Index(head, []byte("\x01vorbis")); i >= 0 && i+16 <= len(head) {
		rate = int(binary.LittleEndian.Uint32(head[i+12:]))
	}
	if i := bytes.Index(head, []byte("\x03vorbis")); i >= 0 {
		vorbisComments(head[i+7:], &t) // a packet spread over pages is read only up to the first page's end
	}
	if rate <= 0 {
		return t, 0
	}
	n := min(size, 64<<10)
	tail := make([]byte, n)
	if _, err := f.ReadAt(tail, size-n); err != nil {
		return t, 0
	}
	i := bytes.LastIndex(tail, []byte("OggS"))
	if i < 0 || i+14 > len(tail) {
		return t, 0
	}
	return t, float64(binary.LittleEndian.Uint64(tail[i+6:])) / float64(rate)
}
