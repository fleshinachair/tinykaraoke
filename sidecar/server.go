// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"bytes"
	"compress/gzip"
	"context"
	"crypto/subtle"
	"embed"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"log"
	"mime"
	"net"
	"net/http"
	"net/netip"
	"net/url"
	"os"
	"path/filepath"
	"slices"
	"strconv"
	"strings"
	"sync"
	"time"
	"unicode"
	"unicode/utf8"
)

//go:embed web
var webFiles embed.FS

// the clips that keep a phone awake (web/awake.js): the Move has no mime.types to name them, and a phone may not play a
// video served as something else
func init() {
	mime.AddExtensionType(".webm", "video/webm")
	mime.AddExtensionType(".mp4", "video/mp4")
}

const (
	maxWho     = 31     // bytes: DUEL_NAME in src/dsp/duel.h, less its NUL
	vs         = " vs " // "Ann vs Zoe": a duel (DUEL_SEP)
	maxStreams = 100
	heartbeat  = 15 * time.Second
	pinTries   = 5 // wrong PINs a minute from one address
)

type position struct {
	gen     uint32
	ms      int64
	playing bool
	at      time.Time
}

// savedState is /tmp/tinykaraoke_queue.json.
// the TV page's ambient background (sidecar/web/ambient.js)
const (
	bgOff    = "off"
	bgAurora = "aurora"
	bgBokeh  = "bokeh"
	bgSwirl  = "swirl"
)

func validBg(m string) bool { return m == bgOff || m == bgAurora || m == bgBokeh || m == bgSwirl }

type savedState struct {
	Boot    string   `json:"boot"`    // the Move's, then: /tmp is on its disk, and last week's queue is nobody's
	Session string   `json:"session"` // the module's, when the queue was as below
	Lock    bool     `json:"lock"`    // only the host has the controls: so until a host says otherwise
	Bg      string   `json:"bg"`      // the TV's background: off, aurora, bokeh or swirl
	Queue   []queued `json:"queue"`
	Tops    []top    `json:"tops"`
}

type server struct {
	cfg      config
	dir      string // the module's folder: now-playing.cdg is there
	savePath string
	port     int
	cast     *caster
	moveTVs  []tv // the list on the Move's screen

	mu        sync.Mutex
	conn      net.Conn
	seq       uint32
	waiting   map[uint32]chan ack
	saved     savedState
	newOwners map[uint32]string // entries we asked for that no state has shown yet
	restore   []queued
	restoring bool
	ip        string

	presets, harmonies []string
	songs              map[string]string // id -> name
	songsGz            []byte            // [[id, name], ...], gzipped
	now                dspState
	pos                position
	words, notes       json.RawMessage
	lyr                lyricsJob // words looked up on lrclib.net (lyrics.go)
	findTold           [2]string // what the module has been told of the look-ups (finds.go)
	findTimer          *time.Timer
	art                *artStore // the songs' pictures (art.go)
	wordsGen           uint32
	viz                string // the song's loudness profile, base64 (viz.h), "" not ready
	vizGen             uint32
	vizHz              int
	vizRev             uint64

	stateRev, posRev, songsRev, wordsRev, endedRev uint64
	streams                                        map[chan struct{}]bool // true: a TV page, which gets the meter too
	watchers                                       int                    // how many of those
	live                                           json.RawMessage
	liveRev                                        uint64
	scoreSeen                                      int // the last score's id, -1 not known yet
	onDisk                                         []byte
	tries                                          map[string][]time.Time
}

func newServer(cfg config, dir, savePath string) *server {
	s := &server{cfg: cfg, dir: dir, savePath: savePath, port: cfg.Port,
		waiting: map[uint32]chan ack{}, newOwners: map[uint32]string{}, songs: map[string]string{},
		streams: map[chan struct{}]bool{}, tries: map[string][]time.Time{}}
	s.now.NextIn, s.now.Best, s.scoreSeen = -1, -1, -1
	s.cast = &caster{changed: func() {
		s.mu.Lock()
		s.tellCast()
		s.changed()
		s.mu.Unlock()
	}, air: airplayer{prog: findAirplay(dir), dir: dir, feed: s.feedTV}}
	s.art = newArtStore(dir)
	go s.art.run(context.Background(), s.artChanged)
	s.setLibrary(nil)
	s.saved.Lock = true
	s.saved.Bg = bgBokeh
	if b, err := os.ReadFile(savePath); err == nil {
		if err := json.Unmarshal(b, &s.saved); err != nil {
			log.Printf("%s: %v (starting with an empty queue)", savePath, err)
			s.saved = savedState{Lock: true, Bg: bgBokeh}
		}
	}
	if b := bootID(); s.saved.Boot != b {
		s.saved = savedState{Boot: b, Lock: s.saved.Lock, Bg: s.saved.Bg}
	}
	if s.saved.Tops == nil {
		s.saved.Tops = []top{}
	}
	if !validBg(s.saved.Bg) {
		s.saved.Bg = bgBokeh
	}
	return s
}

