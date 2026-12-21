// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

// The module's end of the link (src/dsp/link.h says what goes over it): it connects to us while TinyKaraoke
// is open on the Move.

import (
	"bufio"
	"encoding/json"
	"errors"
	"log"
	"net"
	"os"
	"slices"
	"strings"
	"time"
)

var (
	errClosed  = errors.New("TinyKaraoke isn't open on the Move")
	errRefused = errors.New("the Move said no")
)

const ackWait = 3 * time.Second

type ack struct {
	OK bool   `json:"ok"`
	ID uint32 `json:"id"`
}

type msg map[string]any

type queued struct {
	ID    uint32 `json:"id"`
	Song  string `json:"song"`
	Who   string `json:"who"`
	Name  string `json:"name,omitempty"`  // ours: the song's name
	Owner string `json:"owner,omitempty"` // ours: the phone that asked
}

type score struct {
	ID    int    `json:"id"`
	Score int    `json:"score"`
	Tune  int    `json:"tune"`
	Words int    `json:"words"`
	Notes int    `json:"notes"` // -1: the song's file has no tune to score
	Level string `json:"level"` // how far off a note still counted
	Best  int    `json:"best"`
	New   int    `json:"new"`
	A     int    `json:"a"` // a duel's two scores, -1 none
	B     int    `json:"b"`
	Bonus int    `json:"bonus"` // the points in it for good lines
	Stars int    `json:"stars"` // 0-5
	Who   string `json:"who"`
}

// what the module says it is doing ("state")
type dspState struct {
	Gen       uint32         `json:"gen"`
	Cdg       uint32         `json:"cdg"`
	DurMs     int64          `json:"dur_ms"`
	Playing   int            `json:"playing"`
	Buffering int            `json:"buffering"`
	Loading   int            `json:"loading"`
	Ended     int            `json:"ended"`
	NextIn    int            `json:"next_in"`
	Best      int            `json:"best"` // this song's best score so far, -1 none
	Song      string         `json:"song"`
	Name      string         `json:"name"`
	Who       string         `json:"who"`
	Msg       string         `json:"msg"`
	Params    map[string]any `json:"params"`
	Score     score          `json:"score"`
	Turns     []int64        `json:"turns"` // a duel: when the mic changes hands, ms
	Breaks    [][2]int64     `json:"breaks"` // the long gaps in the singing, ms: from, to
	Queue     []queued       `json:"queue"`
}

type dspEvent struct {
	Ev string `json:"ev"`
	// hello
	Session   string   `json:"session"`
	Presets   []string `json:"presets"`
	Harmonies []string `json:"harmonies"`
	// library: [id, name] each
	Songs [][4]string `json:"songs"` // id, name, its file, its other file (art.go); an older module sends the first two
	// words
	Lines json.RawMessage `json:"lines"`
	Notes json.RawMessage `json:"notes"`
	// viz: the song's loudness, 3 bytes (bass, middle, top) Hz times a second, base64; none yet when D is empty
	Hz int    `json:"hz"`
	D  string `json:"d"`
	// pos
	PosMs   int64 `json:"pos_ms"`
	Playing int   `json:"playing"`
	// cast
	Do string `json:"do"`
	N  int    `json:"n"`
	// several
	Gen uint32 `json:"gen"`
	// ack
	Seq uint32 `json:"seq"`
	ack
}

// listenSocket takes the socket's path, clearing away one left by a crash but not one in use.
func listenSocket(path string) (net.Listener, error) {
	if c, err := net.DialTimeout("unix", path, time.Second); err == nil {
		c.Close()
		return nil, errors.New("another phone queue is already running")
	}
	os.Remove(path)
	l, err := net.Listen("unix", path)
	if err == nil {
		os.Chmod(path, 0o600)
	}
	return l, err
}

func (s *server) serveDSP(l net.Listener) {
	for {
		c, err := l.Accept()
		if errors.Is(err, net.ErrClosed) {
			return
		}
		if err != nil {
			time.Sleep(200 * time.Millisecond)
			continue
		}
		go s.serveConn(c)
	}
}

