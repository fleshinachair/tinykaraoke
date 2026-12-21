package main

import (
	"context"
	"fmt"
	"time"
)

// The Remote UI (the Schwung Manager's Tool tab) can't reach this service's pages, so it asks through the module:
// the `cast` param "lyrics" / "art" comes here as a `cast` event, and how the look-up stands goes back as `find`
// (n 0 lyrics, 1 pictures) in words the page shows as they are.

// short cuts s to n letters for a line on someone's screen.
func short(s string, n int) string {
	if r := []rune(s); len(r) > n {
		return string(r[:n-1]) + "…"
	}
	return s
}

// findTexts says how both look-ups stand. It walks the song folders: don't hold s.mu.
func (s *server) findTexts() [2]string {
	var out [2]string
	for i, v := range []struct {
		j    *lyricsJob
		what string
		left func() int
	}{
		{&s.lyr, "lyrics", func() int { return len(findBare(s.songDirs())) }},
		{&s.art.job, "picture", func() int { return len(s.art.missing()) }},
	} {
		v.j.mu.Lock()
		running, total, done, found, err := v.j.Running, v.j.Total, v.j.Done, len(v.j.Found), v.j.Error
		v.j.mu.Unlock()
		if running {
			out[i] = fmt.Sprintf("Looking up %s: %d of %d", map[bool]string{true: "lyrics", false: "pictures"}[i == 0], done, total)
			continue
		}
		left := v.left()
		switch {
		case total > 0 && err != "":
			out[i] = fmt.Sprintf("Found %d of %d. Stopped: %s", found, total, short(err, 28))
		case total > 0 && left > 0:
			out[i] = fmt.Sprintf("Found %d of %d. %d still have none.", found, total, left)
		case total > 0:
			out[i] = fmt.Sprintf("Found %d of %d.", found, total)
		case left > 0:
			out[i] = fmt.Sprintf("%d %s no %s.", left, map[bool]string{true: "song has", false: "songs have"}[left == 1], v.what)
		default:
			out[i] = "No song is missing its " + map[bool]string{true: "lyrics", false: "picture"}[i == 0] + "."
		}
		out[i] = short(out[i], 70)
	}
	return out
}

// tellFinds sends whichever of the two lines changed since the module last heard it.
func (s *server) tellFinds() {
	t := s.findTexts()
	s.mu.Lock()
	defer s.mu.Unlock()
	for i := range t {
		if t[i] != s.findTold[i] && s.tell(msg{"cmd": "find", "n": i, "val": t[i]}) == nil {
			s.findTold[i] = t[i]
		}
	}
}

// findSoon does that in a few seconds, once: pictures are found a song at a time as the library loads.
func (s *server) findSoon() {
	s.mu.Lock()
	defer s.mu.Unlock()
	if s.findTimer == nil {
		s.findTimer = time.AfterFunc(3*time.Second, func() {
			s.mu.Lock()
			s.findTimer = nil
			s.mu.Unlock()
			s.tellFinds()
		})
	}
}

// moveFind starts a look-up the Move asked for and keeps its line current until it ends.
func (s *server) moveFind(do string) {
	ctx := context.Background()
	var started bool
	if do == "lyrics" {
		started = s.findLyrics(ctx)
	} else {
		started = s.art.find(ctx, s.agent(), s.artChanged)
	}
	if !started {
		s.tellFinds() // going already: say so again
		return
	}
	for {
		s.tellFinds()
		j := &s.lyr
		if do == "art" {
			j = &s.art.job
		}
		j.mu.Lock()
		running := j.Running
		j.mu.Unlock()
		if !running {
			break
		}
		time.Sleep(1500 * time.Millisecond)
	}
	s.tellFinds()
}
