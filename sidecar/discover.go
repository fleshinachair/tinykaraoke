// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"context"
	"encoding/binary"
	"errors"
	"net"
	"slices"
	"strconv"
	"strings"
	"time"
)

// Finding the TVs: a multicast DNS question for each kind ("who offers _googlecast._tcp?"), and the answers.

const (
	castService    = "_googlecast._tcp.local"
	airplayService = "_airplay._tcp.local"
	kindAirplay    = "airplay"
)

var ( // the tests ask a stand-in
	discoverTime = 2500 * time.Millisecond
	mdnsGroup    = &net.UDPAddr{IP: net.IPv4(224, 0, 0, 251), Port: 5353}
)

// tv is a Chromecast, a TV with one in it, or (Kind) an Apple TV or another that takes pictures over AirPlay.
type tv struct {
	Kind  string `json:"kind,omitempty"`
	ID    string `json:"id"`
	Name  string `json:"name"`
	Model string `json:"model"`
	IP    string `json:"ip"`
	Port  int    `json:"port"`
}

const (
	dnsA   = 1
	dnsPTR = 12
	dnsTXT = 16
	dnsSRV = 33
)

var errDNS = errors.New("bad DNS message")

// dnsName reads the name at off: its text, and where what follows it starts.
func dnsName(b []byte, off int) (string, int, error) {
	var parts []string
	end := -1
	for hops := 0; hops < 64; hops++ { // a name can point back into the message, but not for ever
		if off >= len(b) {
			return "", 0, errDNS
		}
		n := int(b[off])
		switch {
		case n == 0:
			if end < 0 {
				end = off + 1
			}
			return strings.Join(parts, "."), end, nil
		case n&0xC0 == 0xC0:
			if off+1 >= len(b) {
				return "", 0, errDNS
			}
			if end < 0 {
				end = off + 2
			}
			off = (n&0x3F)<<8 | int(b[off+1])
		case n&0xC0 != 0 || off+1+n > len(b):
			return "", 0, errDNS
		default:
			parts = append(parts, string(b[off+1:off+1+n]))
			off += 1 + n
		}
	}
	return "", 0, errDNS
}

// found gathers the records: a TV's name, port and address can come in different messages.
type found struct {
	names []string          // the services' instances, as they were heard
	label map[string]string // how they spell themselves
	srv   map[string]srvRecord
	txt   map[string]map[string]string
	addr  map[string]string // host name -> IP
}

type srvRecord struct {
	host, from string
	port       int
}

func newFound() *found {
	return &found{label: map[string]string{}, srv: map[string]srvRecord{}, txt: map[string]map[string]string{}, addr: map[string]string{}}
}

// add takes one message that came from the address from.
func (f *found) add(b []byte, from string) error {
	if len(b) < 12 || b[2]&0x80 == 0 { // not an answer
		return errDNS
	}
	count := func(i int) int { return int(binary.BigEndian.Uint16(b[i:])) }
	off := 12
	for range count(4) {
		_, next, err := dnsName(b, off)
		if err != nil {
			return err
		}
		off = next + 4
	}
	for range count(6) + count(8) + count(10) {
		name, next, err := dnsName(b, off)
		if err != nil || next+10 > len(b) {
			return errDNS
		}
		kind, at := count(next), next+10
		off = at + count(next+8)
		if off > len(b) {
			return errDNS
		}
		data, key := b[at:off], strings.ToLower(name)
		switch kind {
		case dnsPTR:
			if who, _, err := dnsName(b, at); err == nil && (key == castService || key == airplayService) {
				label := who
				if who = strings.ToLower(who); strings.HasSuffix(who, "."+key) && !slices.Contains(f.names, who) && len(f.names) < 64 {
					f.names = append(f.names, who)
					f.label[who] = label[:max(len(label)-len(key)-1, 0)]
				}
			}
		case dnsSRV:
			if len(data) < 7 {
				continue
			}
			if host, _, err := dnsName(b, at+6); err == nil {
				f.srv[key] = srvRecord{strings.ToLower(host), from, int(binary.BigEndian.Uint16(data[4:]))}
			}
		case dnsTXT:
			t := map[string]string{}
			for len(data) > 0 && 1+int(data[0]) <= len(data) {
				k, v, _ := strings.Cut(string(data[1:1+int(data[0])]), "=")
				t[strings.ToLower(k)] = v
				data = data[1+int(data[0]):]
			}
			f.txt[key] = t
		case dnsA:
			if len(data) == 4 {
				f.addr[key] = net.IP(data).String()
			}
		}
	}
	return nil
}

