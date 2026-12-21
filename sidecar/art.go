// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package main

// Song artwork for the phones and the TV: art/<id>.jpg in the module's folder, at most artSize pixels a side.
//
// From the song's own files first, in the background as songs appear: an UltraStar chart's #COVER (or an
// "[CO]" picture beside it), a picture with the song's name beside it, one inside its .zip, or the cover in the
// audio's tags (ID3 APIC, FLAC PICTURE). Then, when the host asks (POST /api/art/find), the iTunes search for the
// rest, by artist and title, one song every itunesGap (it allows about 20 a minute).
//
// art/index.txt remembers, a line per song, what was found: e (its files), w (online), x (none in its files),
// y (none online either), so nothing is looked at twice; lines are only ever added (the flash), the last one wins.

import (
	"archive/zip"
	"bufio"
	"bytes"
	"context"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"image"
	"image/jpeg"
	_ "image/png"
	"io"
	"log"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"sync"
	"time"
	"unicode"
)

var (
	itunesURL = "https://itunes.apple.com/search" // tests use a stand-in
	itunesGap = 3 * time.Second
	artIdle   = 50 * time.Millisecond // between songs, reading their files
)

const (
	artSize   = 320
	artPixels = 2048 * 2048 // bigger pictures aren't decoded (memory): online may find a smaller one
	artFile   = 16 << 20    // nor read from a file bigger than this
)

type artSong struct{ name, path, path2 string }

type artStore struct {
	dir   string
	mu    sync.Mutex
	have  map[string]byte // id -> e / w / x / y
	songs map[string]artSong
	rev   int
	index *os.File
	kick  chan struct{}
	job   lyricsJob // the online look-up's progress
}

func newArtStore(dir string) *artStore {
	a := &artStore{dir: filepath.Join(dir, "art"), have: map[string]byte{}, songs: map[string]artSong{}, kick: make(chan struct{}, 1)}
	if f, err := os.Open(filepath.Join(a.dir, "index.txt")); err == nil {
		sc := bufio.NewScanner(f)
		for sc.Scan() {
			if id, c, ok := strings.Cut(sc.Text(), " "); ok && len(c) == 1 {
				a.have[id] = c[0]
			}
		}
		f.Close()
	}
	return a
}

// has: there is a picture for the song
func (a *artStore) has(id string) bool {
	a.mu.Lock()
	defer a.mu.Unlock()
	c := a.have[id]
	return c == 'e' || c == 'w'
}

func (a *artStore) revision() int {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.rev
}

// setSongs: the library changed; its songs' files are looked at in the background.
func (a *artStore) setSongs(songs [][4]string) {
	m := make(map[string]artSong, len(songs))
	for _, x := range songs {
		if x[2] != "" {
			m[x[0]] = artSong{x[1], x[2], x[3]}
		}
	}
	a.mu.Lock()
	a.songs = m
	a.mu.Unlock()
	poke(a.kick)
}

// mark keeps what was found; a picture's arrival bumps rev. a.mu is held.
func (a *artStore) mark(id string, c byte) {
	a.have[id] = c
	if c == 'e' || c == 'w' {
		a.rev++
	}
	if a.index == nil {
		if err := os.MkdirAll(a.dir, 0o755); err != nil {
			return
		}
		f, err := os.OpenFile(filepath.Join(a.dir, "index.txt"), os.O_APPEND|os.O_CREATE|os.O_WRONLY, 0o644)
		if err != nil {
			return
		}
		a.index = f
	}
	fmt.Fprintf(a.index, "%s %c\n", id, c)
}

// save writes the picture as art/<id>.jpg, made small.
func (a *artStore) save(id string, img []byte) error {
	cfg, _, err := image.DecodeConfig(bytes.NewReader(img))
	if err != nil {
		return err
	}
	if cfg.Width*cfg.Height > artPixels || cfg.Width <= 0 || cfg.Height <= 0 {
		return errors.New("picture too big")
	}
	m, _, err := image.Decode(bytes.NewReader(img))
	if err != nil {
		return err
	}
	var b bytes.Buffer
	if err := jpeg.Encode(&b, shrink(m, artSize), &jpeg.Options{Quality: 82}); err != nil {
		return err
	}
	if err := os.MkdirAll(a.dir, 0o755); err != nil {
		return err
	}
	p := filepath.Join(a.dir, id+".jpg")
	if err := os.WriteFile(p+".part", b.Bytes(), 0o644); err != nil {
		return err
	}
	return os.Rename(p+".part", p)
}

