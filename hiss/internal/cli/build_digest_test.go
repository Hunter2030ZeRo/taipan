package cli

import (
	"bytes"
	"os"
	"path/filepath"
	"strings"
	"testing"
	"time"
)

func stableStamp(t *testing.T, path string) string {
	t.Helper()
	// Let a freshly written input leave the conservative timestamp window.
	time.Sleep(20 * time.Millisecond)
	info, err := os.Stat(path)
	if err != nil {
		t.Fatal(err)
	}
	stamp := fileStamp(info)
	if stamp == "" {
		t.Skip("file identity with subsecond ctime unavailable")
	}
	return stamp
}

func TestLibraryDigestReuse(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	lib := filepath.Join(dir, "libexample.so.1.2")
	alias := filepath.Join(dir, "libexample.so")
	if err := os.WriteFile(lib, bytes.Repeat([]byte("a"), 256<<10), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(lib, alias); err != nil {
		t.Fatal(err)
	}
	stamp := stableStamp(t, lib)
	target := buildTarget{source: files[0], output: filepath.Join(dir, "a")}
	paths := []string{compiler, lib, alias}
	fingerprint := func(d *buildDigests, old buildRecord) buildRecord {
		t.Helper()
		r, err := d.fingerprint(old, target, compiler, paths, nil, "environment")
		if err != nil {
			t.Fatal(err)
		}
		return r
	}
	var cold, warm buildDigests
	first := fingerprint(&cold, buildRecord{})
	if _, ok := cold.files.Load(stamp); !ok || len(first.LibraryDigests) != 1 || len(first.Dependencies) != 2 {
		t.Fatal("aliases must share hashing but retain separate dependency paths")
	}
	second := fingerprint(&warm, first)
	if _, ok := warm.files.Load(stamp); ok || second.changed(first, paths) != "" {
		t.Fatal("warm pass reread a library or changed the fingerprint")
	}
	first.LibraryDigests[stamp] = "damaged"
	repaired := fingerprint(&warm, first)
	if _, ok := warm.files.Load(stamp); !ok || repaired.changed(second, paths) != "" {
		t.Fatal("damaged digest hint was not recomputed")
	}
	// A symlink can resolve to a different file without changing its path.
	other := filepath.Join(dir, "other")
	if err := os.WriteFile(other, bytes.Repeat([]byte("b"), 256<<10), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Remove(alias); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(other, alias); err != nil {
		t.Fatal(err)
	}
	if reason := fingerprint(&warm, second).changed(second, paths); !strings.Contains(reason, alias) {
		t.Fatalf("missed symlink replacement: %s", reason)
	}
}

func TestLargeBuildInputsAndLegacyRecord(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	lib := filepath.Join(dir, "runtime.a")
	contents := bytes.Repeat([]byte("a"), 256<<10)
	script, err := os.ReadFile(compiler)
	if err != nil {
		t.Fatal(err)
	}
	script = append(append(script, '#'), contents...)
	if err := os.WriteFile(compiler, script, 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(lib, contents, 0600); err != nil {
		t.Fatal(err)
	}
	compilerStamp := stableStamp(t, compiler)
	libStamp := stableStamp(t, lib)
	output := strings.TrimSuffix(files[0], ".tp")
	path := filepath.Join(dir, ".hiss", "cache", digestValues(output)+".json")
	build := func(want string) buildRecord {
		t.Helper()
		code, log := invokeBuild(t, compiler, files[:1], "--explain-cache")
		if code != 0 || !strings.Contains(log, want) {
			t.Fatalf("expected %s: %d %s", want, code, log)
		}
		r, reason := readRecord(path)
		if reason != "" {
			t.Fatal(reason)
		}
		return r
	}
	legacy := build("BUILD ")
	legacy.LibraryDigests = nil
	if err := writeRecord(path, legacy); err != nil {
		t.Fatal(err)
	}
	upgraded := build("FRESH ")
	if upgraded.LibraryDigests[compilerStamp] == "" || upgraded.LibraryDigests[libStamp] == "" {
		t.Fatal("legacy cache hit did not populate digest hints")
	}
	replace := func(path string, data []byte) {
		t.Helper()
		old, err := os.Stat(path)
		if err != nil {
			t.Fatal(err)
		}
		data[len(data)-1] = 'b'
		if err := os.WriteFile(path, data, 0600); err != nil {
			t.Fatal(err)
		}
		if err := os.Chtimes(path, old.ModTime(), old.ModTime()); err != nil {
			t.Fatal(err)
		}
		stableStamp(t, path)
	}
	replace(lib, contents)
	build("miss (dependency changed:")
	replace(compiler, script)
	build("miss (compiler changed)")
	build("FRESH ")
}
