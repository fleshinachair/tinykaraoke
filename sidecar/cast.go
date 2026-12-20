// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"context"
	"crypto/tls"
	"encoding/binary"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"net"
	"net/http"
	"slices"
	"strconv"
	"sync"
	"time"
)

// Casting /lyrics to a TV. A Chromecast only opens pages it knows as "receivers", from HTTPS; DashCast is a
// public one that opens any address it is given. It has to open ours in its own place ("force"): inside its
// HTTPS page a plain HTTP one would be blocked. From then on the page talks to us like any other, and the
// control connection stays open to see when the TV moves on to something else, and to stop.
//
// The protocol (Cast V2): TLS on port 8009, each message a length and a small protobuf with JSON in it.

const (
	dashCast     = "84912283"
	nsConnection = "urn:x-cast:com.google.cast.tp.connection"
	nsHeartbeat  = "urn:x-cast:com.google.cast.tp.heartbeat"
	nsReceiver   = "urn:x-cast:com.google.cast.receiver"
	nsDashCast   = "urn:x-cast:com.madmod.dashcast"
	castSender   = "sender-tinykaraoke"
	castReceiver = "receiver-0"
	castMaxFrame = 256 << 10
)

// how long each step may take; the tests shorten them
var (
	castDial   = 4 * time.Second
	castLaunch = 25 * time.Second // DashCast comes from the internet, and some TVs ask first
	castOpen   = 15 * time.Second
	castPing   = 5 * time.Second
	castSilent = 20 * time.Second
	castRetry  = 5 * time.Second
	castTries  = 12
)

// ---------------------------------------------------------------- messages

type castMsg struct{ from, ns, text string }

func castField(b []byte, n int, s string) []byte {
	b = binary.AppendUvarint(b, uint64(n<<3|2))
	b = binary.AppendUvarint(b, uint64(len(s)))
	return append(b, s...)
}

func castEncode(from, to, ns, text string) []byte {
	b := []byte{0, 0, 0, 0, 1 << 3, 0} // room for the length; version 0
	b = castField(b, 2, from)
	b = castField(b, 3, to)
	b = castField(b, 4, ns)
	b = append(b, 5<<3, 0) // the payload is text
	b = castField(b, 6, text)
	binary.BigEndian.PutUint32(b, uint32(len(b)-4))
	return b
}

func castDecode(b []byte) (m castMsg, err error) {
	bad := errors.New("bad cast message")
	for len(b) > 0 {
		tag, n := binary.Uvarint(b)
		if n <= 0 {
			return m, bad
		}
		b = b[n:]
		v, n := binary.Uvarint(b)
		if n <= 0 {
			return m, bad
		}
		b = b[n:]
		switch tag & 7 {
		case 0:
		case 2:
			if v > uint64(len(b)) {
				return m, bad
			}
			s := string(b[:v])
			b = b[v:]
			switch tag >> 3 {
			case 2:
				m.from = s
			case 4:
				m.ns = s
			case 6:
				m.text = s
			}
		default:
			return m, bad
		}
	}
	return m, nil
}

func castRead(r io.Reader) (castMsg, error) {
	var h [4]byte
	if _, err := io.ReadFull(r, h[:]); err != nil {
		return castMsg{}, err
	}
	n := binary.BigEndian.Uint32(h[:])
	if n > castMaxFrame {
		return castMsg{}, errors.New("cast message too long")
	}
	b := make([]byte, n)
	if _, err := io.ReadFull(r, b); err != nil {
		return castMsg{}, err
	}
	return castDecode(b)
}

type castApp struct {
	AppID       string
	SessionID   string
	TransportID string
	Namespaces  []struct{ Name string }
}

// castStatus is what a TV says about itself: RECEIVER_STATUS, or LAUNCH_ERROR with a reason.
type castStatus struct {
	Type, Reason string
	Status       struct{ Applications []castApp }
}

func (s castStatus) app(match func(castApp) bool) *castApp {
	if i := slices.IndexFunc(s.Status.Applications, match); i >= 0 {
		return &s.Status.Applications[i]
	}
	return nil
}

// ---------------------------------------------------------------- one connection to a TV

// castErr is a failure in words: for the host's page, and shorter for the Move's screen (47 letters fit).
type castErr struct{ long, short string }

