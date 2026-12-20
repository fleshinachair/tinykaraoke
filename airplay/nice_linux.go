// Copyright (c) 2026 Mathew Taylor — Licensed under GPL-3.0-only
package main

import (
	"os"
	"runtime"
	"strconv"
	"syscall"
)

// background lets everything else on the Move go first: a late picture is nothing, a late note is.
// Linux keeps the priority per thread, and new threads take it from the one that starts them.
func background() {
	runtime.GOMAXPROCS(2)
	tasks, _ := os.ReadDir("/proc/self/task")
	for _, t := range tasks {
		if id, err := strconv.Atoi(t.Name()); err == nil {
			syscall.Setpriority(syscall.PRIO_PROCESS, id, 10)
		}
	}
}
