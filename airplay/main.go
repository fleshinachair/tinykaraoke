// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

// tinykaraoke-airplay puts the lyrics on an Apple TV. The phone queue's service (sidecar/airplay.go) runs it while
// the host casts to one, and talks to it in JSON, a line each:
//
//	in:  {"show":{..}} what to show (type show)   {"code":"1234"} what the TV's screen says
//	out: {"ev":"code"} it needs that code (again, if the last one was wrong)   {"ev":"on"} the picture is up
//	     {"ev":"error","why":".."} it's over: connect, old, password, code, refused, lost
//
// It stops when its input closes. It uses the doubletake library, built without FairPlay: see README.md here.
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"log"
	"os"
	"regexp"
	"runtime/debug"
	"strings"
	"sync"
	"time"

	"doubletake/internal/airplay"
	"doubletake/internal/lyricvideo"
)

const (
	fps      = 30
	codeWait = 3 * time.Minute
	codes    = 4 // tries at the code
)

type show struct {
	Cdg     uint32     `json:"cdg"` // now-playing.cdg is this song's (0: no song)
	Who     string     `json:"who"`
	Title   string     `json:"title"`
	Next    string     `json:"next"`
	Join    string     `json:"join"`
	Score   int        `json:"score"` // -1 none
	PosMs   int64      `json:"pos_ms"`
	Playing bool       `json:"playing"`
	Breaks  [][2]int64 `json:"breaks"` // long gaps in the singing, ms
}

// player is what the service said last, and when.
type player struct {
	mu sync.Mutex
	show
	at time.Time
}

func (p *player) set(s show) {
	p.mu.Lock()
	p.show, p.at = s, time.Now()
	p.mu.Unlock()
}

// now is what to show at a moment, with the playhead moved on to it.
func (p *player) now(at time.Time) show {
	p.mu.Lock()
	defer p.mu.Unlock()
	s := p.show
	if s.Playing {
		s.PosMs += at.Sub(p.at).Milliseconds()
	}
	return s
}

// sayBreak counts down to the next line in a long gap: not in its first second, nor the last word's tail.
func (s show) sayBreak() string {
	for _, b := range s.Breaks {
		from := b[0]
		if from > 0 {
			from += 1000
		}
		if s.Playing && s.PosMs >= from && s.PosMs < b[1] {
			return fmt.Sprint("Sing in ", (b[1]-s.PosMs+999)/1000)
		}
	}
	return ""
}

// why is a failure the service has words for.
type why struct {
	kind string
	err  error
}

func (w why) Error() string { return fmt.Sprintf("%s: %v", w.kind, w.err) }

var outMu sync.Mutex

func say(ev, reason string) {
	b, _ := json.Marshal(struct {
		Ev  string `json:"ev"`
		Why string `json:"why,omitempty"`
	}{ev, reason})
	outMu.Lock()
	os.Stdout.Write(append(b, '\n'))
	outMu.Unlock()
}

// logFile keeps what helps to see why a TV didn't work, and nothing that could decrypt a session.
type logFile struct {
	f    *os.File
	left int
}

var (
	logKeep   = regexp.MustCompile(`^\S+ (\[(PAIR|PAIR-VERIFY|INFO|SETUP|PTP|NTP|STREAM|TEARDOWN|DATA-READ)\]|[^\[])`)
	logSecret = regexp.MustCompile(`(?i)[0-9a-f]{16}|\b(key|iv|ikm|shk|shiv)\b.*:`)
)

func (l *logFile) Write(b []byte) (int, error) {
	if l.f != nil && len(b) <= l.left && logKeep.Match(b) && !logSecret.Match(b) {
		l.left -= len(b)
		l.f.Write(b)
	}
	return len(b), nil
}