// shrink: the picture within size x size, each pixel the mean of those it covers.
func shrink(m image.Image, size int) image.Image {
	r := m.Bounds()
	w, h := r.Dx(), r.Dy()
	if w <= size && h <= size {
		return m
	}
	nw, nh := size, size
	if w > h {
		nh = max(1, h*size/w)
	} else {
		nw = max(1, w*size/h)
	}
	out := image.NewRGBA(image.Rect(0, 0, nw, nh))
	for y := 0; y < nh; y++ {
		y0, y1 := r.Min.Y+y*h/nh, r.Min.Y+max((y+1)*h/nh, y*h/nh+1)
		for x := 0; x < nw; x++ {
			x0, x1 := r.Min.X+x*w/nw, r.Min.X+max((x+1)*w/nw, x*w/nw+1)
			var sr, sg, sb, n uint64
			for yy := y0; yy < y1; yy++ {
				for xx := x0; xx < x1; xx++ {
					cr, cg, cb, _ := m.At(xx, yy).RGBA()
					sr, sg, sb, n = sr+uint64(cr), sg+uint64(cg), sb+uint64(cb), n+1
				}
			}
			i := out.PixOffset(x, y)
			out.Pix[i], out.Pix[i+1], out.Pix[i+2], out.Pix[i+3] = uint8(sr/n>>8), uint8(sg/n>>8), uint8(sb/n>>8), 255
		}
	}
	return out
}

// run looks at the songs' own files, whenever the library changes, until ctx ends.
func (a *artStore) run(ctx context.Context, changed func()) {
	for {
		select {
		case <-ctx.Done():
			return
		case <-a.kick:
		}
		for {
			a.mu.Lock()
			id, song := "", artSong{}
			for i, x := range a.songs {
				if a.have[i] == 0 {
					id, song = i, x
					break
				}
			}
			a.mu.Unlock()
			if id == "" || ctx.Err() != nil {
				break
			}
			c := byte('x')
			if img := ownArt(song.path, song.path2); img != nil {
				if err := a.save(id, img); err == nil {
					c = 'e'
				} else {
					log.Printf("art: %s: %v", song.name, err)
				}
			}
			a.mu.Lock()
			a.mark(id, c)
			a.mu.Unlock()
			if c == 'e' {
				changed()
			}
			time.Sleep(artIdle)
		}
	}
}

// ---------------------------------------------------------------- in the song's own files

var imageExts = []string{".jpg", ".jpeg", ".png"}

func isImage(name string) bool {
	for _, e := range imageExts {
		if hasExt(name, e) {
			return true
		}
	}
	return false
}

func readSmall(path string) []byte {
	st, err := os.Stat(path)
	if err != nil || st.Size() > artFile {
		return nil
	}
	b, _ := os.ReadFile(path)
	return b
}

// besideArt: a picture in dir named stem (any case, any picture extension)
func besideArt(dir, stem string) []byte {
	ents, _ := os.ReadDir(dir)
	for _, e := range ents {
		if !e.IsDir() && isImage(e.Name()) && strings.EqualFold(stemOf(e.Name()), stem) {
			return readSmall(filepath.Join(dir, e.Name()))
		}
	}
	return nil
}

var coverLine = regexp.MustCompile(`(?im)^#COVER:\s*(.+?)\s*$`)

// chartArt: the picture an UltraStar chart names in #COVER
func chartArt(chart []byte, open func(string) []byte) []byte {
	if m := coverLine.FindSubmatch(chart); m != nil {
		if b := open(string(m[1])); b != nil {
			return b
		}
	}
	return nil
}