func (s *server) serveConn(c net.Conn) {
	s.mu.Lock()
	if s.conn != nil {
		s.conn.Close() // the module was opened again before we noticed it had gone
	}
	s.conn = c
	s.mu.Unlock()
	log.Print("TinyKaraoke connected")

	r := bufio.NewScanner(c)
	r.Buffer(make([]byte, 64<<10), 24<<20) // a library of 20,000 songs is a couple of MB
	for r.Scan() {
		if b := r.Bytes(); len(b) > 0 && b[0] == '{' {
			s.onLine(c, b)
		}
	}
	c.Close()
	s.mu.Lock()
	if s.conn == c {
		s.conn = nil
		s.restoring = false
		s.now.Playing = 0
		s.pos.playing = false
		s.live = nil
		for seq, ch := range s.waiting {
			close(ch)
			delete(s.waiting, seq)
		}
		s.changed()
	}
	s.mu.Unlock()
	log.Print("TinyKaraoke closed")
}

func (s *server) hangUp() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.conn != nil {
		s.conn.Close()
	}
}

func (s *server) onLine(c net.Conn, line []byte) {
	// "state" has fields of its own with names the others use
	var kind struct {
		Ev string `json:"ev"`
	}
	if json.Unmarshal(line, &kind) != nil {
		return
	}
	var st dspState
	var e dspEvent
	var err error
	if kind.Ev == "state" {
		err = json.Unmarshal(line, &st)
	} else {
		err = json.Unmarshal(line, &e)
	}
	if err != nil {
		log.Printf("bad %q from the module: %v", kind.Ev, err)
		return
	}

	s.mu.Lock()
	defer s.mu.Unlock()
	if s.conn != c {
		return
	}
	switch kind.Ev {
	case "hello":
		s.presets, s.harmonies = e.Presets, e.Harmonies
		// the same session: we restarted, and the module's queue is the truth. A new one: it starts empty,
		// and gets back what was waiting, once it has read its songs.
		s.restore = nil
		if e.Session != s.saved.Session && len(s.saved.Queue) > 0 {
			s.restore = s.saved.Queue
		}
		s.saved.Session = e.Session
		s.scoreSeen = -1
		s.sendJoin()
		s.tellCast()
		s.findTold = [2]string{} // a new session knows nothing of them
		go s.tellFinds()
		if s.watchers > 0 {
			s.tell(msg{"cmd": "live", "on": 1})
		}
	case "library":
		s.setLibrary(e.Songs)
		go s.findSoon()
		for i, q := range s.now.Queue {
			if n, ok := s.songs[q.Song]; ok {
				s.now.Queue[i].Name = n
			}
		}
		if len(s.restore) > 0 && len(s.songs) > 0 && !s.restoring {
			s.restoring = true
			go s.giveBack(c, s.restore)
			s.restore = nil
		}
	case "words":
		s.words = e.Lines
		s.notes = e.Notes
		s.wordsGen = e.Gen
		s.wordsRev++
	case "viz":
		s.vizGen, s.vizHz, s.viz = e.Gen, e.Hz, e.D
		s.vizRev++
	case "state":
		s.setState(st)
	case "pos":
		s.pos = position{gen: e.Gen, ms: e.PosMs, playing: e.Playing == 1, at: time.Now()}
		s.posRev++
		s.wake()
		return
	case "live": // passed on as it is, to the TV pages only
		s.live = append(json.RawMessage(nil), line...)
		s.liveRev++
		for ch, live := range s.streams {
			if live {
				poke(ch)
			}
		}
		return
	case "cast": // from the Move's own screen, or the Remote UI's look-up buttons
		if e.Do == "lyrics" || e.Do == "art" {
			go s.moveFind(e.Do)
		} else {
			go s.moveCast(e.Do, e.N)
		}
		return
	case "track_ended": // the module starts the next singer itself, after its 10 s: nothing to do but tell
		s.endedRev++
	case "ack":
		if ch := s.waiting[e.Seq]; ch != nil {
			delete(s.waiting, e.Seq)
			ch <- e.ack
		}
		return
	}
	s.changed()
}