// bootID changes each time the Move is switched on ("" where there is none).
var bootID = func() string {
	b, _ := os.ReadFile("/proc/sys/kernel/random/boot_id")
	return strings.TrimSpace(string(b))
}

// save writes the queue file. s.mu is held. The queue is at most 32 songs, so a few kB when it changes.
func (s *server) save() {
	b, err := json.Marshal(s.saved)
	if bytes.Equal(b, s.onDisk) {
		return // most changes are a slider or the voice's level, and this is the Move's flash
	}
	if err == nil {
		err = writeFile(s.savePath, b)
	}
	if err == nil {
		s.onDisk = b
	}
	if err != nil {
		log.Printf("can't save the queue: %v", err)
	}
}

// wake and changed tell the event streams to look again. s.mu is held.
func (s *server) wake() {
	for ch := range s.streams {
		poke(ch)
	}
}

func poke(ch chan struct{}) {
	select {
	case ch <- struct{}{}:
	default: // it has a wake-up waiting already
	}
}

// watching counts the TV pages, and has the module send the meter while there is one. s.mu is held.
func (s *server) watching(d int) {
	was := s.watchers
	s.watchers += d
	if was == 0 {
		s.tell(msg{"cmd": "live", "on": 1})
	} else if s.watchers == 0 {
		s.tell(msg{"cmd": "live", "on": 0})
	}
}

func (s *server) changed() {
	s.stateRev++
	s.wake()
}

// artChanged: a song's picture came; the pages look again
func (s *server) artChanged() {
	s.mu.Lock()
	s.changed()
	s.mu.Unlock()
}

// setLibrary: [id, name, its file, its other file]; the phones get only [id, name].
func (s *server) setLibrary(songs [][4]string) {
	m := make(map[string]string, len(songs))
	list := make([][2]string, 0, len(songs))
	for _, x := range songs {
		m[x[0]] = x[1]
		list = append(list, [2]string{x[0], x[1]})
	}
	s.art.setSongs(songs)
	var gz bytes.Buffer
	w := gzip.NewWriter(&gz)
	json.NewEncoder(w).Encode(list) // to memory: can't fail
	w.Close()
	s.songs, s.songsGz = m, gz.Bytes()
	s.songsRev++
}

// ---------------------------------------------------------------- the address phones use

// lanIP picks the address to show: Wi-Fi first, then any other private one. The Move's USB network
// only reaches the computer it is plugged into.
func lanIP() string {
	ifs, err := net.Interfaces()
	if err != nil {
		return ""
	}
	best, bestScore := "", -1
	for _, i := range ifs {
		if i.Flags&net.FlagUp == 0 || i.Flags&net.FlagLoopback != 0 {
			continue
		}
		addrs, _ := i.Addrs()
		for _, a := range addrs {
			n, ok := a.(*net.IPNet)
			if !ok || n.IP.To4() == nil || n.IP.IsLinkLocalUnicast() {
				continue
			}
			name, sc := strings.ToLower(i.Name), 1
			if n.IP.IsPrivate() {
				sc += 4
			}
			if strings.HasPrefix(name, "wl") || strings.Contains(name, "wi-fi") {
				sc += 8
			}
			if strings.HasPrefix(name, "usb") || strings.HasPrefix(name, "docker") || strings.HasPrefix(name, "veth") || strings.Contains(name, "wsl") {
				sc = 0
			}
			if sc > bestScore {
				best, bestScore = n.IP.String(), sc
			}
		}
	}
	return best
}

func (s *server) joinURL() string {
	if s.ip == "" {
		return ""
	}
	return fmt.Sprintf("http://%s:%d", s.ip, s.port)
}

