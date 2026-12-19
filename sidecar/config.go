// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io/fs"
	"math/big"
	"os"
	"regexp"
)

// config is queue.json in the module's folder: made on the first run, and the user's to edit.
type config struct {
	Port   int    `json:"port"`
	Pin    string `json:"pin"`    // for the host page: 4 to 8 digits
	Secret string `json:"secret"` // signs the host's cookie
}

var pinRe = regexp.MustCompile(`^[0-9]{4,8}$`)

func randomHex(n int) string {
	b := make([]byte, n)
	rand.Read(b) // never fails (crypto/rand)
	return hex.EncodeToString(b)
}

func loadConfig(path string) (config, error) {
	var c config
	b, err := os.ReadFile(path)
	if err != nil && !errors.Is(err, fs.ErrNotExist) {
		return c, err
	}
	if err == nil {
		if err := json.Unmarshal(b, &c); err != nil {
			return c, err
		}
	}
	was := c
	if c.Port < 1 || c.Port > 65530 {
		c.Port = defaultPort
	}
	if !pinRe.MatchString(c.Pin) {
		n, err := rand.Int(rand.Reader, big.NewInt(900000))
		if err != nil {
			return c, err
		}
		c.Pin = big.NewInt(0).Add(n, big.NewInt(100000)).String()
	}
	if len(c.Secret) < 32 {
		c.Secret = randomHex(24)
	}
	if c != was {
		b, _ := json.MarshalIndent(c, "", "  ")
		if err := writeFile(path, append(b, '\n')); err != nil {
			return c, err
		}
	}
	return c, nil
}

// hostToken is the host's cookie. A new PIN makes the old ones worthless.
func (c config) hostToken() string {
	m := hmac.New(sha256.New, []byte(c.Secret))
	m.Write([]byte("host:" + c.Pin))
	return hex.EncodeToString(m.Sum(nil))
}

// writeFile replaces path in one step, readable by its owner only.
func writeFile(path string, b []byte) error {
	tmp := path + ".new"
	os.Remove(tmp)
	f, err := os.OpenFile(tmp, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0o600) // EXCL: never through someone's symlink in /tmp
	if err != nil {
		return err
	}
	_, err = f.Write(b)
	if e := f.Close(); err == nil {
		err = e
	}
	if err == nil {
		err = os.Rename(tmp, path)
	}
	if err != nil {
		os.Remove(tmp)
	}
	return err
}
