// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package main

// Words for songs that have none, from lrclib.net (a free, open database of timed lyrics). The host asks for it
// (POST /api/lyrics/find): the song folders are walked as library.c walks them, and each audio file with no .cdg,
// .lrc or UltraStar chart beside it is looked up by its tags (else its file name) and length. A timed match is
// written beside it as <name>.lrc, never over a file that is there, and the module rescans: the song is in the list.
// One request at a time, a gap between, Retry-After heeded (lrclib.net's rules for going through a library).

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"math"
	"math/rand/v2"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"sync"
	"time"
)

var (
	lrclibURL = "https://lrclib.net" // tests use a stand-in
	lyricsGap = 300 * time.Millisecond
	audioExts = []string{".mp3", ".ogg", ".flac", ".wav"} // library.c's k_audio_ext, in its order: an earlier one wins a twin
)

const (
	scanDepth  = 3 // KAR_SCAN_DEPTH
	lyricsMiss = 100
)

// bareSong: an audio file the library leaves out for want of words.
type bareSong struct {
	Path, Name string
}

// lyricsJob: how a look-up is going, for the host's page.
type lyricsJob struct {
	mu      sync.Mutex
	Running bool     `json:"running"`
	Total   int      `json:"total"`
	Done    int      `json:"done"`
	Found   []string `json:"found"`
	Missed  []string `json:"missed"`
	Error   string   `json:"error,omitempty"`
}

func (j *lyricsJob) view(bare int) msg {
	j.mu.Lock()
	defer j.mu.Unlock()
	return msg{"running": j.Running, "total": j.Total, "done": j.Done, "found": j.Found, "missed": j.Missed, "error": j.Error, "bare": bare}
}

func hasExt(name, ext string) bool { return strings.EqualFold(filepath.Ext(name), ext) }

func stemOf(name string) string { return strings.TrimSuffix(name, filepath.Ext(name)) }

// findBare walks the song folders (up to scanDepth below each) for audio the library can't list.
func findBare(dirs []string) []bareSong {
	var out []bareSong
	var walk func(dir string, depth int)
	walk = func(dir string, depth int) {
		ents, err := os.ReadDir(dir)
		if err != nil {
			return
		}
		stems := map[string]map[string]bool{} // lower-case stem -> lower-case extensions
		charts := false
		for _, e := range ents {
			nm := e.Name()
			if strings.HasPrefix(nm, ".") {
				continue
			}
			if e.IsDir() {
				if depth < scanDepth {
					walk(filepath.Join(dir, nm), depth+1)
				}
				continue
			}
			st := strings.ToLower(stemOf(nm))
			if stems[st] == nil {
				stems[st] = map[string]bool{}
			}
			stems[st][strings.ToLower(filepath.Ext(nm))] = true
			if !charts && hasExt(nm, ".txt") && isChart(filepath.Join(dir, nm)) {
				charts = true
			}
		}
		if charts { // audio beside a chart is its song, or its instrumental or vocals
			return
		}
		for _, e := range ents {
			nm := e.Name()
			if e.IsDir() || strings.HasPrefix(nm, ".") {
				continue
			}
			x := -1
			for i, a := range audioExts {
				if hasExt(nm, a) {
					x = i
				}
			}
			if x < 0 {
				continue
			}
			has := stems[strings.ToLower(stemOf(nm))]
			if has[".cdg"] || has[".lrc"] {
				continue
			}
			twin := false
			for _, a := range audioExts[:x] {
				twin = twin || has[a]
			}
			if !twin {
				out = append(out, bareSong{Path: filepath.Join(dir, nm), Name: stemOf(nm)})
			}
		}
	}
	for _, d := range dirs {
		if d != "" {
			walk(d, 0)
		}
	}
	return out
}

// isChart: an UltraStar chart says #TITLE near its top.
func isChart(path string) bool {
	f, err := os.Open(path)
	if err != nil {
		return false
	}
	defer f.Close()
	b := make([]byte, 4096)
	n, _ := f.Read(b)
	return strings.Contains(strings.ToUpper(string(b[:n])), "#TITLE")
}

// discCode: "SF001-01" or "VSPH01-101" before " - Artist - Title" (kar_sort_name's rule: only with both after it)
var discCode = regexp.MustCompile(`^[A-Za-z]*\d[A-Za-z0-9]*([-_][A-Za-z0-9]+)*$`)

