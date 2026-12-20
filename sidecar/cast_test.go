// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"context"
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"fmt"
	"net"
	"net/http"
	"net/http/httptest"
	"slices"
	"strings"
	"sync"
	"testing"
	"time"
)

// fakeTV stands in for a Chromecast: TLS, the receiver's answers, and a DashCast that opens what it is told.
type fakeTV struct {
	t        *testing.T
	l        net.Listener
	port     int
	mu       sync.Mutex
	session  string // the app that runs ("" = the TV's own screen)
	ready    bool   // it listens for DashCast's messages
	launched int
	conns    []net.Conn
	log      []string
	blind    bool // it can't reach our page
	refuse   bool
}

func newTV(t *testing.T) *fakeTV {
	t.Helper()
	cert := httptest.NewTLSServer(nil)
	defer cert.Close()
	l, err := tls.Listen("tcp", "127.0.0.1:0", &tls.Config{Certificates: cert.TLS.Certificates})
	if err != nil {
		t.Fatal(err)
	}
	f := &fakeTV{t: t, l: l, port: l.Addr().(*net.TCPAddr).Port}
	t.Cleanup(func() { l.Close(); f.drop() })
	go func() {
		for {
			c, err := l.Accept()
			if err != nil {
				return
			}
			f.mu.Lock()
			f.conns = append(f.conns, c)
			f.mu.Unlock()
			go f.serve(c)
		}
	}()
	return f
}

func (f *fakeTV) drop() {
	f.mu.Lock()
	defer f.mu.Unlock()
	for _, c := range f.conns {
		c.Close()
	}
	f.conns = nil
}

// status tells every sender. f.mu is held.
func (f *fakeTV) status() {
	apps := []msg{}
	if f.session != "" {
		a := msg{"appId": dashCast, "sessionId": f.session, "transportId": "t-" + f.session, "namespaces": []msg{}}
		if f.ready {
			a["namespaces"] = []msg{{"name": nsDashCast}}
		}
		apps = append(apps, a)
	}
	f.say(nsReceiver, msg{"type": "RECEIVER_STATUS", "requestId": 0, "status": msg{"applications": apps}})
}

func (f *fakeTV) say(ns string, m msg) {
	b, _ := json.Marshal(m)
	for _, c := range f.conns {
		c.Write(castEncode(castReceiver, "*", ns, string(b)))
	}
}

func (f *fakeTV) serve(c net.Conn) {
	for {
		m, err := castRead(c)
		if err != nil {
			return
		}
		var q struct {
			Type, AppID, SessionID, URL string
			Force                       bool
		}
		json.Unmarshal([]byte(m.text), &q)
		f.mu.Lock()
		f.log = append(f.log, q.Type)
		switch {
		case q.Type == "GET_STATUS":
			f.status()
		case q.Type == "LAUNCH" && f.refuse:
			f.say(nsReceiver, msg{"type": "LAUNCH_ERROR", "reason": "NOT_ALLOWED"})
		case q.Type == "LAUNCH" && q.AppID == dashCast:
			f.launched++
			f.session, f.ready = fmt.Sprintf("app%d", f.launched), false
			f.status() // it is up, but not listening yet
			f.ready = true
			f.status()
		case q.Type == "STOP" && q.SessionID == f.session:
			f.session = ""
			f.status()
		case q.Type == "PING":
			f.say(nsHeartbeat, msg{"type": "PONG"})
		case m.ns == nsDashCast && q.Force && f.ready && !f.blind:
			f.log = append(f.log, q.URL)
			go http.Get(q.URL)
		}
		f.mu.Unlock()
	}
}

func (f *fakeTV) running() string {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.session
}

func (f *fakeTV) count(what string) (n int) {
	f.mu.Lock()
	defer f.mu.Unlock()
	for _, x := range f.log {
		if strings.HasPrefix(x, what) {
			n++
		}
	}
	return n
}

// dnsMsg is an answer as a Chromecast sends it: names point back to ones already written.
func dnsMsg(name string, port int, txt ...string) []byte {
	return dnsService(castService, name, port, txt...)
}

func dnsService(service, name string, port int, txt ...string) []byte {
	b := []byte{0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 3}
	label := func(s string) { b = append(append(b, byte(len(s))), s...) }
	rr := func(kind, n int) { b = append(b, 0, byte(kind), 0x80, 1, 0, 0, 0, 120, byte(n>>8), byte(n)) }
	parts := strings.Split(service, ".") // at 12
	for _, p := range parts {
		label(p)
	}
	local := byte(len(b) - 6)
	b = append(b, 0)
	rr(dnsPTR, len(name)+3)
	inst := len(b)
	label(name)
	b = append(b, 0xC0, 12)
	b = append(b, 0xC0, byte(inst))
	n := 0
	for _, t := range txt {
		n += 1 + len(t)
	}
	rr(dnsTXT, n)
	for _, t := range txt {
		label(t)
	}
	b = append(b, 0xC0, byte(inst))
	rr(dnsSRV, 6+3+2)
	b = append(b, 0, 0, 0, 0, byte(port>>8), byte(port))
	host := len(b)
	label("tv")
	b = append(b, 0xC0, local)
	b = append(b, 0xC0, byte(host))
	rr(dnsA, 4)
	return append(b, 127, 0, 0, 1)
}

