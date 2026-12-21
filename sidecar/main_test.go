// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"bufio"
	"encoding/json"
	"fmt"
	"io"
	"net"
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

// fakeDSP stands in for the module: it keeps a queue and answers as src/dsp/engine.c does.
type fakeDSP struct {
	t       *testing.T
	c       net.Conn
	mu      sync.Mutex
	next    uint32
	queue   []queued
	params  map[string]any
	now     queued
	got     []map[string]any
	session string
	cast    string // the last state it was told
	casts   []string
	finds   map[string]string
	tvs     []string
}

func dial(t *testing.T, sock, session string, songs ...string) *fakeDSP {
	t.Helper()
	return dialWith(t, sock, session, nil, songs...)
}

// dialWith connects with songs queued already, as the module does when only the service restarted
func dialWith(t *testing.T, sock, session string, queue []queued, songs ...string) *fakeDSP {
	t.Helper()
	c, err := net.Dial("unix", sock)
	if err != nil {
		t.Fatal(err)
	}
	d := &fakeDSP{t: t, c: c, params: map[string]any{"echo": 10, "preset": "Clean Studio"}, session: session, queue: queue, finds: map[string]string{}}
	d.say(msg{"ev": "hello", "v": 1, "session": session, "presets": []string{"Clean Studio", "Vocoder"}, "harmonies": []string{"Off", "+3rd"}})
	d.library(songs...)
	d.state()
	go func() {
		r := bufio.NewScanner(c)
		for r.Scan() {
			var m map[string]any
			if json.Unmarshal(r.Bytes(), &m) == nil {
				d.run(m)
			}
		}
	}()
	t.Cleanup(func() { c.Close() })
	return d
}

func (d *fakeDSP) say(v any) {
	b, _ := json.Marshal(v)
	d.c.Write(append(b, '\n'))
}

func (d *fakeDSP) library(songs ...string) {
	l := [][2]string{}
	for _, s := range songs {
		l = append(l, [2]string{"id-" + s, s})
	}
	d.say(msg{"ev": "library", "songs": l})
}

func (d *fakeDSP) state() {
	q := d.queue
	if q == nil {
		q = []queued{}
	}
	d.say(msg{"ev": "state", "gen": 1, "dur_ms": 60000, "playing": 1, "next_in": -1, "name": d.now.Song, "who": d.now.Who, "params": d.params, "queue": q, "score": msg{"id": 0}})
}

func (d *fakeDSP) run(m map[string]any) {
	d.mu.Lock()
	defer d.mu.Unlock()
	d.got = append(d.got, m)
	ok, id := true, uint32(0)
	at := func() int { return slices.IndexFunc(d.queue, func(q queued) bool { return float64(q.ID) == m["id"] }) }
	switch m["cmd"] {
	case "queue_add":
		if ok = len(d.queue) < 4; ok {
			d.next++
			id = d.next
			d.queue = append(d.queue, queued{ID: id, Song: m["song"].(string), Who: m["who"].(string)})
		}
	case "queue_remove":
		if i := at(); i >= 0 {
			d.queue = slices.Delete(slices.Clone(d.queue), i, i+1)
		} else {
			ok = false
		}
	case "queue_move":
		if i := at(); i >= 0 {
			q := d.queue[i]
			d.queue = slices.Insert(slices.Delete(slices.Clone(d.queue), i, i+1), int(m["to"].(float64)), q)
		} else {
			ok = false
		}
	case "cast":
		d.cast = fmt.Sprint(m["n"], m["val"])
		d.casts = append(d.casts, d.cast)
	case "tv":
		d.tvs = append(d.tvs, m["val"].(string))
	case "find":
		d.finds[fmt.Sprint(m["n"])] = fmt.Sprint(m["val"])
	case "param":
		d.params[m["key"].(string)] = m["val"]
	case "skip":
		if ok = len(d.queue) > 0; ok {
			d.now, d.queue = d.queue[0], slices.Clone(d.queue[1:])
		}
	}
	if ok && m["cmd"] != "cast" && m["cmd"] != "tv" && m["cmd"] != "find" {
		d.state()
	}
	if s, has := m["seq"]; has {
		d.say(msg{"ev": "ack", "seq": s, "ok": ok, "id": id})
	}
}