func main() {
	target := flag.String("target", "", "the TV's address")
	port := flag.Int("port", 7000, "its AirPlay port")
	disc := flag.String("cdg", "now-playing.cdg", "the song's disc, as the module writes it")
	creds := flag.String("creds", "airplay.json", "where the pairings are kept")
	logTo := flag.String("log", "", "what happened, for when it doesn't work")
	demo := flag.Int("time", 0, "no TV: draw this many pictures of -cdg from 30 s in, and say how long they take")
	flag.Parse()
	background()
	debug.SetGCPercent(50)
	debug.SetMemoryLimit(64 << 20)
	if *demo > 0 {
		timeIt(*disc, *demo)
		return
	}
	log.SetFlags(log.Ltime)
	l := &logFile{left: 256 << 10}
	if *logTo != "" {
		os.Remove(*logTo)
		l.f, _ = os.OpenFile(*logTo, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600)
	}
	log.SetOutput(l)
	airplay.SetDebugMode(true)

	ctx, stop := context.WithCancel(context.Background())
	p := &player{show: show{Score: -1}, at: time.Now()}
	code := make(chan string, 1)
	go func() {
		defer stop() // the service is done with us, or gone
		in := bufio.NewScanner(os.Stdin)
		in.Buffer(nil, 1<<20)
		for in.Scan() {
			var m struct {
				Show *show
				Code string
			}
			if json.Unmarshal(in.Bytes(), &m) != nil {
				continue
			}
			if m.Show != nil {
				p.set(*m.Show)
			}
			if m.Code != "" {
				select {
				case code <- m.Code:
				default:
				}
			}
		}
	}()
	err := cast(ctx, *target, *port, *creds, *disc, p, code)
	log.Printf("over: %v", err)
	if w := (why{}); ctx.Err() == nil && errors.As(err, &w) {
		say("error", w.kind)
	}
}

func connect(ctx context.Context, target string, port int) (*airplay.AirPlayClient, *airplay.ReceiverInfo, error) {
	ctx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()
	c := airplay.NewAirPlayClient(target, port)
	if err := c.Connect(ctx); err != nil {
		return nil, nil, why{"connect", err}
	}
	info, err := c.GetInfo()
	if err != nil {
		c.Close()
		return nil, nil, why{"connect", err}
	}
	return c, info, nil
}

// pair connects to the TV as one it knows, asking for the code on its screen the first time.
func pair(ctx context.Context, target string, port int, creds string, code <-chan string) (*airplay.AirPlayClient, error) {
	c, info, err := connect(ctx, target, port)
	if err != nil {
		return nil, err
	}
	log.Printf("%q, %s, version %s, features %#x", info.Name, info.Model, info.SourceVersion, info.Features)
	if !info.PairsWithKeys() {
		c.Close()
		return nil, why{"old", errors.New("it has no pairing with keys")}
	}
	store, err := airplay.NewCredentialStore(creds)
	if err != nil { // a broken file: pair anew
		log.Printf("%s: %v", creds, err)
		os.Remove(creds)
		if store, err = airplay.NewCredentialStore(creds); err != nil {
			c.Close()
			return nil, why{"refused", err}
		}
	}
	if saved := store.Lookup(info.DeviceID); saved.HasPairingCredentials() && saved.HasReceiverIdentity() {
		if err = c.RestorePairingCredentials(saved); err == nil {
			err = c.PairVerify(ctx)
		}
		if err == nil {
			log.Print("it knows us")
			return c, nil
		}
		// it has forgotten us, or isn't the TV it was: only a code on its own screen settles that
		log.Printf("the saved pairing doesn't work: %v", err)
		c.Close()
		if c, info, err = connect(ctx, target, port); err != nil {
			return nil, err
		}
	}
	for i := 0; ; i++ {
		if err := c.StartPINDisplay(); err != nil {
			c.Close()
			if info.RequiresPassword() {
				return nil, why{"password", err}
			}
			return nil, why{"refused", err}
		}
		select { // one typed for the code before
		case <-code:
		default:
		}
		say("code", "")
		var pin string
		select {
		case pin = <-code:
		case <-time.After(codeWait):
			c.Close()
			return nil, why{"code", errors.New("nobody typed it")}
		case <-ctx.Done():
			c.Close()
			return nil, ctx.Err()
		}
		err := c.PairWithCode(ctx, strings.TrimSpace(pin))
		if id := c.ReceiverIdentity(); err == nil && id != nil && c.PairKeys != nil {
			log.Print("paired")
			if err := store.SavePairing(info.DeviceID, c.PairingID, c.PairKeys.Ed25519Public, c.PairKeys.Ed25519Private, c.PairingProtocol(), id); err != nil {
				log.Printf("can't save the pairing: %v", err) // it will ask again next time
			}
			return c, nil
		}
		log.Printf("pairing: %v", err)
		c.Close()
		if i+1 == codes {
			return nil, why{"code", err}
		}
		if c, info, err = connect(ctx, target, port); err != nil {
			return nil, err
		}
	}
}