var (
	labelRe  = regexp.MustCompile(`(?i)(^|\s-\s)(artist|title):\s*(\S)`)
	spacesRe = regexp.MustCompile(`\s+`)
	dashRe   = regexp.MustCompile(`([\p{L}\p{N}])- `)
	// a year at the end, in brackets or bare, then perhaps a key or karaoke tag ("(1978) Am", "2021 F", "(2020)C", "1983 Db 1")
	yearRe = regexp.MustCompile(`^(.*?)(?:\s*[(\[](?:19|20)\d\d[)\]]|([)\]])\s*(?:19|20)\d\d|\s+(?:19|20)\d\d)(?:\s*(?:[A-G][#b]?m?|K\d)(?:\s+\d)?)?\s*$`)
)

// tidyName is the module's kar_tidy_name (library.c): underscores are spaces, "Artist:" / "Title:" labels go, "Artist- Title"
// is split, and a year at the end goes with the key tag after it. Keep the two alike.
func tidyName(s string) string {
	s = strings.TrimSpace(spacesRe.ReplaceAllString(strings.ReplaceAll(s, "_", " "), " "))
	if !strings.Contains(s, " - ") {
		s = dashRe.ReplaceAllString(s, "$1 - ")
	}
	s = labelRe.ReplaceAllString(s, "$1$3")
	if m := yearRe.FindStringSubmatch(s); m != nil {
		if t := m[1] + m[2]; t != "" && !strings.HasSuffix(t, "-") && t != s {
			return t
		}
	}
	return s
}

// whoWhat: the artist and title, from the tags if they have both, else from "Artist - Title" in the file name.
func whoWhat(name string, t songTags) (artist, title, album string) {
	if t.Artist != "" && t.Title != "" {
		return t.Artist, tidyName(t.Title), t.Album
	}
	parts := strings.Split(tidyName(name), " - ")
	if len(parts) >= 3 && discCode.MatchString(strings.TrimSpace(parts[0])) {
		parts = parts[1:]
	}
	for i := range parts {
		parts[i] = strings.TrimSpace(strings.ReplaceAll(parts[i], "_", " "))
	}
	if len(parts) == 1 {
		return "", parts[0], ""
	}
	return parts[0], strings.Join(parts[1:], " - "), ""
}

type lrclibRecord struct {
	TrackName    string  `json:"trackName"`
	ArtistName   string  `json:"artistName"`
	Duration     float64 `json:"duration"`
	Instrumental bool    `json:"instrumental"`
	SyncedLyrics string  `json:"syncedLyrics"`
}

type lrclib struct {
	hc    *http.Client
	agent string
	last  time.Time
}

// get: one request, after the gap since the last, again after a 429 / 503's Retry-After (three tries).
func (c *lrclib) get(ctx context.Context, path string, q url.Values, v any) (int, error) {
	for try := 0; ; try++ {
		if wait := lyricsGap - time.Since(c.last); wait > 0 {
			select {
			case <-ctx.Done():
				return 0, ctx.Err()
			case <-time.After(wait):
			}
		}
		req, err := http.NewRequestWithContext(ctx, "GET", lrclibURL+path+"?"+q.Encode(), nil)
		if err != nil {
			return 0, err
		}
		req.Header.Set("User-Agent", c.agent)
		a, err := c.hc.Do(req)
		c.last = time.Now()
		if err != nil {
			return 0, err
		}
		if (a.StatusCode == http.StatusTooManyRequests || a.StatusCode == http.StatusServiceUnavailable) && try < 3 {
			a.Body.Close()
			secs, _ := strconv.Atoi(a.Header.Get("Retry-After"))
			d := time.Duration(min(max(secs, 1), 60)) * time.Second
			d += time.Duration(rand.Int64N(int64(d) * 3 / 10))
			select {
			case <-ctx.Done():
				return 0, ctx.Err()
			case <-time.After(d):
			}
			continue
		}
		defer a.Body.Close()
		if a.StatusCode == http.StatusOK {
			err = json.NewDecoder(io.LimitReader(a.Body, 4<<20)).Decode(v)
		}
		return a.StatusCode, err
	}
}

