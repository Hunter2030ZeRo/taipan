package cli

import (
	"fmt"
	"os"
	"syscall"
	"time"
)

// Identify the opened file, so symlinks and hard links share one digest.
// ctime also changes on writes that preserve size and restore mtime. Avoid
// coarse timestamps and files that may still be in the current clock tick.
func fileStamp(info os.FileInfo) string {
	stat, ok := info.Sys().(*syscall.Stat_t)
	if !ok || stat.Ctim.Nsec == 0 || time.Since(time.Unix(stat.Ctim.Unix())) < 10*time.Millisecond {
		return ""
	}
	return digestValues(fmt.Sprint(stat.Dev, stat.Ino, stat.Size, stat.Mtim, stat.Ctim))
}

func privateGraphDir(path string) bool {
	info, err := os.Lstat(path)
	if err != nil || !info.IsDir() || info.Mode().Perm()&0077 != 0 {
		return false
	}
	stat, ok := info.Sys().(*syscall.Stat_t)
	return ok && stat.Uid == uint32(os.Geteuid())
}
