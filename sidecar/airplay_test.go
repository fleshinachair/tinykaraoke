// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"bufio"
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

// TestMain: started with -fake-airplay, this is a stand-in for tinykaraoke-airplay. Its TV's "port" picks what happens.
const (
	tvKnows = 7000 + iota // paired before
	tvAsks                // shows a code, 0042
	tvOld
	tvCrashes
	tvHangs
	tvLeaves // after the first picture
)

func TestMain(m *testing.M) {
	if len(os.Args) > 1 && os.Args[1] == "-fake-airplay" {
		fakeAirplay()
		return
	}
	os.Exit(m.Run())
}

func fakeAirplay() {
	arg := func(n string) string { return os.Args[slices.Index(os.Args, n)+1] }
	var port int
	fmt.Sscan(arg("-port"), &port)
	seen, _ := os.Create(arg("-log"))
	defer fmt.Fprintln(seen, "bye")
	say := func(s string) { fmt.Println(s) }
	switch port {
	case tvKnows:
		say(`{"ev":"on"}`)
	case tvAsks:
		say(`{"ev":"code"}`)
	case tvOld:
		say(`{"ev":"error","why":"old"}`)
		return
	case tvCrashes:
		return
	case tvLeaves:
		say(`{"ev":"on"}`)
		time.Sleep(100 * time.Millisecond)
		say(`{"ev":"error","why":"lost"}`)
		return
	}
	for in := bufio.NewScanner(os.Stdin); in.Scan(); {
		var m struct{ Code string }
		json.Unmarshal(in.Bytes(), &m)
		fmt.Fprintln(seen, in.Text())
		if m.Code == "0042" {
			say(`{"ev":"on"}`)
		} else if m.Code != "" {
			say(`{"ev":"code"}`)
		}
	}
	if port == tvHangs {
		time.Sleep(time.Minute)
	}
}

func airplayRig(t *testing.T, port int) (*rig, *phone, func() string) {
	fastCast(t)
	a, b := airplayWait, airplayQuit
	airplayWait, airplayQuit = 5*time.Second, 2*time.Second
	t.Cleanup(func() { airplayWait, airplayQuit = a, b })
	fakeNetwork(t,
		dnsService(airplayService, "Living Room", port, "deviceid=AA:BB", "features=0x5A7FFFF7,0x1E", "model=AppleTV11,1"),
		dnsService(airplayService, "Yamaha", 7000, "deviceid=CC:DD", "features=0x445F8A00,0x1C340", "model=RX-V485"))
	r, h := castRig(t)
	r.s.cast.air.prog, r.s.cast.air.args = os.Args[0], []string{"-fake-airplay"}
	return r, h, func() string { b, _ := os.ReadFile(filepath.Join(r.s.dir, "airplay.log")); return string(b) }
}

func TestAirplay(t *testing.T) {
	r, h, seen := airplayRig(t, tvAsks)
	d := dial(t, r.sock, "s1", "A", "B")
	r.phone().want(403, "POST", "/api/cast/code", `{"code":"0042"}`)
	h.want(502, "POST", "/api/cast/code", `{"code":"0042"}`) // nothing asks for one
	var got struct{ Devices []tv }
	json.Unmarshal([]byte(h.want(200, "GET", "/api/cast/devices", "")), &got)
	if want := []tv{{kindAirplay, "AA:BB", "Living Room", "Apple TV", "127.0.0.1", tvAsks}}; !slices.Equal(got.Devices, want) {
		t.Fatalf("%+v, want %+v (no receivers without a screen)", got.Devices, want)
	}
	asks := func(b string) {
		t.Helper()
		if !strings.Contains(b, `"code":true`) || h.cast() != "Living Room false" {
			t.Fatal(b, h.cast())
		}
		until(t, "the Move is told", func() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.cast == "6Living Room" })
	}
	asks(h.want(200, "POST", "/api/cast/start", `{"device":"AA:BB"}`))
	h.want(400, "POST", "/api/cast/code", `{"code":"42"}`)
	asks(h.want(200, "POST", "/api/cast/code", `{"code":"1111"}`)) // wrong: it shows another
	if b := h.want(200, "POST", "/api/cast/code", `{"code":" 00 42"}`); strings.Contains(b, `"code":true`) || h.cast() != "Living Room true" {
		t.Fatal(b, h.cast())
	}

	// it is told what to show
	d.mu.Lock()
	d.now = queued{Song: "Ann - A Song", Who: "Zoë"}
	d.state()
	d.say(msg{"ev": "pos", "gen": 1, "pos_ms": 5000, "playing": 1})
	d.say(msg{"ev": "live", "on": 1, "score": 77})
	d.mu.Unlock()
	until(t, "the song", func() bool { // as the TV page is told it
		var state, pos, live, words bool
		for _, l := range strings.Split(seen(), "\n") {
			var m struct {
				State *struct {
					Connected bool
					URL       string
					Now       struct{ Who, Name string }
				}
				Pos *struct {
					PosMs   int `json:"pos_ms"`
					Playing bool
				}
				Live  *struct{ Score int }
				Words *struct{ Gen uint32 }
			}
			json.Unmarshal([]byte(l), &m)
			state = state || m.State != nil && m.State.Connected && m.State.Now.Who == "Zoë" && m.State.Now.Name == "Ann - A Song" && strings.HasPrefix(m.State.URL, "http://127.0.0.1:")
			pos = pos || m.Pos != nil && m.Pos.Playing && m.Pos.PosMs == 5000
			live = live || m.Live != nil && m.Live.Score == 77
			words = words || m.Words != nil
		}
		return state && pos && live && words
	})
	h.want(200, "POST", "/api/cast/stop", "{}")
	if h.cast() != "" || !strings.HasSuffix(seen(), "bye\n") {
		t.Fatal("still on: ", h.cast(), seen())
	}
	r.s.mu.Lock()
	defer r.s.mu.Unlock()
	if r.s.watchers != 0 || len(r.s.streams) != 0 {
		t.Fatal("still watching")
	}
}

