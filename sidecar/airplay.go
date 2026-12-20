// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"bufio"
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"log"
	"os"
	"os/exec"
	"path/filepath"
	"strconv"
	"strings"
	"sync"
	"time"
)

// Casting to an Apple TV. It can't open our page, so it gets pictures: a program of its own (airplay/, beside this
// one in the module's folder) draws the lyrics, speaks AirPlay, and runs only while it is cast to. It is told what
// to show a line of JSON at a time; main.go there lists them.

const airplayProgram = "tinykaraoke-airplay"

var ( // the tests shorten them
	airplayWait = 40 * time.Second // to the picture, or to the question for the code
	airplayQuit = 5 * time.Second
)

// airplayer is how to run it: prog "" = this package came without.
type airplayer struct {
	prog string
	args []string // before ours (the tests')
	dir  string
	feed func(ctx context.Context, send func(any) error)
}

func findAirplay(dir string) string {
	p, err := filepath.Abs(filepath.Join(dir, airplayProgram))
	if err != nil {
		return ""
	}
	for _, x := range []string{p, p + ".exe"} {
		if i, err := os.Stat(x); err == nil && i.Mode().IsRegular() {
			return x
		}
	}
	return ""
}

var airplayErrs = map[string]castErr{
	"connect":  {"can't connect to it. Is it switched on?", "Can't connect to it. Is it switched on?"},
	"old":      {"it's too old for this: it takes an Apple TV HD or 4K", "Too old: it takes an Apple TV HD or 4K"},
	"password": {"it has an AirPlay password. Turn that off in its AirPlay settings, and try again", "Turn its AirPlay password off first"},
	"code":     {"that wasn't the code on its screen. Start again for a new one", "Not its code. Start again for a new one"},
	"refused":  {"it wouldn't take the picture (airplay.log on the Move says more)", "The TV refused the picture"},
	"lost":     {"the TV stopped showing it", "The TV stopped showing it"},
}

// airplay runs the program for x.tv: ask when the TV shows a code, ready once the picture is up. It returns when the
// cast is over.
func (x *casting) airplay(ctx context.Context, a airplayer, ask, ready func()) error {
	os.Chmod(a.prog, 0o755) // an installer may have lost that
	cmd := exec.Command(a.prog, append(a.args[:len(a.args):len(a.args)], "-target", x.tv.IP, "-port", strconv.Itoa(x.tv.Port), "-cdg", filepath.Join(a.dir, "now-playing.cdg"),
		"-creds", filepath.Join(a.dir, "airplay.json"), "-log", filepath.Join(a.dir, "airplay.log"))...)
	broken := castErr{"its AirPlay part won't start", "Its AirPlay part won't start"}
	in, err := cmd.StdinPipe()
	if err != nil {
		return broken
	}
	var out io.ReadCloser
	if out, err = cmd.StdoutPipe(); err == nil {
		err = cmd.Start()
	}
	if err != nil {
		log.Printf("%s: %v", a.prog, err)
		return broken
	}
	type event struct{ Ev, Why string }
	events := make(chan event)
	ctx, cancel := context.WithCancel(ctx)
	var feeding sync.WaitGroup
	read := make(chan struct{})
	go func() {
		defer close(read)
		defer close(events)
		for r := bufio.NewScanner(out); r.Scan(); {
			var e event
			if json.Unmarshal(r.Bytes(), &e) == nil {
				select {
				case events <- e:
				case <-ctx.Done():
				}
			}
		}
	}()
	defer func() {
		cancel()
		in.Close() // it gives the TV back, and ends
		late := time.AfterFunc(airplayQuit, func() { cmd.Process.Kill() })
		<-read
		cmd.Wait()
		late.Stop()
		feeding.Wait()
	}()

	var mu sync.Mutex
	send := func(v any) error {
		b, _ := json.Marshal(v)
		mu.Lock()
		defer mu.Unlock()
		_, err := in.Write(append(b, '\n'))
		return err
	}
	if a.feed != nil {
		feeding.Add(1)
		go func() { defer feeding.Done(); a.feed(ctx, send) }()
	}
	slow := time.NewTimer(airplayWait)
	defer slow.Stop()
	for {
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-slow.C:
			return castErr{"it didn't answer in time", "It didn't answer in time"}
		case c := <-x.codes:
			slow.Reset(airplayWait)
			send(msg{"code": c})
		case e, ok := <-events:
			switch {
			case !ok:
				return castErr{"its AirPlay part stopped", "Its AirPlay part stopped"}
			case e.Ev == "code": // it gives up by itself if nobody types it
				slow.Stop()
				ask()
			case e.Ev == "on":
				slow.Stop()
				ready()
			case e.Ev == "error":
				if w, ok := airplayErrs[e.Why]; ok {
					return w
				}
				return errors.New(cleanName(e.Why))
			}
		}
	}
}