// setState takes the module's state. s.mu is held.
func (s *server) setState(st dspState) {
	owners := map[uint32]string{}
	for _, q := range s.saved.Queue {
		owners[q.ID] = q.Owner
	}
	for id, o := range s.newOwners {
		owners[id] = o
	}
	here := map[uint32]bool{}
	for i := range st.Queue {
		q := &st.Queue[i]
		q.Name = s.songs[q.Song]
		q.Owner = owners[q.ID]
		here[q.ID] = true
	}
	for id := range s.newOwners {
		if here[id] {
			delete(s.newOwners, id)
		}
	}
	if sc := st.Score; sc.ID != s.scoreSeen {
		if s.scoreSeen >= 0 && sc.ID > 0 && sc.Score >= 0 && sc.Who != "" {
			if a, b, duel := strings.Cut(sc.Who, vs); duel {
				s.addTop(top{a, st.Name, sc.A})
				s.addTop(top{b, st.Name, sc.B})
			} else {
				s.addTop(top{sc.Who, st.Name, sc.Score})
			}
		}
		s.scoreSeen = sc.ID // the first one after connecting is from before
	}
	s.now = st
	if s.restore == nil && !s.restoring { // else the file still has what is owed
		s.saved.Queue = st.Queue
		s.save()
	}
}

// top is a line of the party's score table: since the Move was switched on.
type top struct {
	Who   string `json:"who"`
	Name  string `json:"name"`
	Score int    `json:"score"`
}

const maxTops = 5

func (s *server) addTop(t top) {
	if t.Score < 0 {
		return // somebody in a duel who didn't sing
	}
	l := append(slices.Clone(s.saved.Tops), t)
	slices.SortStableFunc(l, func(a, b top) int { return b.Score - a.Score })
	s.saved.Tops = l[:min(len(l), maxTops)]
}

// giveBack queues what was waiting when TinyKaraoke was closed.
func (s *server) giveBack(c net.Conn, list []queued) {
	n := 0
	for _, q := range list {
		a, err := s.ask(msg{"cmd": "queue_add", "song": q.Song, "who": q.Who}, q.Owner)
		if errors.Is(err, errClosed) {
			return // closed again: the file still has them all
		}
		if err == nil && a.OK {
			n++
		}
	}
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.conn != c {
		return
	}
	s.restoring = false
	s.saved.Queue = s.now.Queue
	s.save()
	s.changed()
	log.Printf("put %d of %d songs back in the queue", n, len(list))
}

// tell sends a command without waiting for an answer. s.mu is held.
func (s *server) tell(m msg) error {
	if s.conn == nil {
		return errClosed
	}
	b, err := json.Marshal(m)
	if err != nil {
		return err
	}
	s.conn.SetWriteDeadline(time.Now().Add(2 * time.Second))
	if _, err := s.conn.Write(append(b, '\n')); err != nil {
		s.conn.Close()
		return errClosed
	}
	return nil
}

// ask sends a command and waits for the module's answer. owner, if any, gets the queue entry it makes.
func (s *server) ask(m msg, owner string) (ack, error) {
	ch := make(chan ack, 1)
	s.mu.Lock()
	s.seq++
	if s.seq == 0 {
		s.seq++
	}
	seq := s.seq
	m["seq"] = seq
	s.waiting[seq] = ch
	err := s.tell(m)
	if err != nil {
		delete(s.waiting, seq)
	}
	s.mu.Unlock()
	if err != nil {
		return ack{}, err
	}
	t := time.NewTimer(ackWait)
	defer t.Stop()
	select {
	case a, ok := <-ch:
		if !ok {
			return a, errClosed
		}
		if !a.OK {
			return a, errRefused
		}
		if owner != "" && a.ID != 0 {
			s.own(a.ID, owner)
		}
		return a, nil
	case <-t.C:
		s.mu.Lock()
		delete(s.waiting, seq)
		s.mu.Unlock()
		return ack{}, errors.New("the Move didn't answer")
	}
}

// own notes whose entry id is; its state may have come before the answer, or be still to come.
func (s *server) own(id uint32, owner string) {
	s.mu.Lock()
	defer s.mu.Unlock()
	found := false
	for i := range s.now.Queue {
		if s.now.Queue[i].ID == id {
			s.now.Queue[i].Owner = owner
			found = true
		}
	}
	if !found {
		s.newOwners[id] = owner
		return
	}
	if !s.restoring {
		s.saved.Queue = s.now.Queue
		s.save()
	}
	s.changed()
}