func ownArt(path, path2 string) []byte {
	dir, name := filepath.Dir(path), filepath.Base(path)
	switch {
	case hasExt(name, ".zip"):
		return zipArt(path)
	case hasExt(name, ".txt"): // UltraStar: path2 is its audio
		chart := readSmall(path)
		if b := chartArt(chart, func(f string) []byte { return readSmall(filepath.Join(dir, filepath.Base(f))) }); b != nil {
			return b
		}
		ents, _ := os.ReadDir(dir)
		for _, e := range ents {
			if !e.IsDir() && isImage(e.Name()) && strings.Contains(strings.ToUpper(e.Name()), "[CO]") {
				return readSmall(filepath.Join(dir, e.Name()))
			}
		}
		if path2 != "" {
			return tagArtFile(path2)
		}
		return nil
	}
	if b := besideArt(dir, stemOf(name)); b != nil { // MP3+G, .lrc and MIDI: a picture with the song's name
		return b
	}
	if hasExt(name, ".kar") || hasExt(name, ".mid") || hasExt(name, ".midi") {
		return nil
	}
	return tagArtFile(path)
}

func zipArt(path string) []byte {
	z, err := zip.OpenReader(path)
	if err != nil {
		return nil
	}
	defer z.Close()
	read := func(f *zip.File) []byte {
		if f.UncompressedSize64 > artFile {
			return nil
		}
		r, err := f.Open()
		if err != nil {
			return nil
		}
		defer r.Close()
		b, _ := io.ReadAll(io.LimitReader(r, artFile))
		return b
	}
	var pic, audio, chart *zip.File
	for _, f := range z.File {
		base := filepath.Base(f.Name)
		if strings.HasPrefix(base, ".") || strings.HasPrefix(f.Name, "__MACOSX/") {
			continue
		}
		switch {
		case isImage(base) && (pic == nil || strings.Contains(strings.ToUpper(base), "[CO]") || strings.Contains(strings.ToLower(base), "cover")):
			pic = f
		case hasExt(base, ".txt") && chart == nil:
			chart = f
		case audio == nil:
			for _, e := range audioExts {
				if hasExt(base, e) {
					audio = f
				}
			}
		}
	}
	if chart != nil {
		byName := func(n string) []byte {
			for _, f := range z.File {
				if strings.EqualFold(filepath.Base(f.Name), filepath.Base(n)) {
					return read(f)
				}
			}
			return nil
		}
		if b := chartArt(read(chart), byName); b != nil {
			return b
		}
	}
	if pic != nil {
		return read(pic)
	}
	if audio != nil {
		return tagArt(read(audio))
	}
	return nil
}

func tagArtFile(path string) []byte {
	f, err := os.Open(path)
	if err != nil {
		return nil
	}
	defer f.Close()
	head := make([]byte, 10)
	if _, err := io.ReadFull(f, head); err != nil {
		return nil
	}
	n := 1 << 20 // a FLAC's blocks, or an ID3 tag's stated size
	if string(head[:3]) == "ID3" {
		n = 10 + syncsafe(head[6:10])
	}
	if n > artFile {
		return nil
	}
	b := make([]byte, n)
	copy(b, head)
	m, _ := io.ReadFull(f, b[10:])
	return tagArt(b[:10+m])
}