func TestAirplayFails(t *testing.T) {
	for port, with := range map[int]string{tvOld: "too old", tvCrashes: "stopped", tvHangs: "in time"} {
		_, h, _ := airplayRig(t, port)
		airplayWait, airplayQuit = time.Second, 200*time.Millisecond
		h.want(200, "GET", "/api/cast/devices", "")
		if b := h.want(502, "POST", "/api/cast/start", `{"device":"AA:BB"}`); !strings.Contains(b, with) || h.cast() != "" {
			t.Fatal(b, h.cast())
		}
	}
	for k, e := range airplayErrs {
		if len(e.short) > 47 {
			t.Fatal(k, len(e.short))
		}
	}
	r, h, _ := airplayRig(t, tvLeaves)
	h.want(200, "GET", "/api/cast/devices", "")
	h.want(200, "POST", "/api/cast/start", `{"device":"AA:BB"}`)
	until(t, "over", func() bool { return h.cast() == "" })
	r.s.cast.air.prog = "" // a package without it doesn't offer them
	if b := h.want(200, "GET", "/api/cast/devices", ""); strings.TrimSpace(b) != `{"devices":[]}` {
		t.Fatal(b)
	}
}

func TestAirplayFromTheMove(t *testing.T) {
	r, h, _ := airplayRig(t, tvAsks)
	d := dial(t, r.sock, "s1", "A")
	is := func(want string) func() bool {
		return func() bool { d.mu.Lock(); defer d.mu.Unlock(); return d.cast == want }
	}
	ask := func(do string, n int) { d.mu.Lock(); d.say(msg{"ev": "cast", "do": do, "n": n}); d.mu.Unlock() }
	ask("find", 0)
	until(t, "the list", is("2"))
	ask("start", 0)
	until(t, "the code", is("6Living Room"))
	ask("code", 42)
	until(t, "on", is("4Living Room"))
	ask("stop", 0)
	until(t, "off", is("0"))
	ask("code", 42)
	until(t, "too late", is("5"+errNoCode.short))
	// stopped while it waits for the code
	ask("start", 0)
	until(t, "the code", is("6Living Room"))
	ask("stop", 0)
	until(t, "off", is("0"))
	if h.cast() != "" {
		t.Fatal(h.cast())
	}
	// a TV that does both is there twice, and says which is which
	fakeNetwork(t, dnsMsg("x", 8009, "id=aa", "fn=Living Room", "ca=5"),
		dnsService(airplayService, "Living Room", 7000, "deviceid=AA:BB", "features=0x5A7FFFF7,0x1E"))
	l, err := r.s.cast.find(context.Background(), "127.0.0.1")
	if err != nil || len(l) != 2 || l[0].Name != "Living Room" || l[1].Name != "Living Room (AirPlay)" {
		t.Fatal(l, err)
	}
}
