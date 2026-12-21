// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package lyricvideo

// QR is a QR code, version 2 (25 x 25 modules), error correction L, mask 0, as the Move's own (src/ui/ui.js
// qrCode) and the TV page's (sidecar/web/qr.js): up to 32 bytes. true = dark; nil if the text is too long.
func QR(text string) [][]bool {
	const N, data, ec = 25, 34, 10
	if len(text) > 32 || text == "" {
		return nil
	}
	var bits []uint8
	put := func(v, c int) {
		for i := c - 1; i >= 0; i-- {
			bits = append(bits, uint8(v>>i&1))
		}
	}
	put(4, 4)
	put(len(text), 8)
	for i := 0; i < len(text); i++ {
		put(int(text[i]), 8)
	}
	put(0, min(4, data*8-len(bits)))
	for len(bits)%8 != 0 {
		bits = append(bits, 0)
	}
	for p := 0xEC; len(bits) < data*8; p ^= 0xEC ^ 0x11 {
		put(p, 8)
	}
	// Reed-Solomon over GF(256), polynomial 0x11D
	var exp [512]int
	var log [256]int
	for i, x := 0, 1; i < 255; i++ {
		exp[i], exp[i+255], log[x] = x, x, i
		if x <<= 1; x > 255 {
			x ^= 0x11D
		}
	}
	mul := func(a, b int) int {
		if a == 0 || b == 0 {
			return 0
		}
		return exp[log[a]+log[b]]
	}
	gen := []int{1}
	for i := 0; i < ec; i++ {
		g := make([]int, len(gen)+1)
		for j, c := range gen {
			g[j] ^= c
			g[j+1] ^= mul(c, exp[i])
		}
		gen = g
	}
	rem := make([]int, ec)
	for i := 0; i < data; i++ {
		b := 0
		for j := 0; j < 8; j++ {
			b = b<<1 | int(bits[i*8+j])
		}
		f := b ^ rem[0]
		rem = append(rem[1:], 0)
		for j := 0; j < ec; j++ {
			rem[j] ^= mul(gen[j+1], f)
		}
	}
	for _, r := range rem {
		put(r, 8)
	}
	// the fixed parts; -1 = free for data
	m := make([][]int, N)
	for y := range m {
		m[y] = make([]int, N)
		for x := range m[y] {
			m[y][x] = -1
		}
	}
	abs := func(v int) int { return max(v, -v) }
	finder := func(cx, cy int) {
		for y := -4; y <= 4; y++ {
			for x := -4; x <= 4; x++ {
				d, X, Y := max(abs(x), abs(y)), cx+x, cy+y
				if X >= 0 && X < N && Y >= 0 && Y < N {
					m[Y][X] = 1
					if d == 2 || d == 4 {
						m[Y][X] = 0
					}
				}
			}
		}
	}
	finder(3, 3)
	finder(N-4, 3)
	finder(3, N-4)
	for y := -2; y <= 2; y++ {
		for x := -2; x <= 2; x++ {
			m[18+y][18+x] = 1
			if max(abs(x), abs(y)) == 1 {
				m[18+y][18+x] = 0
			}
		}
	}
	for i := 8; i < N-8; i++ {
		m[6][i], m[i][6] = 1-i&1, 1-i&1
	}
	// the format (L, mask 0) with its check bits, twice, and the module that is always dark
	fmt := 8 << 10
	for i := 14; i >= 10; i-- {
		if fmt>>i&1 != 0 {
			fmt ^= 0x537 << (i - 10)
		}
	}
	fmt = (8<<10 | fmt) ^ 0x5412
	for i := 0; i < 15; i++ {
		b := fmt >> i & 1
		switch {
		case i < 6:
			m[i][8] = b
		case i < 8:
			m[i+1][8] = b
		default:
			m[N-15+i][8] = b
		}
		switch {
		case i < 8:
			m[8][N-1-i] = b
		case i == 8:
			m[8][7] = b
		default:
			m[8][14-i] = b
		}
	}
	m[N-8][8] = 1
	// the data, in two-wide columns from the right, up and down, masked
	k := 0
	for x, up := N-1, true; x > 0; x, up = x-2, !up {
		if x == 6 {
			x--
		}
		for i := 0; i < N; i++ {
			y := i
			if up {
				y = N - 1 - i
			}
			for c := x; c > x-2; c-- {
				if m[y][c] < 0 {
					v := 0
					if k < len(bits) {
						v = int(bits[k])
						k++
					}
					if (y+c)%2 == 0 {
						v ^= 1
					}
					m[y][c] = v
				}
			}
		}
	}
	out := make([][]bool, N)
	for y := range m {
		out[y] = make([]bool, N)
		for x, v := range m[y] {
			out[y][x] = v == 1
		}
	}
	return out
}