// fakeNetwork answers the question with what is given, and makes discovery ask it.
func fakeNetwork(t *testing.T, answers ...[]byte) {
	t.Helper()
	c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.IPv4(127, 0, 0, 1)})
	if err != nil {
		t.Fatal(err)
	}
	group, wait := mdnsGroup, discoverTime
	mdnsGroup, discoverTime = c.LocalAddr().(*net.UDPAddr), 250*time.Millisecond
	t.Cleanup(func() { c.Close(); mdnsGroup, discoverTime = group, wait })
	go func() {
		b := make([]byte, 1500)
		for {
			n, from, err := c.ReadFromUDP(b)
			if err != nil {
				return
			}
			if name, next, err := dnsName(b[:n], 12); err == nil && b[next+1] == dnsPTR {
				for _, a := range answers { // the ones for this service, and the broken ones
					if of, _, err := dnsName(a, 12); err != nil || of == name {
						c.WriteToUDP(a, from)
					}
				}
			}
		}
	}()
}

func castRig(t *testing.T) (*rig, *phone) {
	r := start(t, tempDir(t))
	r.s.mu.Lock()
	r.s.ip, r.s.port = "127.0.0.1", r.web.Listener.Addr().(*net.TCPAddr).Port
	r.s.mu.Unlock()
	t.Cleanup(r.s.cast.stop)
	h := r.phone()
	h.login()
	return r, h
}

func fastCast(t *testing.T) {
	a, b, c, d, e, f := castDial, castLaunch, castOpen, castPing, castRetry, castTries
	castDial, castLaunch, castOpen, castPing, castRetry, castTries = time.Second, time.Second, 300*time.Millisecond, 20*time.Millisecond, 20*time.Millisecond, 3
	t.Cleanup(func() { castDial, castLaunch, castOpen, castPing, castRetry, castTries = a, b, c, d, e, f })
}

func (p *phone) cast() string {
	var v struct {
		Cast *struct {
			Name string
			On   bool
		}
	}
	_, b := p.do("GET", "/api/state", "")
	json.Unmarshal([]byte(b), &v)
	if v.Cast == nil {
		return ""
	}
	return fmt.Sprint(v.Cast.Name, " ", v.Cast.On)
}

func TestCast(t *testing.T) {
	fastCast(t)
	f := newTV(t)
	fakeNetwork(t,
		dnsMsg("Lounge-1", f.port, "id=aa11", "md=Chromecast", "fn=Lounge TV", "ca=4101"),
		dnsMsg("Kitchen-1", f.port, "id=bb22", "md=Google Home Mini", "fn=Kitchen", "ca=2052"),
		[]byte{0, 0, 0x84, 0, 0, 0, 0, 9, 0, 0, 0, 0, 0xC0, 12}, // a name that points at itself
		dnsMsg("Plain", f.port))
	r, h := castRig(t)

	guest := r.phone()
	guest.want(403, "GET", "/api/cast/devices", "")
	guest.want(403, "POST", "/api/cast/start", `{"device":"aa11"}`)
	guest.want(403, "POST", "/api/cast/stop", "{}")
	h.want(404, "POST", "/api/cast/start", `{"device":"aa11"}`) // not looked for yet
	h.want(404, "POST", "/api/cast/start", `{"device":""}`)

	var got struct{ Devices []tv }
	json.Unmarshal([]byte(h.want(200, "GET", "/api/cast/devices", "")), &got)
	want := []tv{{"", "aa11", "Lounge TV", "Chromecast", "127.0.0.1", f.port}, {"", "plain." + castService, "Plain", "", "127.0.0.1", f.port}}
	if !slices.Equal(got.Devices, want) {
		t.Fatalf("%+v, want %+v (no speakers)", got.Devices, want)
	}

	h.want(200, "POST", "/api/cast/start", `{"device":"aa11"}`)
	if h.cast() != "Lounge TV true" || f.running() != "app1" || f.count("http://127.0.0.1:") != 1 {
		t.Fatalf("host sees %q, the TV runs %q, %v", h.cast(), f.running(), f.log)
	}
	if guest.cast() != "" {
		t.Fatal("guests have no business with the TV")
	}
	until(t, "heartbeats", func() bool { return f.count("PING") > 2 })

	// the connection drops while the page stays up: found again
	f.drop()
	until(t, "connected again", func() bool { return f.count("GET_STATUS") == 2 })
	if h.cast() != "Lounge TV true" {
		t.Fatal("forgot the cast")
	}

	// once more, by address: the DashCast that is open can't hear us, so a new one
	h.want(200, "POST", "/api/cast/start", `{"device":"127.0.0.1"}`)
	if f.running() != "app2" || h.cast() != "Lounge TV true" {
		t.Fatal(f.running(), h.cast())
	}
	h.want(200, "POST", "/api/cast/stop", "{}")
	if f.running() != "" || h.cast() != "" {
		t.Fatalf("still on: %q %q", f.running(), h.cast())
	}
	h.want(200, "POST", "/api/cast/stop", "{}") // nothing to stop

	// somebody left DashCast open, and later takes the TV for something else
	f.mu.Lock()
	f.session, f.ready = "theirs", true
	f.mu.Unlock()
	h.want(200, "POST", "/api/cast/start", `{"device":"aa11"}`)
	f.mu.Lock()
	f.session = ""
	f.status()
	f.mu.Unlock()
	until(t, "over", func() bool { return h.cast() == "" })
}