// tagArt: the front cover (else the first picture) in an ID3v2 tag or a FLAC's metadata at the start of b
func tagArt(b []byte) []byte {
	if bytes.HasPrefix(b, []byte("fLaC")) {
		var first []byte
		for p := 4; p+4 <= len(b); {
			last, typ, n := b[p]&0x80 != 0, b[p]&0x7F, int(b[p+1])<<16|int(b[p+2])<<8|int(b[p+3])
			p += 4
			if p+n > len(b) {
				break
			}
			if typ == 6 {
				if pic, front := flacPicture(b[p : p+n]); pic != nil {
					if front {
						return pic
					}
					if first == nil {
						first = pic
					}
				}
			}
			p += n
			if last {
				break
			}
		}
		return first
	}
	if len(b) < 10 || string(b[:3]) != "ID3" || b[3] < 3 || b[3] > 4 || b[5]&0x80 != 0 {
		return nil
	}
	ver, size := b[3], syncsafe(b[6:10])
	var first []byte
	for p := 10; p+10 <= len(b) && p+10 <= 10+size && b[p] != 0; {
		n := int(binary.BigEndian.Uint32(b[p+4:]))
		if ver == 4 {
			n = syncsafe(b[p+4:])
		}
		if n < 0 || p+10+n > len(b) {
			break
		}
		if string(b[p:p+4]) == "APIC" {
			if pic, front := apic(b[p+10 : p+10+n]); pic != nil {
				if front {
					return pic
				}
				if first == nil {
					first = pic
				}
			}
		}
		p += 10 + n
	}
	return first
}

// apic: an ID3 picture frame's image, and whether it is the front cover (type 3)
func apic(f []byte) ([]byte, bool) {
	if len(f) < 4 {
		return nil, false
	}
	enc := f[0]
	i := bytes.IndexByte(f[1:], 0) // the MIME type
	if i < 0 || 2+i >= len(f) {
		return nil, false
	}
	p := 1 + i + 1
	kind := f[p]
	p++
	if enc == 1 || enc == 2 { // the description ends with two zero bytes, on an even step
		for ; p+1 < len(f); p += 2 {
			if f[p] == 0 && f[p+1] == 0 {
				p += 2
				break
			}
		}
	} else {
		j := bytes.IndexByte(f[p:], 0)
		if j < 0 {
			return nil, false
		}
		p += j + 1
	}
	if p >= len(f) {
		return nil, false
	}
	return f[p:], kind == 3
}

func flacPicture(b []byte) ([]byte, bool) {
	be := binary.BigEndian
	if len(b) < 8 {
		return nil, false
	}
	kind := be.Uint32(b)
	p := 4
	for range 2 { // MIME type, description
		if p+4 > len(b) {
			return nil, false
		}
		p += 4 + int(be.Uint32(b[p:]))
	}
	p += 16 // width, height, depth, colours
	if p+4 > len(b) {
		return nil, false
	}
	n := int(be.Uint32(b[p:]))
	p += 4
	if n <= 0 || p+n > len(b) {
		return nil, false
	}
	return b[p : p+n], kind == 3
}

// ---------------------------------------------------------------- online: the iTunes search

type itunesResult struct {
	ArtistName   string `json:"artistName"`
	TrackName    string `json:"trackName"`
	ArtworkURL   string `json:"artworkUrl100"`
}

var accents = strings.NewReplacer("à", "a", "á", "a", "â", "a", "ã", "a", "ä", "a", "å", "a", "ç", "c", "è", "e", "é", "e", "ê", "e", "ë", "e",
	"ì", "i", "í", "i", "î", "i", "ï", "i", "ñ", "n", "ò", "o", "ó", "o", "ô", "o", "õ", "o", "ö", "o", "ø", "o", "ù", "u", "ú", "u",
	"û", "u", "ü", "u", "ý", "y", "ÿ", "y", "ß", "ss", "&", "and")

// fold: lower case, accents off, only letters and digits ("Beyoncé (Live)" -> "beyoncelive")
func fold(s string) string {
	var b strings.Builder
	for _, r := range accents.Replace(strings.ToLower(s)) {
		if unicode.IsLetter(r) || unicode.IsDigit(r) {
			b.WriteRune(r)
		}
	}
	return b.String()
}

// bare title: without "(...)" or "[...]" ("Hello (2015 Remaster)" -> "Hello")
var titleExtra = regexp.MustCompile(`\s*[(\[][^)\]]*[)\]]`)

func alike(a, b string) bool {
	a, b = fold(a), fold(b)
	return a != "" && b != "" && (strings.Contains(a, b) || strings.Contains(b, a))
}