func (e castErr) Error() string { return e.long }

var errLost = castErr{"lost the TV", "Lost the TV"}

type castConn struct {
	c    net.Conn
	mu   sync.Mutex // writes: ours, and the reader's answers to PING
	req  int
	in   chan castStatus
	quit chan struct{}
}

func dialTV(ctx context.Context, t tv) (*castConn, error) {
	ctx, cancel := context.WithTimeout(ctx, castDial)
	defer cancel()
	// every Chromecast signs its own certificate, so there is nothing to check it against
	d := tls.Dialer{Config: &tls.Config{InsecureSkipVerify: true}}
	c, err := d.DialContext(ctx, "tcp", net.JoinHostPort(t.IP, strconv.Itoa(t.Port)))
	if err != nil {
		return nil, err
	}
	k := &castConn{c: c, in: make(chan castStatus, 16), quit: make(chan struct{})}
	go k.read()
	k.send(castReceiver, nsConnection, msg{"type": "CONNECT", "origin": msg{}})
	return k, nil
}

func (k *castConn) close() {
	close(k.quit)
	k.c.Close()
}

func (k *castConn) send(to, ns string, m msg) {
	b, _ := json.Marshal(m)
	k.mu.Lock()
	defer k.mu.Unlock()
	k.c.SetWriteDeadline(time.Now().Add(castDial))
	if _, err := k.c.Write(castEncode(castSender, to, ns, string(b))); err != nil {
		k.c.Close() // the reader ends, and says so
	}
}

// ask sends the receiver a request; the answer is a status like any other.
func (k *castConn) ask(m msg) {
	k.req++
	m["requestId"] = k.req
	k.send(castReceiver, nsReceiver, m)
}

func (k *castConn) read() {
	defer close(k.in)
	for {
		k.c.SetReadDeadline(time.Now().Add(castSilent)) // it answers our PINGs, so silence is a lost TV
		m, err := castRead(k.c)
		if err != nil {
			return
		}
		switch m.ns {
		case nsHeartbeat:
			var h struct{ Type string }
			if json.Unmarshal([]byte(m.text), &h) == nil && h.Type == "PING" {
				k.send(m.from, nsHeartbeat, msg{"type": "PONG"})
			}
		case nsReceiver:
			var s castStatus
			if json.Unmarshal([]byte(m.text), &s) != nil {
				continue
			}
			select {
			case k.in <- s:
			case <-k.quit:
				return
			}
		}
	}
}

// until follows the TV's status until ok says yes, or done is closed (nil: never).
func (k *castConn) until(ctx context.Context, done <-chan struct{}, ok func(castStatus) bool) error {
	beat := time.NewTicker(castPing)
	defer beat.Stop()
	for {
		select {
		case s, open := <-k.in:
			switch {
			case !open:
				return errLost
			case s.Type == "LAUNCH_ERROR":
				return castErr{"it wouldn't start DashCast (" + cleanName(s.Reason) + ")", "The TV refused to start DashCast"}
			case s.Type == "RECEIVER_STATUS" && ok(s):
				return nil
			}
		case <-done:
			return nil
		case <-beat.C:
			k.send(castReceiver, nsHeartbeat, msg{"type": "PING"})
		case <-ctx.Done():
			return ctx.Err()
		}
	}
}

// stopApp ends a session, and waits a little for it to be gone.
func (k *castConn) stopApp(session string) {
	ctx, cancel := context.WithTimeout(context.Background(), castDial)
	defer cancel()
	k.ask(msg{"type": "STOP", "sessionId": session})
	k.until(ctx, nil, func(s castStatus) bool { return s.app(hasSession(session)) == nil })
}

func isDashCast(a castApp) bool { return a.AppID == dashCast }

func hasSession(id string) func(castApp) bool {
	return func(a castApp) bool { return a.SessionID == id }
}

// ---------------------------------------------------------------- what is being cast

type caster struct {
	mu      sync.Mutex
	finding sync.Mutex // one search at a time
	tvs     []tv       // from the last search
	cur     *casting
	changed func() // tells the host's page; not called with mu held
	air     airplayer
}