// find: the timed words for a song, or "" (none, or only untimed ones). secs 0: length unknown.
func (c *lrclib) find(ctx context.Context, artist, title, album string, secs float64) (string, error) {
	if artist != "" && secs >= 1 && secs <= 3600 {
		q := url.Values{"artist_name": {artist}, "track_name": {title}, "duration": {strconv.Itoa(int(math.Round(secs)))}}
		if album != "" {
			q.Set("album_name", album)
		}
		var r lrclibRecord
		code, err := c.get(ctx, "/api/get", q, &r)
		if err != nil {
			return "", err
		}
		if code == http.StatusOK && !r.Instrumental && strings.TrimSpace(r.SyncedLyrics) != "" {
			return r.SyncedLyrics, nil
		}
		if code != http.StatusOK && code != http.StatusNotFound {
			return "", fmt.Errorf("lrclib.net answered %d", code)
		}
	}
	q := url.Values{"track_name": {title}}
	if artist != "" {
		q.Set("artist_name", artist)
	} else {
		q = url.Values{"q": {title}}
	}
	var rs []lrclibRecord
	code, err := c.get(ctx, "/api/search", q, &rs)
	if err != nil {
		return "", err
	}
	if code != http.StatusOK {
		return "", fmt.Errorf("lrclib.net answered %d", code)
	}
	best, off := "", 3.5 // within 3 s of the file's length; with no length, the first timed one
	for _, r := range rs {
		if r.Instrumental || strings.TrimSpace(r.SyncedLyrics) == "" {
			continue
		}
		d := math.Abs(r.Duration - secs)
		if secs == 0 {
			return r.SyncedLyrics, nil
		}
		if d < off {
			best, off = r.SyncedLyrics, d
		}
	}
	return best, nil
}

// writeLRC puts the words beside the song; an .lrc already there stays.
func writeLRC(song, artist, title, words string) error {
	path := strings.TrimSuffix(song, filepath.Ext(song)) + ".lrc"
	if _, err := os.Lstat(path); err == nil {
		return os.ErrExist
	}
	var b strings.Builder
	if artist != "" {
		fmt.Fprintf(&b, "[ar:%s]\n", artist)
	}
	fmt.Fprintf(&b, "[ti:%s]\n", title)
	b.WriteString(strings.TrimSpace(words))
	b.WriteString("\n")
	tmp := path + ".part"
	if err := os.WriteFile(tmp, []byte(b.String()), 0o644); err != nil {
		return err
	}
	return os.Rename(tmp, path)
}

// songDirs: where the module looks for songs (engine.c's dirs: its songs folder and KAR_EXTRA_DIR).
func (s *server) songDirs() []string {
	if d := os.Getenv("TK_SONG_DIRS"); d != "" {
		return filepath.SplitList(d)
	}
	return []string{filepath.Join(s.dir, "songs"), "/data/UserData/UserLibrary/Karaoke"}
}

// findLyrics goes through the songs without words; true if it started (false: one is going already).
func (s *server) findLyrics(ctx context.Context) bool {
	j := &s.lyr
	j.mu.Lock()
	if j.Running {
		j.mu.Unlock()
		return false
	}
	bare := findBare(s.songDirs())
	j.Running, j.Total, j.Done, j.Found, j.Missed, j.Error = true, len(bare), 0, []string{}, []string{}, ""
	j.mu.Unlock()
	go func() {
		c := &lrclib{hc: &http.Client{Timeout: 20 * time.Second}, agent: s.agent()}
		found := 0
		for _, b := range bare {
			t, secs := audioInfo(b.Path)
			artist, title, album := whoWhat(b.Name, t)
			words, err := c.find(ctx, artist, title, album, secs)
			if err == nil && words != "" {
				err = writeLRC(b.Path, artist, title, words)
				if err == nil {
					found++
				}
			}
			j.mu.Lock()
			j.Done++
			switch {
			case err == nil && words != "":
				j.Found = append(j.Found, b.Name)
			case err != nil && !errors.Is(err, os.ErrExist):
				j.Error = err.Error()
				log.Printf("lyrics: %s: %v", b.Name, err)
			}
			if words == "" && len(j.Missed) < lyricsMiss {
				j.Missed = append(j.Missed, b.Name)
			}
			stop := ctx.Err() != nil || (err != nil && !errors.Is(err, os.ErrExist))
			j.mu.Unlock()
			if stop { // can't reach it (or the service is closing): no use asking for the rest
				break
			}
		}
		if found > 0 {
			if _, err := s.ask(msg{"cmd": "rescan"}, ""); err != nil {
				log.Printf("lyrics: rescan: %v", err)
			}
		}
		j.mu.Lock()
		j.Running = false
		j.mu.Unlock()
	}()
	return true
}

// agent: who is asking, as lrclib.net wants it said (name, version, project page)
func (s *server) agent() string {
	v := "0"
	if b, err := os.ReadFile(filepath.Join(s.dir, "module.json")); err == nil {
		var m struct{ Version string }
		if json.Unmarshal(b, &m) == nil && m.Version != "" {
			v = m.Version
		}
	}
	return "TinyKaraoke v" + v + " (https://github.com/fleshinachair/tinykaraoke)"
}