// itunesArt: the cover of the first result whose artist and title fit, 600 px; nil if none
func itunesArt(ctx context.Context, hc *http.Client, agent, artist, title string) ([]byte, error) {
	title = strings.TrimSpace(titleExtra.ReplaceAllString(title, ""))
	if title == "" {
		return nil, nil
	}
	q := url.Values{"term": {strings.TrimSpace(artist + " " + title)}, "media": {"music"}, "entity": {"song"}, "limit": {"10"}}
	get := func(u string) (*http.Response, error) {
		req, err := http.NewRequestWithContext(ctx, "GET", u, nil)
		if err != nil {
			return nil, err
		}
		req.Header.Set("User-Agent", agent)
		return hc.Do(req)
	}
	r, err := get(itunesURL + "?" + q.Encode())
	if err != nil {
		return nil, err
	}
	defer r.Body.Close()
	if r.StatusCode != http.StatusOK {
		return nil, fmt.Errorf("the iTunes search answered %d", r.StatusCode)
	}
	var v struct{ Results []itunesResult }
	if err := json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&v); err != nil {
		return nil, err
	}
	for _, x := range v.Results {
		if x.ArtworkURL == "" || !alike(x.TrackName, title) || (artist != "" && !alike(x.ArtistName, artist)) {
			continue
		}
		p, err := get(strings.Replace(x.ArtworkURL, "100x100bb", "600x600bb", 1))
		if err != nil {
			return nil, err
		}
		defer p.Body.Close()
		if p.StatusCode != http.StatusOK {
			return nil, fmt.Errorf("the picture answered %d", p.StatusCode)
		}
		return io.ReadAll(io.LimitReader(p.Body, 4<<20))
	}
	return nil, nil
}

// missing: the songs with no picture in their files, not yet looked for online
func (a *artStore) missing() []string {
	a.mu.Lock()
	defer a.mu.Unlock()
	var ids []string
	for id := range a.songs {
		if a.have[id] == 'x' {
			ids = append(ids, id)
		}
	}
	return ids
}

// find looks the songs with none up online; false if a look-up is going already.
func (a *artStore) find(ctx context.Context, agent string, changed func()) bool {
	j := &a.job
	j.mu.Lock()
	if j.Running {
		j.mu.Unlock()
		return false
	}
	ids := a.missing()
	j.Running, j.Total, j.Done, j.Found, j.Missed, j.Error = true, len(ids), 0, []string{}, []string{}, ""
	j.mu.Unlock()
	go func() {
		hc := &http.Client{Timeout: 20 * time.Second}
		var last time.Time
		for _, id := range ids {
			if wait := itunesGap - time.Since(last); wait > 0 {
				select {
				case <-ctx.Done():
				case <-time.After(wait):
				}
			}
			if ctx.Err() != nil {
				break
			}
			a.mu.Lock()
			song := a.songs[id]
			a.mu.Unlock()
			tags := songTags{}
			if !hasExt(song.path, ".zip") && !hasExt(song.path, ".txt") && !hasExt(song.path, ".kar") && !hasExt(song.path, ".mid") && !hasExt(song.path, ".midi") {
				tags, _ = audioInfo(song.path)
			}
			artist, title, _ := whoWhat(song.name, tags)
			img, err := itunesArt(ctx, hc, agent, artist, title)
			last = time.Now()
			c := byte('y')
			if err == nil && img != nil {
				if e := a.save(id, img); e == nil {
					c = 'w'
				} else {
					log.Printf("art: %s: %v", song.name, e)
				}
			}
			a.mu.Lock()
			if err == nil {
				a.mark(id, c)
			}
			a.mu.Unlock()
			j.mu.Lock()
			j.Done++
			if c == 'w' {
				j.Found = append(j.Found, song.name)
			} else if len(j.Missed) < lyricsMiss {
				j.Missed = append(j.Missed, song.name)
			}
			if err != nil {
				j.Error = err.Error()
				log.Printf("art: %s: %v", song.name, err)
			}
			j.mu.Unlock()
			if c == 'w' {
				changed()
			}
			if err != nil { // can't reach it: no use asking for the rest
				break
			}
		}
		j.mu.Lock()
		j.Running = false
		j.mu.Unlock()
	}()
	return true
}