// sendJoin gives the Move's screen the address for its QR code. s.mu is held.
func (s *server) sendJoin() {
	if u := s.joinURL(); u != "" {
		s.tell(msg{"cmd": "join", "url": u, "pin": s.cfg.Pin})
	} else {
		s.tell(msg{"cmd": "join"})
	}
}

func (s *server) watchAddress(ctx context.Context) {
	t := time.NewTicker(5 * time.Second)
	defer t.Stop()
	for {
		ip := lanIP()
		s.mu.Lock()
		if ip != s.ip {
			s.ip = ip
			log.Printf("address: %s", s.joinURL())
			s.sendJoin()
			s.changed()
		}
		s.mu.Unlock()
		select {
		case <-ctx.Done():
			return
		case <-t.C:
		}
	}
}

// ---------------------------------------------------------------- who is asking

const (
	hostCookie  = "tkq_host"
	guestCookie = "tkq_guest"
)

func (s *server) isHost(r *http.Request) bool {
	c, err := r.Cookie(hostCookie)
	return err == nil && subtle.ConstantTimeCompare([]byte(c.Value), []byte(s.cfg.hostToken())) == 1
}

// guest is this phone's own id: it may take its own songs off the queue.
func guest(r *http.Request) string {
	if c, err := r.Cookie(guestCookie); err == nil && len(c.Value) == 24 {
		return c.Value
	}
	return ""
}

// ownHost: the names this server answers to. Anything else is another site's name pointed at our address
// (DNS rebinding), whose pages must not get in.
func ownHost(hostport string) bool {
	h := hostport
	if x, _, err := net.SplitHostPort(hostport); err == nil {
		h = x
	}
	h = strings.ToLower(strings.Trim(h, "[]"))
	if _, err := netip.ParseAddr(h); err == nil {
		return true
	}
	return h == "localhost" || (h != "" && !strings.Contains(h, ".")) || strings.HasSuffix(h, ".local")
}

func (s *server) guard(next http.Handler) http.Handler {
	return http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if !ownHost(r.Host) {
			http.Error(w, "wrong host name", http.StatusMisdirectedRequest)
			return
		}
		if r.Method != http.MethodGet && r.Method != http.MethodHead {
			// another site's page can't act through a phone that is signed in here
			if o := r.Header.Get("Origin"); o != "" {
				if u, err := url.Parse(o); err != nil || u.Host != r.Host {
					fail(w, http.StatusForbidden, "wrong origin")
					return
				}
			}
			if r.Method == http.MethodPost && !strings.HasPrefix(r.Header.Get("Content-Type"), "application/json") {
				fail(w, http.StatusUnsupportedMediaType, "JSON only")
				return
			}
			r.Body = http.MaxBytesReader(w, r.Body, 4096)
		}
		h := w.Header()
		h.Set("X-Content-Type-Options", "nosniff")
		h.Set("Referrer-Policy", "no-referrer")
		h.Set("Content-Security-Policy", "default-src 'self'; img-src 'self' data:; frame-ancestors 'self'; base-uri 'none'; form-action 'self'")
		next.ServeHTTP(w, r)
	})
}

func (s *server) hostOnly(f http.HandlerFunc) http.HandlerFunc {
	return func(w http.ResponseWriter, r *http.Request) {
		if !s.isHost(r) {
			fail(w, http.StatusForbidden, "That's for the host: sign in at /host")
			return
		}
		f(w, r)
	}
}

// ---------------------------------------------------------------- answers

func reply(w http.ResponseWriter, v any) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	json.NewEncoder(w).Encode(v)
}

func fail(w http.ResponseWriter, code int, why string) {
	w.Header().Set("Content-Type", "application/json")
	w.Header().Set("Cache-Control", "no-store")
	w.WriteHeader(code)
	json.NewEncoder(w).Encode(msg{"error": why})
}

func body(w http.ResponseWriter, r *http.Request, v any) bool {
	if err := json.NewDecoder(r.Body).Decode(v); err != nil {
		fail(w, http.StatusBadRequest, "can't read that")
		return false
	}
	return true
}