type casting struct {
	tv     tv
	on     bool // the TV has opened our page, or shows our pictures
	code   bool // it shows a code, and waits for somebody to type it here
	codes  chan string
	step   chan castStep // what start and enter wait for, one of them at a time
	key    string        // in the page's address, to know it is the TV asking
	opened chan struct{}
	once   sync.Once
	cancel context.CancelFunc
	done   chan struct{}
}

// castStep is how far it got: the picture is up, or it needs a code first, or it failed.
type castStep struct {
	code bool
	err  error
}

func (c *caster) find(ctx context.Context, ip string) ([]tv, error) {
	c.finding.Lock()
	defer c.finding.Unlock()
	var others []string
	if c.air.prog != "" {
		others = append(others, airplayService)
	}
	l, err := discover(ctx, ip, mdnsGroup, discoverTime, others...)
	if err == nil {
		c.mu.Lock()
		c.tvs = l
		c.mu.Unlock()
	}
	return l, err
}

// known finds a TV of the last search by its id or address: nothing else can be connected to.
func (c *caster) known(id string) (tv, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if i := slices.IndexFunc(c.tvs, func(t tv) bool { return id != "" && (t.ID == id || t.IP == id) }); i >= 0 {
		return c.tvs[i], true
	}
	return tv{}, false
}

// view is what the host's page shows; nil when nothing is cast.
func (c *caster) view() any {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.cur == nil {
		return nil
	}
	return msg{"id": c.cur.tv.ID, "name": c.cur.tv.Name, "on": c.cur.on, "code": c.cur.code}
}

// pageOpened is called with the key of each /lyrics page that has one.
func (c *caster) pageOpened(key string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.cur != nil && key == c.cur.key {
		c.cur.once.Do(func() { close(c.cur.opened) })
	}
}

// start shows base's /lyrics on t, in place of what was cast before. It returns once the TV has the page, or (true)
// shows a code: enter takes it from there.
func (c *caster) start(t tv, base string) (code bool, err error) {
	ctx, cancel := context.WithCancel(context.Background())
	x := &casting{tv: t, key: randomHex(6), opened: make(chan struct{}), cancel: cancel, done: make(chan struct{}),
		codes: make(chan string, 1), step: make(chan castStep, 1)}
	c.mu.Lock()
	old := c.cur
	c.cur = x
	c.mu.Unlock()
	c.changed()
	go func() {
		defer close(x.done)
		defer cancel()
		if old != nil {
			old.cancel()
			<-old.done
		}
		ready := func() {
			c.mu.Lock()
			x.on = true
			c.mu.Unlock()
			log.Printf("casting to %s (%s)", t.Name, t.IP)
			x.tell(castStep{})
			c.changed()
		}
		var err error
		if t.Kind == kindAirplay {
			err = x.airplay(ctx, c.air, func() {
				c.mu.Lock()
				x.code = true
				c.mu.Unlock()
				x.tell(castStep{code: true})
				c.changed()
			}, ready)
		} else {
			err = x.run(ctx, base+"/lyrics?tv="+x.key, ready)
		}
		log.Printf("cast to %s ended: %v", t.Name, err)
		c.mu.Lock()
		if c.cur == x {
			c.cur = nil
		}
		c.mu.Unlock()
		c.changed() // first, so whoever waits for the result has the last word
		x.tell(castStep{err: err})
	}()
	s := <-x.step
	return s.code, s.err
}

func (x *casting) tell(s castStep) {
	select {
	case x.step <- s:
	default: // nobody waits any more
	}
}

// enter types the code the TV shows. It returns as start does: true when the TV shows a new one, as that was wrong.
func (c *caster) enter(code string) (again bool, err error) {
	c.mu.Lock()
	x := c.cur
	if x == nil || !x.code {
		c.mu.Unlock()
		return false, errNoCode
	}
	x.code = false // ours to answer
	select {
	case <-x.step: // an end that nobody waited for
	default:
	}
	c.mu.Unlock()
	c.changed()
	x.codes <- code
	select {
	case s := <-x.step:
		return s.code, s.err
	case <-x.done:
		select {
		case s := <-x.step:
			return s.code, s.err
		default:
			return false, errCastEnded
		}
	}
}

// stop ends the cast, and gives the TV back.
func (c *caster) stop() {
	c.mu.Lock()
	x := c.cur
	c.mu.Unlock()
	if x != nil {
		x.cancel()
		<-x.done
	}
}

