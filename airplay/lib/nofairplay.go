// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package airplay

import (
	"context"
	"crypto/rand"
	"errors"
)

// TinyKaraoke builds the library without its FairPlay code (scripts/build_airplay.sh removes it). What is left is
// for receivers that pair with a code on their screen and take the pictures under that pairing's own keys.

var ErrFairPlayUnsupported = errors.New("built without FairPlay")

func (c *AirPlayClient) FairPlaySetup(context.Context) error { return ErrFairPlayUnsupported }

// deriveStreamKeys fills in the plain stream key, which the pairing's ChaCha20 keys replace on such receivers.
func (c *AirPlayClient) deriveStreamKeys() error {
	c.streamKey, c.streamIV = make([]byte, 16), make([]byte, 16)
	if c.encWriteKey == nil {
		rand.Read(c.streamKey) // never fails (crypto/rand)
		rand.Read(c.streamIV)
		return nil
	}
	copy(c.streamKey, c.encWriteKey)
	copy(c.streamIV, c.encReadKey)
	return nil
}

// PairsWithKeys says whether the receiver is one of those. An older one (a 3rd generation Apple TV) is not.
func (i *ReceiverInfo) PairsWithKeys() bool { return i.supportsCoreUtilsPairing() }