// did answers for a command given to the module.
func did(w http.ResponseWriter, a ack, err error, refused string) {
	switch {
	case err == nil:
		reply(w, msg{"ok": true, "id": a.ID})
	case errors.Is(err, errRefused):
		fail(w, http.StatusConflict, refused)
	case errors.Is(err, errClosed):
		fail(w, http.StatusServiceUnavailable, err.Error())
	default:
		fail(w, http.StatusGatewayTimeout, err.Error())
	}
}

// cleanName makes a singer's name fit to show: no control characters, single spaces, at most maxWho bytes.
func cleanName(s string) string {
	s = strings.Join(strings.FieldsFunc(s, func(r rune) bool { return unicode.IsSpace(r) || unicode.IsControl(r) || r == utf8.RuneError }), " ")
	for len(s) > maxWho {
		_, n := utf8.DecodeLastRuneInString(s)
		s = s[:len(s)-n]
	}
	return strings.TrimSpace(s)
}

// singers is who sings: one, or two who pass the mic.
func singers(one, other string) string {
	one, other = cleanName(one), cleanName(other)
	if one == "" || other == "" {
		return one
	}
	return strings.ReplaceAll(one, vs, " & ") + vs + strings.ReplaceAll(other, vs, " & ")
}

// ---------------------------------------------------------------- what the pages see

type viewItem struct {
	ID   uint32 `json:"id"`
	Song string `json:"song"`
	Name string `json:"name"`
	Who  string `json:"who"`
	Mine bool   `json:"mine"`
	Art  bool   `json:"art"` // /api/art/<song> has its picture
}

// view is the "state" event. s.mu is held.
func (s *server) view(host bool, me string) []byte {
	q := make([]viewItem, 0, len(s.now.Queue))
	for _, x := range s.now.Queue {
		q = append(q, viewItem{x.ID, x.Song, x.Name, x.Who, me != "" && x.Owner == me, s.art.has(x.Song)})
	}
	n := s.now
	v := msg{
		"connected": s.conn != nil, "host": host, "lock": s.saved.Lock, "url": s.joinURL(),
		"now": msg{"gen": n.Gen, "cdg": n.Cdg, "dur_ms": n.DurMs, "playing": n.Playing == 1, "buffering": n.Buffering == 1,
			"loading": n.Loading == 1, "ended": n.Ended == 1, "next_in": n.NextIn, "best": n.Best, "song": n.Song, "name": n.Name, "who": n.Who, "msg": n.Msg, "art": n.Song != "" && s.art.has(n.Song)},
		"queue": q, "params": n.Params, "score": n.Score, "turns": append([]int64{}, n.Turns...), "breaks": append([][2]int64{}, n.Breaks...), "tops": s.saved.Tops, "presets": s.presets, "harmonies": s.harmonies,
		"songs_rev": s.songsRev, "words_rev": s.wordsRev, "viz_rev": s.vizRev, "bg": s.saved.Bg, "art_rev": s.art.revision(),
	}
	if host {
		v["cast"] = s.cast.view()
	}
	b, _ := json.Marshal(v)
	return b
}

func (s *server) viewPos() []byte {
	b, _ := json.Marshal(msg{"gen": s.pos.gen, "pos_ms": s.pos.ms, "playing": s.pos.playing, "age_ms": time.Since(s.pos.at).Milliseconds()})
	return b
}