// airplayScreen says whether an AirPlay receiver takes pictures (bit 7), from its "features=0x5A7FFFF7,0x1E".
func airplayScreen(features string) bool {
	low, _, _ := strings.Cut(features, ",")
	n, err := strconv.ParseUint(strings.TrimPrefix(strings.ToLower(low), "0x"), 16, 64)
	return err == nil && n&(1<<7) != 0
}

// tvs lists what was found, by name. Speakers and speaker groups offer the same services, but can't show a page.
func (f *found) tvs() []tv {
	out := []tv{}
	for _, n := range f.names {
		s, ok := f.srv[n]
		if !ok || s.port == 0 {
			continue
		}
		t := f.txt[n]
		if strings.HasSuffix(n, "."+airplayService) {
			if !airplayScreen(t["features"]) {
				continue
			}
			d := tv{Kind: kindAirplay, ID: t["deviceid"], Name: cleanName(f.label[n]), Model: cleanName(t["model"]), IP: f.addr[s.host], Port: s.port}
			if d.IP == "" {
				d.IP = s.from
			}
			if d.ID == "" {
				d.ID = n
			}
			if strings.HasPrefix(d.Model, "AppleTV") {
				d.Model = "Apple TV"
			}
			out = append(out, d)
			continue
		}
		if ca, err := strconv.Atoi(t["ca"]); err == nil && ca&1 == 0 { // bit 0: it has a picture
			continue
		}
		d := tv{ID: t["id"], Name: cleanName(t["fn"]), Model: cleanName(t["md"]), IP: f.addr[s.host], Port: s.port}
		if d.IP == "" {
			d.IP = s.from
		}
		if d.ID == "" {
			d.ID = n
		}
		if d.Name == "" {
			d.Name = f.label[n]
		}
		out = append(out, d)
	}
	for i, a := range out { // a TV can be both
		if a.Kind == kindAirplay && slices.ContainsFunc(out, func(b tv) bool { return b.Kind != a.Kind && b.Name == a.Name }) {
			out[i].Name += " (AirPlay)"
		}
	}
	slices.SortFunc(out, func(a, b tv) int { return strings.Compare(strings.ToLower(a.Name), strings.ToLower(b.Name)) })
	return out
}

// dnsQuery asks who offers a service.
func dnsQuery(service string) []byte {
	query := []byte{0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0}
	for _, p := range strings.Split(service, ".") {
		query = append(append(query, byte(len(p))), p...)
	}
	return append(query, 0, 0, dnsPTR, 0x80, 1) // 0x80: answer to me alone, please
}

// discover asks the network ip is on, through group, for Chromecasts and these other services, and listens for d.
func discover(ctx context.Context, ip string, group *net.UDPAddr, d time.Duration, others ...string) ([]tv, error) {

	// bound to the Wi-Fi's address, Linux also sends the question out there and not over USB
	c, err := net.ListenUDP("udp4", &net.UDPAddr{IP: net.ParseIP(ip)})
	if err != nil {
		return nil, err
	}
	defer c.Close()
	conns := []*net.UDPConn{c}
	if group.IP.IsMulticast() { // some answer to everyone all the same
		if m, err := net.ListenMulticastUDP("udp4", interfaceOf(ip), group); err == nil {
			defer m.Close()
			conns = append(conns, m)
		}
	}
	type packet struct {
		b    []byte
		from string
	}
	in := make(chan packet, 64)
	end := time.Now().Add(d)
	for _, c := range conns {
		c.SetReadDeadline(end)
		go func() {
			b := make([]byte, 9000)
			for {
				n, from, err := c.ReadFromUDP(b)
				if err != nil {
					return
				}
				select {
				case in <- packet{slices.Clone(b[:n]), from.IP.String()}:
				default:
				}
			}
		}()
	}
	ask := func() (err error) {
		for _, s := range append([]string{castService}, others...) {
			if _, e := c.WriteToUDP(dnsQuery(s), group); e != nil {
				err = e
			}
		}
		return err
	}
	if err := ask(); err != nil {
		return nil, err
	}
	again, done := time.After(d*2/5), time.After(d) // Wi-Fi drops multicast now and then: ask twice
	f := newFound()
	for {
		select {
		case p := <-in:
			f.add(p.b, p.from) // a broken one is somebody else's trouble
		case <-again:
			ask()
		case <-done:
			return f.tvs(), nil
		case <-ctx.Done():
			return nil, ctx.Err()
		}
	}
}

// interfaceOf finds the network card with this address (nil: let the system choose).
func interfaceOf(ip string) *net.Interface {
	ifs, _ := net.Interfaces()
	for _, i := range ifs {
		addrs, _ := i.Addrs()
		for _, a := range addrs {
			if n, ok := a.(*net.IPNet); ok && n.IP.String() == ip {
				return &i
			}
		}
	}
	return nil
}