// found is what the module was last told of a look-up (0 lyrics, 1 pictures)
func (d *fakeDSP) found(n string) string {
	d.mu.Lock()
	defer d.mu.Unlock()
	return d.finds[n]
}

func (d *fakeDSP) saw(cmd string) map[string]any {
	d.mu.Lock()
	defer d.mu.Unlock()
	for _, m := range slices.Backward(d.got) {
		if m["cmd"] == cmd {
			return m
		}
	}
	return nil
}

type rig struct {
	t    *testing.T
	dir  string
	sock string
	s    *server
	ul   net.Listener
	web  *httptest.Server
}

func start(t *testing.T, dir string) *rig {
	t.Helper()
	cfg, err := loadConfig(filepath.Join(dir, "queue.json"))
	if err != nil {
		t.Fatal(err)
	}
	r := &rig{t: t, dir: dir, sock: filepath.Join(dir, "s")}
	if r.ul, err = listenSocket(r.sock); err != nil {
		t.Fatal(err)
	}
	r.s = newServer(cfg, dir, filepath.Join(dir, "saved.json"))
	r.web = httptest.NewServer(r.s.handler())
	go r.s.serveDSP(r.ul)
	t.Cleanup(r.stop)
	return r
}

func (r *rig) stop() {
	r.ul.Close()
	r.s.hangUp()
	r.web.CloseClientConnections()
	r.web.Close()
}

// tempDir is short: a socket's path has to fit in 108 bytes.
func tempDir(t *testing.T) string {
	d, err := os.MkdirTemp("", "tkq")
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { os.RemoveAll(d) })
	return d
}

type phone struct {
	r *rig
	h *http.Client
}

type jar struct{ c map[string]*http.Cookie }

func (r *rig) phone() *phone {
	j := &jar{c: map[string]*http.Cookie{}}
	p := &phone{r, &http.Client{Transport: j}}
	if code, _ := p.do("GET", "/", ""); code != 200 {
		r.t.Fatalf("/: %d", code)
	}
	return p
}

func (j *jar) RoundTrip(q *http.Request) (*http.Response, error) {
	for _, c := range j.c {
		q.AddCookie(c)
	}
	a, err := http.DefaultTransport.RoundTrip(q)
	if err == nil {
		for _, c := range a.Cookies() {
			j.c[c.Name] = c
		}
	}
	return a, err
}

func (p *phone) do(method, path, body string) (int, string) {
	p.r.t.Helper()
	q, _ := http.NewRequest(method, p.r.web.URL+path, strings.NewReader(body))
	if method == "POST" {
		q.Header.Set("Content-Type", "application/json")
	}
	a, err := p.h.Do(q)
	if err != nil {
		p.r.t.Fatal(err)
	}
	defer a.Body.Close()
	b, _ := io.ReadAll(a.Body)
	return a.StatusCode, string(b)
}

func (p *phone) want(code int, method, path, body string) string {
	p.r.t.Helper()
	c, b := p.do(method, path, body)
	if c != code {
		p.r.t.Fatalf("%s %s %s: %d %s, want %d", method, path, body, c, b, code)
	}
	return b
}

type seen struct {
	Connected, Host, Lock bool
	Bg                    string
	VizRev                int `json:"viz_rev"`
	Queue                 []viewItem
	Params                map[string]any
	Now                   struct{ Who string }
}

func (p *phone) state() seen {
	p.r.t.Helper()
	var v seen
	if err := json.Unmarshal([]byte(p.want(200, "GET", "/api/state", "")), &v); err != nil {
		p.r.t.Fatal(err)
	}
	return v
}

func (p *phone) login() { p.want(200, "POST", "/api/login", fmt.Sprintf(`{"pin":%q}`, p.r.s.cfg.Pin)) }