var errNoCode = castErr{"the TV isn't asking for a code any more", "The TV isn't asking for a code now"}

var errCastEnded = castErr{"the TV moved on to something else", "The TV moved on to something else"}

// run starts the page on the TV, calls ready once it is open, and returns when the cast is over.
func (x *casting) run(ctx context.Context, url string, ready func()) error {
	k, err := dialTV(ctx, x.tv)
	if err != nil {
		if ctx.Err() != nil {
			return ctx.Err()
		}
		log.Printf("%s: %v", x.tv.Name, err)
		return castErr{"can't connect to it. Is it switched on?", "Can't connect to it. Is it switched on?"}
	}
	session := ""
	defer func() {
		if session != "" {
			k.stopApp(session)
		}
		k.close()
	}()

	lctx, cancel := context.WithTimeout(ctx, castLaunch)
	defer cancel()
	// a DashCast that is open already has left its own page, so it doesn't listen any more: start a new one
	var old *castApp
	k.ask(msg{"type": "GET_STATUS"})
	if err := k.until(lctx, nil, func(s castStatus) bool { old = s.app(isDashCast); return true }); err != nil {
		return x.why(ctx, err)
	}
	if old != nil {
		k.stopApp(old.SessionID)
	}
	var app castApp
	k.ask(msg{"type": "LAUNCH", "appId": dashCast})
	err = k.until(lctx, nil, func(s castStatus) bool {
		a := s.app(func(a castApp) bool { return isDashCast(a) && (old == nil || a.SessionID != old.SessionID) })
		if a == nil {
			return false
		}
		app, session = *a, a.SessionID
		return slices.ContainsFunc(a.Namespaces, func(n struct{ Name string }) bool { return n.Name == nsDashCast })
	})
	if err != nil {
		return x.why(ctx, err)
	}
	k.send(app.TransportID, nsConnection, msg{"type": "CONNECT", "origin": msg{}})
	k.send(app.TransportID, nsDashCast, msg{"url": url, "force": true, "reload": false, "reload_time": 0, "sessionId": session})

	gone := func(s castStatus) bool { return s.app(hasSession(session)) == nil }
	octx, cancel2 := context.WithTimeout(ctx, castOpen)
	defer cancel2()
	err = k.until(octx, x.opened, gone)
	select {
	case <-x.opened:
	default:
		if err == nil {
			session = ""
			return errCastEnded
		}
		if errors.Is(err, context.DeadlineExceeded) {
			return castErr{"it started, but couldn't open the lyrics page. Is it on the same network as the Move?", "It can't open the page. The same Wi-Fi?"}
		}
		return x.why(ctx, err)
	}
	ready()

	for {
		switch err := k.until(ctx, nil, gone); {
		case err == nil:
			session = ""
			return errCastEnded
		case ctx.Err() != nil:
			return ctx.Err()
		}
		// the connection dropped: the page is most likely still up, so look again for a while
		n, err := x.again(ctx)
		if err != nil {
			session = "" // nobody to tell
			return err
		}
		k.close()
		k = n
		k.ask(msg{"type": "GET_STATUS"})
	}
}

func (x *casting) again(ctx context.Context) (*castConn, error) {
	for range castTries {
		select {
		case <-ctx.Done():
			return nil, ctx.Err()
		case <-time.After(castRetry):
		}
		if k, err := dialTV(ctx, x.tv); err == nil {
			return k, nil
		}
	}
	return nil, errLost
}

// why puts a failed start in words for the host.
func (x *casting) why(ctx context.Context, err error) error {
	if ctx.Err() == nil && errors.Is(err, context.DeadlineExceeded) {
		return castErr{"it didn't start DashCast in time. It needs the internet, and may ask on its screen first", "It didn't start in time. Is it online?"}
	}
	return err
}

// ---------------------------------------------------------------- the Move's own screen

// LK_CAST_* in src/dsp/link.h
const (
	castOff = iota
	castFinding
	castList
	castStarting
	castOn
	castFailed
	castCode
	maxMoveTVs = 8
)