func (s *server) events(w http.ResponseWriter, r *http.Request) {
	host, me := s.isHost(r), guest(r)
	ch := make(chan struct{}, 1)
	s.mu.Lock()
	if len(s.streams) >= maxStreams {
		s.mu.Unlock()
		fail(w, http.StatusServiceUnavailable, "too many phones")
		return
	}
	live := r.URL.Query().Get("live") == "1"
	s.streams[ch] = live
	if live {
		s.watching(1)
	}
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.streams, ch)
		if live {
			s.watching(-1)
		}
		s.mu.Unlock()
	}()
	h := w.Header()
	h.Set("Content-Type", "text/event-stream")
	h.Set("Cache-Control", "no-store")
	h.Set("X-Accel-Buffering", "no")
	rc := http.NewResponseController(w)
	rc.SetReadDeadline(time.Time{}) // ReadTimeout is for requests, not for a stream that stays open

	// each stream keeps what it has sent, and sends what is newer: a slow phone misses steps, not the result
	var state, pos, ended, meter uint64
	first := true
	beat := time.NewTicker(heartbeat)
	defer beat.Stop()
	ping := false
	for {
		var out bytes.Buffer
		s.mu.Lock()
		if first || s.stateRev != state {
			fmt.Fprintf(&out, "event: state\ndata: %s\n\n", s.view(host, me))
		}
		if first || s.posRev != pos {
			fmt.Fprintf(&out, "event: pos\ndata: %s\n\n", s.viewPos())
		}
		if !first && s.endedRev != ended {
			out.WriteString("event: ended\ndata: {}\n\n")
		}
		if live && s.live != nil && (first || s.liveRev != meter) {
			fmt.Fprintf(&out, "event: live\ndata: %s\n\n", s.live)
		}
		state, pos, ended, meter, first = s.stateRev, s.posRev, s.endedRev, s.liveRev, false
		s.mu.Unlock()
		if ping && out.Len() == 0 {
			out.WriteString(": still here\n\n")
		}
		ping = false
		if out.Len() > 0 {
			rc.SetWriteDeadline(time.Now().Add(10 * time.Second))
			if _, err := w.Write(out.Bytes()); err != nil || rc.Flush() != nil {
				return
			}
		}
		select {
		case <-r.Context().Done():
			return
		case <-time.After(40 * time.Millisecond): // at most 25 updates a second
		}
		select {
		case <-r.Context().Done():
			return
		case <-ch:
		case <-beat.C:
			ping = true
		}
	}
}

// ---------------------------------------------------------------- the API

// what guests may never change: they can make the room howl, or silence the singer
var hostParams = []string{"mic_gain", "speaker", "mic_mute"}

