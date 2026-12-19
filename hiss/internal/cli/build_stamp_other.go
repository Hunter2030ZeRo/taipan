//go:build !linux

package cli

import "os"

func fileStamp(os.FileInfo) string { return "" }

func privateGraphDir(string) bool { return false }
