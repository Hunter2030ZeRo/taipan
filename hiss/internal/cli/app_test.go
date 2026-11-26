package cli

import (
	"bytes"
	"context"
	"os"
	"path/filepath"
	"strings"
	"sync/atomic"
	"testing"
	"time"
)

func TestArguments(t *testing.T) {
	for _, args := range [][]string{{}, {"install"}, {"build"}, {"fmt", "x.tp", "--jobs", "0"},
		{"check", "x.tp", "-o", "x"}, {"run", "x.tp", "--check"}, {"fmt", "x.tp", "--timeout", "1"},
		{"test", "x.tp", "--timeout", "999999"}, {"test", "x.tp", "--rebuild"},
		{"check", "x.tp", "--cache-dir", "cache"}} {
		if _, err := parse(args); err == nil {
			t.Fatalf("accepted %q", args)
		}
	}
	o, err := parse([]string{"run", "a b.tp", "-o", "output path", "--", "--user-option", "value"})
	if err != nil || o.output != "output path" || len(o.arguments) != 2 {
		t.Fatalf("parse: %+v %v", o, err)
	}
}

func TestExplainArguments(t *testing.T) {
	o, err := parse([]string{"explain", "a.tp", "--threads", "4", "--module-path", "modules"})
	if err != nil || o.command != "explain" || o.threads != 4 || len(o.foreignArgs) != 2 {
		t.Fatalf("explain parse: %+v %v", o, err)
	}
	if _, err := parse([]string{"explain", "a.tp", "-o", "output"}); err == nil {
		t.Fatal("explain accepted an output file")
	}
}

func TestParallelIsBoundedAndOrdered(t *testing.T) {
	var active, peak atomic.Int32
	var tasks []func(context.Context) result
	for i := 0; i < 12; i++ {
		i := i
		tasks = append(tasks, func(context.Context) result {
			n := active.Add(1)
			for old := peak.Load(); n > old; old = peak.Load() {
				if peak.CompareAndSwap(old, n) {
					break
				}
			}
			time.Sleep(3 * time.Millisecond)
			active.Add(-1)
			return result{code: i}
		})
	}
	results := parallel(context.Background(), 3, tasks)
	if peak.Load() > 3 || peak.Load() < 2 {
		t.Fatalf("peak concurrency: %d", peak.Load())
	}
	for i, r := range results {
		if r.code != i {
			t.Fatal("results reordered")
		}
	}
	ctx, cancel := context.WithCancel(context.Background())
	cancel()
	for _, r := range parallel(ctx, 3, tasks) {
		if r.code != 130 {
			t.Fatal("cancelled task executed")
		}
	}
}

func TestFormatReplacementPreservesModeAndRejectsChangedSource(t *testing.T) {
	path := filepath.Join(t.TempDir(), "source.tp")
	if err := os.WriteFile(path, []byte("old"), 0640); err != nil {
		t.Fatal(err)
	}
	if err := replaceSource(path, []byte("stale"), []byte("new"), 0640); err == nil {
		t.Fatal("concurrent source overwritten")
	}
	if err := replaceSource(path, []byte("old"), []byte("new"), 0640); err != nil {
		t.Fatal(err)
	}
	info, err := os.Stat(path)
	if err != nil {
		t.Fatal(err)
	}
	text, err := os.ReadFile(path)
	if err != nil {
		t.Fatal(err)
	}
	if string(text) != "new" || info.Mode().Perm() != 0640 {
		t.Fatal("replacement lost content/mode")
	}
}

func TestSourceDiscoveryDeduplicatesAndSkipsBuild(t *testing.T) {
	dir := t.TempDir()
	if err := os.Mkdir(filepath.Join(dir, "build"), 0755); err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"b.tp", "a.tp", "build/skipped.tp"} {
		if err := os.WriteFile(filepath.Join(dir, name), nil, 0644); err != nil {
			t.Fatal(err)
		}
	}
	files, err := sources([]string{dir, filepath.Join(dir, "a.tp")}, false)
	if err != nil || len(files) != 2 || filepath.Base(files[0]) != "a.tp" {
		t.Fatalf("files %v %v", files, err)
	}
}

func TestMissingSourceAndUnknownCommands(t *testing.T) {
	var out, stderr bytes.Buffer
	code := Run(context.Background(), []string{"check", filepath.Join(t.TempDir(), "missing.tp")}, strings.NewReader(""), &out, &stderr)
	if code != 2 || stderr.Len() == 0 {
		t.Fatal("missing source accepted")
	}
	if code := Run(context.Background(), []string{"--help"}, nil, &out, &stderr); code != 0 {
		t.Fatal("help failed")
	}
}

func TestFormatDiffShowsChangesAndMissingNewline(t *testing.T) {
	diff := formatDiff("example.tp", []byte("a=1"), []byte("a = 1\n"))
	for _, fragment := range []string{"--- example.tp", "-a=1", "+a = 1", "No newline at end of file"} {
		if !strings.Contains(diff, fragment) {
			t.Fatalf("missing %q in %q", fragment, diff)
		}
	}
	newline := formatDiff("example.tp", []byte("a = 1"), []byte("a = 1\n"))
	if !strings.Contains(newline, "-a = 1") || !strings.Contains(newline, "+a = 1") {
		t.Fatal("final newline not reported")
	}
}

func TestCompilerBudgetAndFlags(t *testing.T) {
	for _, total := range []int{1, 2, 4, 8, 17} {
		for _, jobs := range []int{1, 4, 32} {
			o := (options{threads: total, jobs: jobs}).budget(6)
			if o.jobs*o.threads > total || o.jobs > jobs || o.jobs < 1 || o.threads < 1 {
				t.Fatalf("oversubscribed: total=%d jobs=%d: %+v", total, jobs, o)
			}
		}
	}
	o, err := parse([]string{"run", "main.tp", "--threads=4", "--lto=thin", "--time-report", "--", "arg", "--threads=99", "--lto=full"})
	if err != nil || o.threads != 4 || o.lto != "thin" || !o.timeReport || strings.Join(o.arguments, " ") != "arg --threads=99 --lto=full" {
		t.Fatalf("compiler/program flags: %+v %v", o, err)
	}
	if strings.Join(o.compilerArgs(), " ") != "--threads 4 --lto thin --time-report" {
		t.Fatal(o.compilerArgs())
	}
	if len(o.frontendArgs()) != 0 {
		t.Fatal("compiler flags leaked into frontend")
	}
	for _, args := range [][]string{
		{"build", "main.tp", "--threads=0"}, {"build", "main.tp", "--threads=257"},
		{"build", "main.tp", "--threads=auto=bad"}, {"build", "main.tp", "--lto=full"},
		{"fmt", "main.tp", "--threads=auto"}, {"lint", "main.tp", "--lto=off"},
	} {
		if _, err := parse(args); err == nil {
			t.Fatalf("accepted invalid flags %q", args)
		}
	}
}