func (s *server) handler() http.Handler {
	m := http.NewServeMux()
	web, err := fs.Sub(webFiles, "web")
	if err != nil {
		panic(err)
	}
	page := func(name string) http.HandlerFunc {
		return func(w http.ResponseWriter, r *http.Request) {
			if guest(r) == "" {
				http.SetCookie(w, &http.Cookie{Name: guestCookie, Value: randomHex(12), Path: "/", HttpOnly: true, SameSite: http.SameSiteLaxMode, MaxAge: 30 * 86400})
			}
			w.Header().Set("Cache-Control", "no-cache")
			http.ServeFileFS(w, r, web, name)
		}
	}
	m.HandleFunc("GET /{$}", page("app.html"))
	m.HandleFunc("GET /host", page("app.html"))
	lyrics := page("lyrics.html")
	m.HandleFunc("GET /lyrics", func(w http.ResponseWriter, r *http.Request) {
		s.cast.pageOpened(r.URL.Query().Get("tv"))
		lyrics(w, r)
	})
	m.HandleFunc("GET /static/{file}", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Cache-Control", "no-cache")
		http.ServeFileFS(w, r, web, r.PathValue("file"))
	})

	m.HandleFunc("GET /api/events", s.events)
	m.HandleFunc("GET /api/state", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		b := s.view(s.isHost(r), guest(r))
		s.mu.Unlock()
		reply(w, json.RawMessage(b))
	})
	m.HandleFunc("GET /api/songs", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		b := s.songsGz
		s.mu.Unlock()
		w.Header().Set("Content-Type", "application/json")
		w.Header().Set("Cache-Control", "no-store")
		if strings.Contains(r.Header.Get("Accept-Encoding"), "gzip") {
			w.Header().Set("Content-Encoding", "gzip")
			w.Write(b)
			return
		}
		z, err := gzip.NewReader(bytes.NewReader(b))
		if err == nil {
			_, err = io.Copy(w, z)
		}
		if err != nil {
			log.Printf("songs: %v", err)
		}
	})
	m.HandleFunc("GET /api/lyrics", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		v := msg{"gen": s.wordsGen, "lines": s.words, "notes": s.notes}
		s.mu.Unlock()
		reply(w, v)
	})
	m.HandleFunc("GET /api/viz", func(w http.ResponseWriter, r *http.Request) {
		s.mu.Lock()
		v := msg{"gen": s.vizGen, "hz": s.vizHz, "d": s.viz}
		s.mu.Unlock()
		reply(w, v)
	})
	m.HandleFunc("GET /api/cdg", func(w http.ResponseWriter, r *http.Request) {
		w.Header().Set("Content-Type", "application/octet-stream")
		w.Header().Set("Cache-Control", "no-store")
		http.ServeFile(w, r, filepath.Join(s.dir, "now-playing.cdg"))
	})

	m.HandleFunc("POST /api/queue", func(w http.ResponseWriter, r *http.Request) {
		var q struct{ Song, Singer, Rival string }
		if !body(w, r, &q) {
			return
		}
		who := singers(q.Singer, q.Rival)
		if who == "" {
			fail(w, http.StatusBadRequest, "Who is singing?")
			return
		}
		s.mu.Lock()
		_, known := s.songs[q.Song]
		open := s.conn != nil
		s.mu.Unlock()
		if open && !known {
			fail(w, http.StatusNotFound, "That song isn't on the Move any more")
			return
		}
		a, err := s.ask(msg{"cmd": "queue_add", "song": q.Song, "who": who}, guest(r))
		did(w, a, err, "The queue is full: try again after the next song")
	})
	m.HandleFunc("DELETE /api/queue/{id}", func(w http.ResponseWriter, r *http.Request) {
		id, err := strconv.ParseUint(r.PathValue("id"), 10, 32)
		if err != nil {
			fail(w, http.StatusBadRequest, "can't read that")
			return
		}
		if !s.isHost(r) {
			me, mine := guest(r), false
			s.mu.Lock()
			for _, q := range s.now.Queue {
				mine = mine || (q.ID == uint32(id) && me != "" && q.Owner == me)
			}
			s.mu.Unlock()
			if !mine {
				fail(w, http.StatusForbidden, "Only the host, or whoever added it, can take that off")
				return
			}
		}
		a, err := s.ask(msg{"cmd": "queue_remove", "id": id}, "")
		did(w, a, err, "It has already left the queue")
	})
	m.HandleFunc("POST /api/queue/{id}/move", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		id, err := strconv.ParseUint(r.PathValue("id"), 10, 32)
		var q struct{ To int }
		if err != nil || !body(w, r, &q) {
			if err != nil {
				fail(w, http.StatusBadRequest, "can't read that")
			}
			return
		}
		a, err := s.ask(msg{"cmd": "queue_move", "id": id, "to": max(0, q.To)}, "")
		did(w, a, err, "It has already left the queue")
	}))
	m.HandleFunc("POST /api/control", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		var q struct {
			Action, Song, Singer, Rival string
			Ms                          int
		}
		if !body(w, r, &q) {
			return
		}
		c := msg{"cmd": q.Action}
		switch q.Action {
		case "play", "pause", "skip", "stop", "restart":
		case "clear":
			c["cmd"] = "queue_clear"
		case "seek":
			c["ms"] = max(0, q.Ms)
		case "load": // sing this now
			c["song"], c["who"] = q.Song, singers(q.Singer, q.Rival)
		default:
			fail(w, http.StatusBadRequest, "unknown action")
			return
		}
		a, err := s.ask(c, "")
		did(w, a, err, "Nothing to do that to")
	}))
	m.HandleFunc("POST /api/rescan", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		a, err := s.ask(msg{"cmd": "rescan"}, "")
		did(w, a, err, "Can't rescan now")
	}))
	// the songs' pictures (art.go): anyone may see one; looking them up online is the host's (it sends the names out)
	m.HandleFunc("GET /api/art/{id}", func(w http.ResponseWriter, r *http.Request) {
		id := r.PathValue("id")
		if len(id) != 16 || strings.Trim(id, "0123456789abcdef") != "" || !s.art.has(id) {
			http.NotFound(w, r)
			return
		}
		w.Header().Set("Cache-Control", "max-age=86400") // the pages ask with ?r=<art_rev>
		http.ServeFile(w, r, filepath.Join(s.art.dir, id+".jpg"))
	})
	m.HandleFunc("GET /api/art/find", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		reply(w, s.art.job.view(len(s.art.missing())))
	}))
	m.HandleFunc("POST /api/art/find", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		if !s.art.find(context.WithoutCancel(r.Context()), s.agent(), s.artChanged) {
			fail(w, http.StatusConflict, "Already looking")
			return
		}
		reply(w, s.art.job.view(-1))
	}))
	// songs without words: how many, and looking them up on lrclib.net (the host's, as it sends the names out)
	m.HandleFunc("GET /api/lyrics/find", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		s.lyr.mu.Lock()
		busy := s.lyr.Running
		s.lyr.mu.Unlock()
		bare := -1
		if !busy {
			bare = len(findBare(s.songDirs()))
		}
		reply(w, s.lyr.view(bare))
	}))
	m.HandleFunc("POST /api/lyrics/find", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		if !s.findLyrics(context.WithoutCancel(r.Context())) {
			fail(w, http.StatusConflict, "Already looking")
			return
		}
		reply(w, s.lyr.view(-1))
	}))
	m.HandleFunc("POST /api/param", func(w http.ResponseWriter, r *http.Request) {
		var q struct {
			Key string
			Val any
		}
		if !body(w, r, &q) {
			return
		}
		val, ok := "", false
		switch v := q.Val.(type) {
		case string:
			val, ok = v, true
		case float64:
			val, ok = strconv.FormatFloat(v, 'f', -1, 64), true
		}
		if !ok || len(val) > 40 {
			fail(w, http.StatusBadRequest, "can't read that")
			return
		}
		if !s.isHost(r) {
			s.mu.Lock()
			locked := s.saved.Lock
			s.mu.Unlock()
			if locked || slices.Contains(hostParams, q.Key) {
				fail(w, http.StatusForbidden, "The host has the controls")
				return
			}
		}
		a, err := s.ask(msg{"cmd": "param", "key": q.Key, "val": val}, "")
		did(w, a, err, "The Move doesn't take that")
	})
	m.HandleFunc("POST /api/lock", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		var q struct{ On bool }
		if !body(w, r, &q) {
			return
		}
		s.mu.Lock()
		s.saved.Lock = q.On
		if s.restore == nil && !s.restoring {
			s.save()
		}
		s.changed()
		s.mu.Unlock()
		reply(w, msg{"ok": true})
	}))
	m.HandleFunc("POST /api/bg", s.hostOnly(func(w http.ResponseWriter, r *http.Request) {
		var q struct{ Mode string }
		if !body(w, r, &q) {
			return
		}
		if !validBg(q.Mode) {
			fail(w, http.StatusBadRequest, "That isn't a background")
			return
		}
		s.mu.Lock()
		s.saved.Bg = q.Mode
		if s.restore == nil && !s.restoring {
			s.save()
		}
		s.changed()
		s.mu.Unlock()
		reply(w, msg{"ok": true})
	}))
	m.HandleFunc("GET /api/cast/devices", s.hostOnly(s.castDevices))
	m.HandleFunc("POST /api/cast/start", s.hostOnly(s.castStart))
	m.HandleFunc("POST /api/cast/code", s.hostOnly(s.castEnter))
	m.HandleFunc("POST /api/cast/stop", s.hostOnly(s.castStop))
	m.HandleFunc("POST /api/login", s.login)
	m.HandleFunc("POST /api/logout", func(w http.ResponseWriter, r *http.Request) {
		http.SetCookie(w, &http.Cookie{Name: hostCookie, Path: "/", MaxAge: -1})
		reply(w, msg{"ok": true})
	})
	return s.guard(m)
}