// ---------------------------------------------------------------- what it shows

// feedTV sends what is on and where the song is, whenever that changes, until ctx ends.
func (s *server) feedTV(ctx context.Context, send func(any) error) {
	ch := make(chan struct{}, 1)
	s.mu.Lock()
	s.streams[ch] = true // a TV page like the others: it gets the score as it goes
	s.watching(1)
	s.mu.Unlock()
	defer func() {
		s.mu.Lock()
		delete(s.streams, ch)
		s.watching(-1)
		s.mu.Unlock()
	}()
	var last []byte
	var pos uint64
	for {
		s.mu.Lock()
		v := s.tvShow()
		b, _ := json.Marshal(v)
		news := !bytes.Equal(b, last) || s.posRev != pos
		last, pos = b, s.posRev
		v["pos_ms"], v["playing"] = int64(0), false
		if s.pos.gen == s.now.Gen && s.conn != nil {
			ms := s.pos.ms
			if s.pos.playing {
				ms += time.Since(s.pos.at).Milliseconds()
			}
			v["pos_ms"], v["playing"] = ms, s.pos.playing
		}
		s.mu.Unlock()
		if news && send(msg{"show": v}) != nil {
			return
		}
		select {
		case <-ctx.Done():
			return
		case <-ch:
		}
	}
}

// tvShow is the picture in words, as the lyrics page has them. s.mu is held.
func (s *server) tvShow() msg {
	n := s.now
	v := msg{"cdg": uint32(0), "who": "TinyKaraoke", "title": "", "next": "", "join": "", "score": -1, "breaks": append([][2]int64{}, n.Breaks...)}
	if u := s.joinURL(); u != "" {
		v["join"] = "Join: " + strings.TrimPrefix(u, "http://")
	}
	if s.conn == nil {
		v["next"] = "Open TinyKaraoke on the Move"
		return v
	}
	if len(n.Queue) == 0 {
		v["next"] = "Nobody is waiting: pick a song!"
	} else {
		q, when := n.Queue[0], "Next"
		if n.NextIn >= 0 {
			when = fmt.Sprintf("Next in %d s", n.NextIn)
		}
		v["next"] = when + ": " + strings.Trim(q.Who+", "+q.Name, ", ")
	}
	if n.Name == "" {
		return v
	}
	v["cdg"], v["who"] = n.Cdg, n.Name
	if n.Who != "" {
		v["who"], v["title"] = n.Who, n.Name
	}
	var l struct{ Score *int }
	if json.Unmarshal(s.live, &l) == nil && l.Score != nil {
		v["score"] = *l.Score
	}
	return v
}

// cleanCode is the four digits of a code as somebody typed it, or "".
func cleanCode(s string) string {
	s = strings.Map(func(r rune) rune {
		if r >= '0' && r <= '9' {
			return r
		}
		return -1
	}, s)
	if len(s) != 4 {
		return ""
	}
	return s
}
