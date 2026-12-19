// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

// TinyKaraoke's phone queue: a small web server that runs on the Move as a Schwung module service
// ("service" in module.json). Guests search the songs and queue one with their name; the host runs the show.
//
// The queue itself lives in the module (src/dsp/engine.c), so the Move, the browser remote and the phones
// always show the same one. This process talks to it over a Unix socket (src/dsp/link.h), remembers the queue
// in /tmp so it comes back when TinyKaraoke is opened again, and serves the pages in web/.
//
// Schwung gives a service a fixed environment, so on the Move the settings are in queue.json in the module's
// folder; the TK_QUEUE_* variables are for running it elsewhere (scripts/queue_dev.sh).
package main

import (
	"context"
	"errors"
	"log"
	"net"
	"net/http"
	"os"
	"os/signal"
	"path/filepath"
	"runtime/debug"
	"strconv"
	"syscall"
	"time"
)

const defaultPort = 8088

func env(name, def string) string {
	if v := os.Getenv(name); v != "" {
		return v
	}
	return def
}

// listenHTTP takes the wanted port, or one of the next four if something else has it: the Move's screen and
// the remote show the address that was taken.
func listenHTTP(port int) (net.Listener, int, error) {
	var first error
	for p := port; p < port+5; p++ {
		l, err := net.Listen("tcp", ":"+strconv.Itoa(p))
		if err == nil {
			return l, p, nil
		}
		if first == nil {
			first = err
		}
	}
	return nil, 0, first
}

func main() {
	log.SetFlags(log.LstdFlags)
	debug.SetGCPercent(50)
	debug.SetMemoryLimit(48 << 20)

	dir := env("TK_QUEUE_DIR", env("SCHWUNG_MODULE_DIR", "."))
	cfg, err := loadConfig(filepath.Join(dir, "queue.json"))
	if err != nil {
		log.Fatalf("queue.json: %v", err)
	}
	if p, err := strconv.Atoi(os.Getenv("TK_QUEUE_PORT")); err == nil && p > 0 {
		cfg.Port = p
	}
	sock := env("TINYKARAOKE_SOCK", "/tmp/tinykaraoke.sock")
	saved := env("TK_QUEUE_FILE", "/tmp/tinykaraoke_queue.json")

	ctx, stop := signal.NotifyContext(context.Background(), os.Interrupt, syscall.SIGTERM)
	defer stop()

	ul, err := listenSocket(sock)
	if err != nil {
		log.Fatalf("%s: %v", sock, err)
	}
	tl, port, err := listenHTTP(cfg.Port)
	if err != nil {
		ul.Close()
		log.Fatalf("port %d: %v", cfg.Port, err)
	}
	s := newServer(cfg, dir, saved)
	s.port = port
	hs := &http.Server{
		Handler:           s.handler(),
		ReadHeaderTimeout: 10 * time.Second,
		ReadTimeout:       20 * time.Second,
		IdleTimeout:       60 * time.Second,
		MaxHeaderBytes:    16 << 10,
		BaseContext:       func(net.Listener) context.Context { return ctx }, // ends the event streams too
	}
	go s.serveDSP(ul)
	go s.watchAddress(ctx)
	go func() {
		if err := hs.Serve(tl); err != nil && !errors.Is(err, http.ErrServerClosed) {
			log.Printf("http: %v", err)
			stop()
		}
	}()
	log.Printf("phone queue on port %d, socket %s", port, sock)

	<-ctx.Done()
	ul.Close() // removes the socket file
	s.hangUp()
	s.cast.stop() // the page would stay on the TV without us
	sctx, cancel := context.WithTimeout(context.Background(), 3*time.Second)
	defer cancel()
	if hs.Shutdown(sctx) != nil {
		hs.Close()
	}
	log.Print("stopped")
}
