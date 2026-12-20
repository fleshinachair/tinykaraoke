// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only

package airplay

import (
	"bytes"
	"context"
	"io"
	"time"
)

type pushReader func() ([]byte, time.Time, error)

func (r pushReader) ReadVideoAccessUnit() (VideoAccessUnit, error) {
	au, at, err := r()
	return VideoAccessUnit{AnnexB: au, PTS: at}, err
}

// StreamH264 sends pictures from next (Annex B, and when each belongs on screen) until it fails or ctx ends.
func (s *MirrorSession) StreamH264(ctx context.Context, next func() ([]byte, time.Time, error)) error {
	ctx, cancel := context.WithCancel(ctx)
	defer cancel()
	done := make(chan struct{})
	close(done)
	c := &ScreenCapture{stdout: io.NopCloser(bytes.NewReader(nil)), frames: pushReader(next), cancel: cancel, waitCh: done, streamOnly: true}
	return s.StreamFrames(ctx, c, 0)
}