// tellCast keeps the Move's screen in step, whoever started or stopped the cast. s.mu is held.
func (s *server) tellCast() {
	s.cast.mu.Lock()
	state, name := castOff, ""
	if x := s.cast.cur; x != nil {
		state, name = castStarting, x.tv.Name
		if x.on {
			state = castOn
		} else if x.code {
			state = castCode
		}
	}
	s.cast.mu.Unlock()
	s.tell(msg{"cmd": "cast", "n": state, "val": name})
}

// moveCast does what was asked on the Move, where nobody has to sign in.
func (s *server) moveCast(do string, n int) {
	say := func(state int, text string) {
		s.mu.Lock()
		s.tell(msg{"cmd": "cast", "n": state, "val": text})
		s.mu.Unlock()
	}
	s.mu.Lock()
	ip, base := s.ip, s.joinURL()
	var t tv
	if do == "start" && n >= 0 && n < len(s.moveTVs) {
		t = s.moveTVs[n]
	}
	s.mu.Unlock()
	failed := func(err error) {
		var e castErr
		if errors.As(err, &e) {
			say(castFailed, e.short)
		} else if err != nil && !errors.Is(err, context.Canceled) {
			say(castFailed, "It didn't work")
		}
	}
	switch {
	case do == "code":
		_, err := s.cast.enter(fmt.Sprintf("%04d", n))
		failed(err)
	case do == "stop":
		s.cast.stop()
	case ip == "":
		say(castFailed, "The Move isn't on Wi-Fi")
	case do == "find":
		say(castFinding, "")
		l, err := s.cast.find(context.Background(), ip)
		if err != nil {
			log.Printf("looking for TVs: %v", err)
			say(castFailed, "Can't look for TVs on this network")
			return
		}
		s.mu.Lock()
		defer s.mu.Unlock()
		s.moveTVs = l[:min(len(l), maxMoveTVs)]
		for i, t := range s.moveTVs {
			s.tell(msg{"cmd": "tv", "n": i, "val": t.Name})
		}
		s.tell(msg{"cmd": "cast", "n": castList, "val": ""})
	case t.ID == "":
		say(castFailed, "That TV isn't there any more")
	default:
		_, err := s.cast.start(t, base)
		failed(err)
	}
}

// ---------------------------------------------------------------- the API

func (s *server) castDevices(w http.ResponseWriter, r *http.Request) {
	s.mu.Lock()
	ip := s.ip
	s.mu.Unlock()
	if ip == "" {
		fail(w, http.StatusServiceUnavailable, "The Move isn't on a network")
		return
	}
	l, err := s.cast.find(r.Context(), ip)
	if err != nil {
		if r.Context().Err() == nil {
			log.Printf("looking for TVs: %v", err)
			fail(w, http.StatusInternalServerError, "Can't look for TVs on this network")
		}
		return
	}
	reply(w, msg{"devices": l})
}

func (s *server) castStart(w http.ResponseWriter, r *http.Request) {
	var q struct{ Device string } // an id or an IP from /api/cast/devices
	if !body(w, r, &q) {
		return
	}
	t, ok := s.cast.known(q.Device)
	if !ok {
		fail(w, http.StatusNotFound, "That TV isn't there any more: look again")
		return
	}
	s.mu.Lock()
	base := s.joinURL()
	s.mu.Unlock()
	if base == "" {
		fail(w, http.StatusServiceUnavailable, "The Move isn't on a network")
		return
	}
	code, err := s.cast.start(t, base)
	castReply(w, t.Name, code, err)
}

func castReply(w http.ResponseWriter, name string, code bool, err error) {
	switch {
	case errors.Is(err, context.Canceled):
		fail(w, http.StatusConflict, "Stopped")
	case err != nil:
		fail(w, http.StatusBadGateway, name+": "+err.Error())
	default:
		reply(w, msg{"ok": true, "code": code})
	}
}

// castEnter takes the code on the TV's screen; the reply has "code" again when it was wrong.
func (s *server) castEnter(w http.ResponseWriter, r *http.Request) {
	var q struct{ Code string }
	if !body(w, r, &q) {
		return
	}
	code := cleanCode(q.Code)
	if code == "" {
		fail(w, http.StatusBadRequest, "The code has four digits")
		return
	}
	again, err := s.cast.enter(code)
	castReply(w, "The TV", again, err)
}

func (s *server) castStop(w http.ResponseWriter, r *http.Request) {
	s.cast.stop()
	reply(w, msg{"ok": true})
}