func (s *server) login(w http.ResponseWriter, r *http.Request) {
	var q struct{ Pin string }
	if !body(w, r, &q) {
		return
	}
	from, _, _ := net.SplitHostPort(r.RemoteAddr)
	s.mu.Lock()
	recent := slices.DeleteFunc(s.tries[from], func(t time.Time) bool { return time.Since(t) > time.Minute })
	right := subtle.ConstantTimeCompare([]byte(q.Pin), []byte(s.cfg.Pin)) == 1
	blocked := len(recent) >= pinTries
	if right && !blocked {
		delete(s.tries, from)
	} else if !blocked {
		s.tries[from] = append(recent, time.Now())
	} else {
		s.tries[from] = recent
	}
	if len(s.tries) > 1000 {
		clear(s.tries)
	}
	s.mu.Unlock()
	switch {
	case blocked:
		fail(w, http.StatusTooManyRequests, "Too many wrong PINs: wait a minute")
	case !right:
		fail(w, http.StatusForbidden, "That's not the PIN")
	default:
		http.SetCookie(w, &http.Cookie{Name: hostCookie, Value: s.cfg.hostToken(), Path: "/", HttpOnly: true, SameSite: http.SameSiteLaxMode, MaxAge: 30 * 86400})
		reply(w, msg{"ok": true})
	}
}