func cast(ctx context.Context, target string, port int, creds, disc string, p *player, code <-chan string) error {
	c, err := pair(ctx, target, port, creds, code)
	if err != nil {
		return err
	}
	defer c.Close()
	s, err := c.SetupMirrorWithVideoPreparation(ctx, airplay.StreamConfig{FPS: fps, TargetWidth: lyricvideo.W, TargetHeight: lyricvideo.H,
		VideoCodec: airplay.VideoCodecH264, NoAudio: true}, func(w, h int) error { log.Printf("it asks for %dx%d", w, h); return nil })
	if err != nil {
		return why{"refused", err}
	}
	defer s.Close()
	_, lead, _ := s.PlayoutTiming() // a picture shows this long after the moment it is marked with
	log.Printf("mirroring, %v ahead", lead)

	// what is being drawn can't wait for a TV that has gone: end the stream with ctx
	st := lyricvideo.NewStage()
	sc := scene{disc: disc, stage: st}
	start, n, sent := time.Now(), 0, 0
	err = s.StreamH264(ctx, func() ([]byte, time.Time, error) {
		at := start.Add(time.Duration(n) * time.Second / fps)
		if late := time.Since(at); late > 200*time.Millisecond { // we were held up: leave pictures out
			n += int(late * fps / time.Second)
			at = start.Add(time.Duration(n) * time.Second / fps)
		}
		select {
		case <-ctx.Done():
			return nil, at, ctx.Err()
		case <-time.After(time.Until(at)):
		}
		sc.draw(p.now(at.Add(lead)))
		au := st.E.Encode(sent == 0)
		if sent++; sent == fps { // a second of it went well
			say("on", "")
		}
		n++
		return au, at, nil
	})
	if ctx.Err() != nil {
		return ctx.Err()
	}
	if sent < fps {
		return why{"refused", err}
	}
	return why{"lost", err}
}

// scene puts what the service says into the picture.
type scene struct {
	disc  string
	stage *lyricvideo.Stage
	cdg   uint32
	retry time.Time
}

func (c *scene) draw(s show) {
	if s.Cdg != c.cdg && time.Now().After(c.retry) {
		var b []byte
		var err error
		if s.Cdg != 0 {
			b, err = os.ReadFile(c.disc)
		}
		if err != nil {
			log.Printf("the disc: %v", err)
			c.retry = time.Now().Add(time.Second)
		} else {
			c.cdg = s.Cdg
			c.stage.SetSong(b)
		}
	}
	c.stage.Draw(float64(s.PosMs)/1000, lyricvideo.Info{Who: s.Who, Title: s.Title, Say: s.sayBreak(), Next: s.Next, Join: s.Join, Score: s.Score})
}

func timeIt(disc string, n int) {
	b, err := os.ReadFile(disc)
	if err != nil {
		fmt.Println(err)
		os.Exit(1)
	}
	st := lyricvideo.NewStage()
	st.SetSong(b)
	var sum, worst, first time.Duration
	size := 0
	for i := 0; i < n; i++ {
		t := time.Now()
		st.Draw(30+float64(i)/fps, lyricvideo.Info{Who: "Singer", Title: "Artist - Title", Next: "Next: somebody", Score: 70 + i/60%20})
		size += len(st.E.Encode(i == 0))
		d := time.Since(t)
		if i == 0 {
			first = d
			continue
		}
		sum, worst = sum+d, max(worst, d)
	}
	fmt.Printf("first picture %v, then %v each, %v at worst; %d KB for %d pictures\n", first, sum/time.Duration(max(n-1, 1)), worst, size/1024, n)
}