func TestCastFails(t *testing.T) {
	fastCast(t)
	f := newTV(t)
	fakeNetwork(t, dnsMsg("Lounge-1", f.port, "id=aa11", "fn=Lounge TV", "ca=5"))
	_, h := castRig(t)
	h.want(200, "GET", "/api/cast/devices", "")
	fails := func(with string) {
		t.Helper()
		if b := h.want(502, "POST", "/api/cast/start", `{"device":"aa11"}`); !strings.Contains(b, with) {
			t.Fatalf("%s, want %q", b, with)
		}
		if h.cast() != "" || f.running() != "" {
			t.Fatalf("left over: %q %q", h.cast(), f.running())
		}
	}
	f.mu.Lock()
	f.blind = true
	f.mu.Unlock()
	fails("same network")
	f.mu.Lock()
	f.blind, f.refuse = false, true
	f.mu.Unlock()
	fails("NOT_ALLOWED")

	// stopped while it is starting
	castOpen = 5 * time.Second
	f.mu.Lock()
	f.blind, f.refuse = true, false
	f.mu.Unlock()
	code := make(chan int)
	go func() { c, _ := h.do("POST", "/api/cast/start", `{"device":"aa11"}`); code <- c }()
	until(t, "starting", func() bool { return f.running() != "" })
	h.s().cast.stop()
	if c := <-code; c != 409 || f.running() != "" {
		t.Fatal(c, f.running())
	}
	f.l.Close()
	f.drop()
	fails("connect")
}

func (p *phone) s() *server { return p.r.s }

// the same from the Move's own screen, with nobody signed in
func TestCastFromTheMove(t *testing.T) {
	fastCast(t)
	f := newTV(t)
	fakeNetwork(t, dnsMsg("Lounge-1", f.port, "id=aa11", "fn=Lounge TV", "ca=5"))
	r, h := castRig(t)
	d := dial(t, r.sock, "s1", "A")
	is := func(want string) func() bool {
		return func() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.cast == want }
	}
	ask := func(do string, n int) { d.mu.Lock(); d.say(msg{"ev": "cast", "do": do, "n": n}); d.mu.Unlock() }
	until(t, "told at once", is("0"))
	ask("start", 0)
	until(t, "nothing listed yet", is("5That TV isn't there any more"))
	ask("find", 0)
	until(t, "the list", is("2"))
	if !slices.Equal(d.tvs, []string{"Lounge TV"}) || !slices.Contains(d.casts, "1") {
		t.Fatal(d.tvs, d.casts)
	}
	ask("start", 3)
	until(t, "no fourth", is("5That TV isn't there any more"))
	ask("start", 0)
	until(t, "on", is("4Lounge TV"))
	if h.cast() != "Lounge TV true" || !slices.Contains(d.casts, "3Lounge TV") {
		t.Fatal("the host's page should show it too: ", h.cast(), d.casts)
	}
	ask("stop", 0)
	until(t, "off", is("0"))
	if f.running() != "" {
		t.Fatal("still on the TV")
	}
	f.mu.Lock()
	f.blind = true
	f.mu.Unlock()
	ask("start", 0)
	until(t, "why not", is("5It can't open the page. The same Wi-Fi?"))
	for _, e := range []castErr{errLost, errCastEnded} {
		if len(e.short) > 47 {
			t.Fatal(e.short)
		}
	}
}

func TestNoTVs(t *testing.T) {
	fakeNetwork(t)
	_, h := castRig(t)
	if b := h.want(200, "GET", "/api/cast/devices", ""); strings.TrimSpace(b) != `{"devices":[]}` {
		t.Fatal(b)
	}
	if _, err := discover(context.Background(), "203.0.113.9", mdnsGroup, time.Second); err == nil {
		t.Fatal("not our address")
	}
}

// whatever a TV (or anything else on the network) sends, reading it must not crash
func FuzzCastMessages(f *testing.F) {
	f.Add(dnsMsg("Lounge-1", 8009, "id=aa11", "fn=Lounge TV", "ca=5"))
	f.Add(castEncode("a", "b", nsReceiver, `{"type":"RECEIVER_STATUS"}`)[4:])
	f.Fuzz(func(t *testing.T, b []byte) {
		d := newFound()
		d.add(b, "10.0.0.1")
		d.tvs()
		castDecode(b)
		if len(b) >= 4 && binary.BigEndian.Uint32(b) < 1000 {
			castRead(strings.NewReader(string(b)))
		}
	})
}