func until(t *testing.T, what string, f func() bool) {
	t.Helper()
	for i := 0; i < 300; i++ {
		if f() {
			return
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("never: %s", what)
}

func add(song, who string) string { return fmt.Sprintf(`{"song":"id-%s","singer":%q}`, song, who) }

func TestQueue(t *testing.T) {
	r := start(t, tempDir(t))
	sam, ann := r.phone(), r.phone()
	sam.want(503, "POST", "/api/queue", add("A", "Sam"))
	d := dial(t, r.sock, "s1", "A", "B", "C")
	until(t, "songs", func() bool { _, b := sam.do("GET", "/api/songs", ""); return strings.Contains(b, `["id-B","B"]`) })

	sam.want(400, "POST", "/api/queue", add("A", "  \n "))
	sam.want(404, "POST", "/api/queue", add("Z", "Sam"))
	sam.want(200, "POST", "/api/queue", add("A", " Sam\tthe  Man "))
	ann.want(200, "POST", "/api/queue", add("B", strings.Repeat("é", 30)))
	v := sam.state()
	if len(v.Queue) != 2 || v.Queue[0].Who != "Sam the Man" || v.Queue[0].Name != "A" || !v.Queue[0].Mine || v.Queue[1].Mine || v.Queue[1].Who != strings.Repeat("é", 15) {
		t.Fatalf("queue: %+v", v.Queue)
	}

	// a guest takes off their own song only; the host any, and moves them
	ann.want(403, "DELETE", "/api/queue/1", "")
	ann.want(403, "POST", "/api/queue/2/move", `{"to":0}`)
	ann.want(403, "POST", "/api/control", `{"action":"skip"}`)
	ann.want(403, "POST", "/api/rescan", `{}`)
	ann.want(403, "POST", "/api/lock", `{"on":true}`)
	sam.want(200, "DELETE", "/api/queue/1", "")
	sam.want(200, "POST", "/api/queue", add("C", "Sam"))
	host := r.phone()
	host.login()
	host.want(200, "POST", "/api/queue/3/move", `{"to":0}`)
	if q := host.state().Queue; len(q) != 2 || q[0].ID != 3 || !host.state().Host {
		t.Fatalf("moved: %+v", q)
	}
	host.want(409, "DELETE", "/api/queue/99", "")
	host.want(200, "POST", "/api/control", `{"action":"skip"}`)
	if w := ann.state().Now.Who; w != "Sam" {
		t.Fatalf("now singing: %q", w)
	}
	host.want(400, "POST", "/api/control", `{"action":"delete_song"}`)

	// full
	for i := 0; i < 3; i++ {
		sam.want(200, "POST", "/api/queue", add("A", "Sam"))
	}
	sam.want(409, "POST", "/api/queue", add("A", "Sam"))
	_ = d
}

func TestControls(t *testing.T) {
	r := start(t, tempDir(t))
	d := dial(t, r.sock, "s1", "A")
	p, host := r.phone(), r.phone()
	host.login()
	until(t, "connected", func() bool { return p.state().Connected })
	if !p.state().Lock {
		t.Fatal("guests start without the controls")
	}
	p.want(403, "POST", "/api/param", `{"key":"echo","val":55}`)
	host.want(200, "POST", "/api/lock", `{"on":false}`)
	p.want(200, "POST", "/api/param", `{"key":"echo","val":55}`)
	if m := d.saw("param"); m["val"] != "55" || p.state().Params["echo"] != "55" {
		t.Fatalf("param: %v", m)
	}
	for _, k := range hostParams {
		p.want(403, "POST", "/api/param", fmt.Sprintf(`{"key":%q,"val":1}`, k))
		host.want(200, "POST", "/api/param", fmt.Sprintf(`{"key":%q,"val":1}`, k))
	}
	p.want(400, "POST", "/api/param", `{"key":"echo","val":{"a":1}}`)
	host.want(200, "POST", "/api/lock", `{"on":true}`)
	p.want(403, "POST", "/api/param", `{"key":"echo","val":1}`)
	host.want(200, "POST", "/api/param", `{"key":"echo","val":2}`)
	if !p.state().Lock {
		t.Fatal("the lock doesn't show")
	}
	host.want(200, "POST", "/api/lock", `{"on":false}`)
	if s := newServer(r.s.cfg, r.dir, r.s.savePath); s.saved.Lock {
		t.Fatal("forgot that the host opened them")
	}

	// the TV's background: the host's to choose, bokeh until then, and kept
	if p.state().Bg != "bokeh" {
		t.Fatalf("the default background: %q", p.state().Bg)
	}
	p.want(403, "POST", "/api/bg", `{"mode":"off"}`)
	host.want(400, "POST", "/api/bg", `{"mode":"fireworks"}`)
	host.want(200, "POST", "/api/bg", `{"mode":"aurora"}`)
	if p.state().Bg != "aurora" {
		t.Fatalf("the background didn't change: %q", p.state().Bg)
	}
	if s := newServer(r.s.cfg, r.dir, r.s.savePath); s.saved.Bg != "aurora" {
		t.Fatalf("forgot the background: %q", s.saved.Bg)
	}
	host.want(200, "POST", "/api/bg", `{"mode":"swirl"}`)
	if p.state().Bg != "swirl" {
		t.Fatal("no swirl")
	}
	host.want(200, "POST", "/api/bg", `{"mode":"bokeh"}`)
}

func TestQueueComesBack(t *testing.T) {
	dir := tempDir(t)
	r := start(t, dir)
	d := dial(t, r.sock, "s1", "A", "B", "C")
	sam, ann := r.phone(), r.phone()
	until(t, "songs", func() bool { _, b := sam.do("GET", "/api/songs", ""); return strings.Contains(b, "id-A") })
	sam.want(200, "POST", "/api/queue", add("A", "Sam"))
	ann.want(200, "POST", "/api/queue", add("B", "Ann"))
	sam.want(200, "POST", "/api/queue", add("C", "Sam"))

	// TinyKaraoke is closed and opened: an empty queue, and B has gone from the Move
	d.c.Close()
	until(t, "closed", func() bool { return !sam.state().Connected })
	d = dial(t, r.sock, "s2", "A", "C")
	back := func(p *phone) func() bool {
		return func() bool {
			q := p.state().Queue
			return len(q) == 2 && q[0].Name == "A" && q[1].Name == "C" && q[0].Mine && q[1].Mine
		}
	}
	// the stand-in takes any id, as the module wouldn't: take B off as it would have been refused
	until(t, "three back", func() bool {
		d.mu.Lock()
		defer d.mu.Unlock()
		return len(d.queue) == 3
	})
	ann.want(200, "DELETE", "/api/queue/2", "")
	until(t, "Sam's two", back(sam))

	// the service restarts while the module stays open: the module's queue is the truth, and whose is whose is kept
	before := d.queue
	r.stop()
	r2 := start(t, dir)
	d2 := dialWith(t, r2.sock, "s2", before, "A", "C")
	until(t, "the same queue", back(&phone{r2, sam.h}))
	time.Sleep(50 * time.Millisecond)
	if d2.saw("queue_add") != nil {
		t.Fatal("queued again what was there already")
	}

	// the Move was switched off in between: a new start
	r2.stop()
	was := bootID
	bootID = func() string { return "another" }
	defer func() { bootID = was }()
	if s := newServer(r2.s.cfg, dir, filepath.Join(dir, "saved.json")); len(s.saved.Queue) != 0 || len(r2.s.saved.Queue) != 2 {
		t.Fatalf("the last boot's queue: %+v", s.saved.Queue)
	}
}

func TestSignIn(t *testing.T) {
	dir := tempDir(t)
	r := start(t, dir)
	p := r.phone()
	for i := 0; i < pinTries; i++ {
		p.want(403, "POST", "/api/login", `{"pin":"0"}`)
	}
	p.want(429, "POST", "/api/login", fmt.Sprintf(`{"pin":%q}`, r.s.cfg.Pin))
	r.s.mu.Lock()
	clear(r.s.tries)
	r.s.mu.Unlock()
	p.login()
	if !p.state().Host {
		t.Fatal("not signed in")
	}
	p.want(200, "POST", "/api/logout", "{}")
	if p.state().Host {
		t.Fatal("still signed in")
	}
	again, err := loadConfig(filepath.Join(dir, "queue.json"))
	if err != nil || again != r.s.cfg || !pinRe.MatchString(again.Pin) {
		t.Fatalf("the PIN should stay: %+v %v", again, err)
	}
}

func TestOtherSites(t *testing.T) {
	r := start(t, tempDir(t))
	try := func(host, origin, ctype string) int {
		q, _ := http.NewRequest("POST", r.web.URL+"/api/logout", strings.NewReader("{}"))
		if host != "" {
			q.Host = host
		}
		if origin != "" {
			q.Header.Set("Origin", origin)
		}
		q.Header.Set("Content-Type", ctype)
		a, err := http.DefaultClient.Do(q)
		if err != nil {
			t.Fatal(err)
		}
		a.Body.Close()
		return a.StatusCode
	}
	for _, c := range []struct {
		host, origin, ctype string
		code                int
	}{
		{"", "", "application/json", 200},
		{"move.local:8088", "http://move.local:8088", "application/json", 200},
		{"move.local:8088", "http://move.local", "application/json", 403}, // Schwung's own pages, another port
		{"192.168.1.5:8088", "http://evil.example", "application/json", 403},
		{"evil.example:8088", "http://evil.example:8088", "application/json", 421},
		{"", "", "text/plain", 415},
		{"", "null", "application/json", 403},
	} {
		if got := try(c.host, c.origin, c.ctype); got != c.code {
			t.Errorf("%+v: %d", c, got)
		}
	}
}

// The phones' Lyrics tab shows the TV's page in a frame: our own pages may, others may not.
func TestLyricsInFrame(t *testing.T) {
	r := start(t, tempDir(t))
	for _, p := range []string{"/", "/lyrics?phone=1"} {
		a, err := http.Get(r.web.URL + p)
		if err != nil {
			t.Fatal(err)
		}
		a.Body.Close()
		if csp := a.Header.Get("Content-Security-Policy"); a.StatusCode != 200 || !strings.Contains(csp, "frame-ancestors 'self';") || a.Header.Get("X-Frame-Options") != "" {
			t.Errorf("%s: %d, %q", p, a.StatusCode, csp)
		}
	}
}

// awake.js's clips, as phones want them: named as video, and in pieces (Safari asks for a range first)
func TestAwakeClips(t *testing.T) {
	r := start(t, tempDir(t))
	for _, c := range []struct{ file, ctype string }{{"awake.webm", "video/webm"}, {"awake.mp4", "video/mp4"}} {
		q, _ := http.NewRequest("GET", r.web.URL+"/static/"+c.file, nil)
		q.Header.Set("Range", "bytes=0-1")
		a, err := http.DefaultClient.Do(q)
		if err != nil {
			t.Fatal(err)
		}
		b, _ := io.ReadAll(a.Body)
		a.Body.Close()
		if a.StatusCode != http.StatusPartialContent || a.Header.Get("Content-Type") != c.ctype || len(b) != 2 {
			t.Errorf("%s: %d %q %d bytes", c.file, a.StatusCode, a.Header.Get("Content-Type"), len(b))
		}
	}
}

func TestEvents(t *testing.T) {
	r := start(t, tempDir(t))
	p := r.phone()
	a, err := p.h.Get(r.web.URL + "/api/events")
	if err != nil {
		t.Fatal(err)
	}
	defer a.Body.Close()
	lines := make(chan string, 1000)
	go func() {
		sc := bufio.NewScanner(a.Body)
		for sc.Scan() {
			lines <- sc.Text()
		}
		close(lines)
	}()
	next := func(event, has string) {
		t.Helper()
		on := false
		for end := time.After(3 * time.Second); ; {
			select {
			case l := <-lines:
				if strings.HasPrefix(l, "event: ") {
					on = l == "event: "+event
				} else if on && strings.HasPrefix(l, "data: ") && strings.Contains(l, has) {
					return
				}
			case <-end:
				t.Fatalf("no %s with %s", event, has)
			}
		}
	}
	next("state", `"connected":false`)
	d := dial(t, r.sock, "s1", "A")
	next("state", `"connected":true`)
	d.say(msg{"ev": "pos", "gen": 1, "pos_ms": 1234, "playing": 1})
	next("pos", `"pos_ms":1234`)
	d.say(msg{"ev": "track_ended", "gen": 1})
	next("ended", "{}")
	d.say(msg{"ev": "words", "gen": 1, "lines": [][]any{{0, 10, [][]any{{0, 10, "la"}}}}, "notes": [][]int{{0, 10, 4, 1}}})
	until(t, "words", func() bool {
		_, b := p.do("GET", "/api/lyrics", "")
		return strings.Contains(b, `"la"`) && strings.Contains(b, `"notes":[[0,10,4,1]]`)
	})
	// the song's loudness profile, for the TV's background
	d.say(msg{"ev": "viz", "gen": 1, "hz": 25, "d": "AQID"})
	until(t, "viz", func() bool {
		_, b := p.do("GET", "/api/viz", "")
		return strings.Contains(b, `"d":"AQID"`) && strings.Contains(b, `"hz":25`) && strings.Contains(b, `"gen":1`)
	})
	if p.state().VizRev == 0 {
		t.Fatal("a new profile doesn't show in the state")
	}
	d.say(msg{"ev": "viz", "gen": 2})
	until(t, "viz cleared", func() bool {
		_, b := p.do("GET", "/api/viz", "")
		return strings.Contains(b, `"d":""`) && strings.Contains(b, `"gen":2`)
	})
	d.say("not an object")
	d.c.Write([]byte("\n{\"ev\":\"state\",\"gen\":\"x\"}\n{\n"))
	d.say(msg{"ev": "pos", "gen": 2, "pos_ms": 99, "playing": 0})
	next("pos", `"pos_ms":99`)
	d.c.Close()
	next("state", `"connected":false`)
}

// A TV page gets the singer's meter, and the module only sends it while one is open.
func TestMeter(t *testing.T) {
	r := start(t, tempDir(t))
	d := dial(t, r.sock, "s1", "A")
	until(t, "connected", func() bool { return r.phone().state().Connected })
	line := `{"ev":"live","on":1,"cents":-12,"keyed":1,"score":80,"tune":90,"words":-1}`
	on := func() any {
		if m := d.saw("live"); m != nil {
			return m["on"]
		}
		return nil
	}
	listen := func(path string) (*bufio.Scanner, func()) {
		a, err := http.Get(r.web.URL + path)
		if err != nil {
			t.Fatal(err)
		}
		return bufio.NewScanner(a.Body), func() { a.Body.Close() }
	}
	guest, closeGuest := listen("/api/events")
	defer closeGuest()
	time.Sleep(60 * time.Millisecond)
	if on() != nil {
		t.Fatal("a phone has no meter")
	}
	tv, closeTV := listen("/api/events?live=1")
	until(t, "the meter wanted", func() bool { return on() == 1.0 })
	d.mu.Lock()
	d.say(json.RawMessage(line))
	d.mu.Unlock()
	for tv.Scan() && tv.Text() != "event: live" {
	}
	if tv.Scan(); tv.Text() != "data: "+line {
		t.Fatalf("got %q", tv.Text())
	}
	d.mu.Lock()
	d.params["echo"] = 11
	d.state()
	d.mu.Unlock()
	for n := 0; n < 2 && guest.Scan(); { // its second state: nothing of the meter came in between
		if guest.Text() == "event: state" {
			n++
		} else if guest.Text() == "event: live" {
			t.Fatal("the meter went to a phone")
		}
	}
	closeTV()
	until(t, "the meter off", func() bool { return on() == 0.0 })
}

func TestTops(t *testing.T) {
	dir := tempDir(t)
	r := start(t, dir)
	d := dial(t, r.sock, "s1", "A")
	p := r.phone()
	scored := func(id, n int, who string) {
		d.say(msg{"ev": "state", "gen": 1, "next_in": -1, "best": -1, "name": "A", "queue": []queued{}, "score": msg{"id": id, "score": n, "bonus": 3, "stars": 4, "who": who}})
	}
	tops := func() string {
		var v struct{ Tops []top }
		_, b := p.do("GET", "/api/state", "")
		json.Unmarshal([]byte(b), &v)
		s := ""
		for _, x := range v.Tops {
			s += fmt.Sprint(x.Who, x.Score, " ")
		}
		return s
	}
	for i, x := range []struct {
		n   int
		who string
	}{{50, "Sam"}, {80, "Ann"}, {80, "Joe"}, {99, ""}, {20, "Eve"}, {60, "Kim"}, {70, "Lee"}} {
		scored(i+1, x.n, x.who)
		scored(i+1, x.n, x.who) // said twice, counted once
	}
	until(t, "the table", func() bool { return tops() == "Ann80 Joe80 Lee70 Kim60 Sam50 " })

	// the file is only written when what it holds has changed
	at := func() time.Time { i, _ := os.Stat(filepath.Join(dir, "saved.json")); return i.ModTime() }
	old := time.Now().Add(-time.Hour)
	os.Chtimes(filepath.Join(dir, "saved.json"), old, old)
	was := at()
	d.params["echo"] = 33
	scored(7, 70, "Lee")
	scored(7, 70, "Lee")
	if _, b := p.do("GET", "/api/state", ""); !strings.Contains(b, `"bonus":3,"stars":4`) {
		t.Fatal("the stars and the bonus don't reach the pages: " + b)
	}
	time.Sleep(50 * time.Millisecond)
	if !at().Equal(was) {
		t.Fatal("written for nothing")
	}
	r.stop()
	r = start(t, dir)
	p = r.phone()
	c, err := net.Dial("unix", r.sock)
	if err != nil {
		t.Fatal(err)
	}
	defer c.Close()
	d = &fakeDSP{t: t, c: c}
	d.say(msg{"ev": "hello", "v": 1, "session": "s1"})
	scored(7, 70, "Lee") // the first it says: from before we restarted
	until(t, "connected", func() bool { return p.state().Connected })
	time.Sleep(50 * time.Millisecond)
	if got := tops(); got != "Ann80 Joe80 Lee70 Kim60 Sam50 " {
		t.Fatal(got)
	}
}

func TestSocket(t *testing.T) {
	p := filepath.Join(tempDir(t), "s")
	if err := os.WriteFile(p, nil, 0o600); err != nil { // left by a crash
		t.Fatal(err)
	}
	l, err := listenSocket(p)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := listenSocket(p); err == nil {
		t.Fatal("took the socket from a running one")
	}
	l.Close()
	if _, err := os.Lstat(p); err == nil {
		t.Fatal("the socket file is still there")
	}
}

// Two singers who pass the mic are one name to the module, and two in the table.
func TestDuel(t *testing.T) {
	for _, x := range [][3]string{{"Ann", "", "Ann"}, {" Ann ", "  Zoe", "Ann vs Zoe"}, {"", "Zoe", ""}, {"A vs B", "C", "A & B vs C"},
		{strings.Repeat("x", 40), strings.Repeat("y", 40), strings.Repeat("x", 31) + " vs " + strings.Repeat("y", 31)}} {
		if got := singers(x[0], x[1]); got != x[2] {
			t.Errorf("singers(%q, %q) = %q", x[0], x[1], got)
		}
	}
	r := start(t, tempDir(t))
	d := dial(t, r.sock, "s1", "A")
	p := r.phone()
	if code, b := p.do("POST", "/api/queue", `{"song":"id-A","singer":"Ann","rival":"Zoe"}`); code != 200 {
		t.Fatal(code, b)
	}
	until(t, "the two in the queue", func() bool { _, b := p.do("GET", "/api/state", ""); return strings.Contains(b, `"who":"Ann vs Zoe"`) })
	say := func(id, a, b int) {
		d.say(msg{"ev": "state", "gen": 1, "next_in": -1, "best": -1, "name": "A", "who": "Ann vs Zoe", "turns": []int{20000, 45000}, "breaks": [][2]int{{0, 9000}}, "queue": []queued{},
			"score": msg{"id": id, "score": max(a, b), "a": a, "b": b, "who": "Ann vs Zoe"}})
	}
	say(0, -1, -1)
	say(1, 64, 81)
	say(2, 90, -1)
	until(t, "each in the table, less who didn't sing", func() bool {
		_, b := p.do("GET", "/api/state", "")
		return strings.Contains(b, `"turns":[20000,45000]`) && strings.Contains(b, `"breaks":[[0,9000]]`) &&
			strings.Contains(b, `"tops":[{"who":"Ann","name":"A","score":90},{"who":"Zoe","name":"A","score":81},{"who":"Ann","name":"A","score":64}]`)
	})
}
