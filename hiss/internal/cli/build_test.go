package cli

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"sync"
	"testing"
	"time"
)

type buildEvent struct {
	Source string
	Kind   string
	Time   int64
}

func TestBuildCompilerHelper(t *testing.T) {
	dir := os.Getenv("HISS_BUILD_HELPER")
	if dir == "" {
		return
	}
	args := os.Args
	for len(args) != 0 && args[0] != "--" {
		args = args[1:]
	}
	args = args[1:]
	if len(args) >= 1 && args[0] == "--build-inputs" {
		executable, _ := os.Executable()
		_, err := os.Stat(filepath.Join(dir, "uncacheable"))
		cacheable := os.IsNotExist(err)
		json.NewEncoder(os.Stdout).Encode(buildInputs{Version: 1, Cacheable: &cacheable,
			Files: []string{args[1], filepath.Join(dir, "runtime.a"), executable}})
		os.Exit(0)
	}
	if len(args) < 3 || args[1] != "-o" {
		os.Exit(2)
	}
	for i := 3; i < len(args); i++ {
		switch args[i] {
		case "--time-report":
		case "--threads", "--lto", "-I", "-D", "-L", "-l", "--module-path", "--link-object":
			if i+1 == len(args) {
				os.Exit(2)
			}
			i++
		default:
			os.Exit(2)
		}
	}
	event := func(kind string) {
		file, err := os.OpenFile(filepath.Join(dir, "events"), os.O_CREATE|os.O_APPEND|os.O_WRONLY, 0600)
		if err != nil {
			os.Exit(2)
		}
		data, _ := json.Marshal(buildEvent{Source: args[0], Kind: kind, Time: time.Now().UnixNano()})
		file.Write(append(data, '\n'))
		file.Close()
	}
	event("start")
	text, err := os.ReadFile(args[0])
	if err != nil {
		os.Exit(2)
	}
	time.Sleep(80 * time.Millisecond)
	if strings.Contains(string(text), "slow") {
		time.Sleep(10 * time.Second)
	}
	if strings.Contains(string(text), "fail") {
		fmt.Fprintln(os.Stderr, "controlled compiler failure")
		os.Exit(1)
	}
	if err := os.WriteFile(args[2], []byte("#!/bin/sh\nprintf 'ran\\n'\n"), 0755); err != nil {
		os.Exit(2)
	}
	if err := os.Chmod(args[2], 0755); err != nil {
		os.Exit(2)
	}
	event("end")
	os.Exit(0)
}

func buildFixture(t *testing.T) (string, string, []string) {
	t.Helper()
	if runtime.GOOS != "linux" {
		t.Skip("native ELF builds require Linux")
	}
	dir := t.TempDir()
	t.Setenv("HISS_BUILD_HELPER", dir)
	executable, err := os.Executable()
	if err != nil {
		t.Fatal(err)
	}
	compiler := filepath.Join(dir, "compiler")
	script := "#!/bin/sh\nexec '" + strings.ReplaceAll(executable, "'", "'\\''") + "' -test.run=TestBuildCompilerHelper -- \"$@\"\n"
	if err := os.WriteFile(compiler, []byte(script), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(filepath.Join(dir, "runtime.a"), []byte("runtime1"), 0600); err != nil {
		t.Fatal(err)
	}
	files := []string{filepath.Join(dir, "a.tp"), filepath.Join(dir, "b.tp")}
	for _, file := range files {
		if err := os.WriteFile(file, []byte("source1"), 0600); err != nil {
			t.Fatal(err)
		}
	}
	return dir, compiler, files
}

func events(t *testing.T, dir string) []buildEvent {
	t.Helper()
	data, err := os.ReadFile(filepath.Join(dir, "events"))
	if err != nil && !os.IsNotExist(err) {
		t.Fatal(err)
	}
	var results []buildEvent
	for _, line := range strings.Split(strings.TrimSpace(string(data)), "\n") {
		if line == "" {
			continue
		}
		var event buildEvent
		if err := json.Unmarshal([]byte(line), &event); err != nil {
			t.Fatal(err)
		}
		results = append(results, event)
	}
	return results
}

func invokeBuild(t *testing.T, compiler string, files []string, extra ...string) (int, string) {
	t.Helper()
	args := append([]string{"build", "--compiler", compiler, "--jobs", "2"}, files...)
	args = append(args, extra...)
	var out, stderr bytes.Buffer
	code := Run(context.Background(), args, nil, &out, &stderr)
	return code, out.String() + stderr.String()
}

func TestIncrementalBuildInvalidatesContentToolchainAndArtifacts(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	wantBuilds := 0
	build := func(delta int, extra ...string) {
		t.Helper()
		code, output := invokeBuild(t, compiler, files, extra...)
		if code != 0 {
			t.Fatalf("build: %d: %s", code, output)
		}
		wantBuilds += delta
		count := 0
		for _, event := range events(t, dir) {
			if event.Kind == "start" {
				count++
			}
		}
		if count != wantBuilds || strings.Count(output, "BUILD ") != delta || strings.Count(output, "FRESH ") != len(files)-delta {
			t.Fatalf("expected %d builds, got %d; %s", wantBuilds, count, output)
		}
	}
	build(2)
	build(0)
	info, _ := os.Stat(files[0])
	if err := os.Chtimes(files[0], time.Now(), time.Now()); err != nil {
		t.Fatal(err)
	}
	build(0)
	if err := os.WriteFile(files[0], []byte("source2"), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Chtimes(files[0], info.ModTime(), info.ModTime()); err != nil {
		t.Fatal(err)
	}
	build(1)
	if err := os.WriteFile(filepath.Join(dir, "runtime.a"), []byte("runtime2"), 0600); err != nil {
		t.Fatal(err)
	}
	build(2)
	script, _ := os.ReadFile(compiler)
	if err := os.WriteFile(compiler, append(script, '\n'), 0755); err != nil {
		t.Fatal(err)
	}
	build(2)
	if err := os.WriteFile(strings.TrimSuffix(files[0], ".tp"), []byte("damaged"), 0755); err != nil {
		t.Fatal(err)
	}
	build(1)
	if err := os.Remove(strings.TrimSuffix(files[1], ".tp")); err != nil {
		t.Fatal(err)
	}
	build(1)
	if err := os.Chmod(strings.TrimSuffix(files[0], ".tp"), 0650); err != nil {
		t.Fatal(err)
	}
	build(1)
	records, _ := filepath.Glob(filepath.Join(dir, ".hiss", "cache", "*.json"))
	if len(records) != 2 {
		t.Fatal("missing cache records")
	}
	if err := os.WriteFile(records[0], []byte("broken"), 0600); err != nil {
		t.Fatal(err)
	}
	build(1)
	build(2, "--rebuild")
	build(0)
}

func TestExplainCache(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	if _, err := parse([]string{"check", files[0], "--explain-cache"}); err == nil {
		t.Fatal("check accepted --explain-cache")
	}
	write := func(path, content string) {
		t.Helper()
		if err := os.WriteFile(path, []byte(content), 0600); err != nil {
			t.Fatal(err)
		}
	}
	source := files[0]
	output := strings.TrimSuffix(source, ".tp")
	record := filepath.Join(dir, ".hiss", "cache", digestValues(output)+".json")
	build := func(reason string, args ...string) {
		t.Helper()
		code, log := invokeBuild(t, compiler, files[:1], append(args, "--explain-cache")...)
		if code != 0 || !strings.Contains(log, "CACHE "+source+": "+reason) || strings.Contains(log, "private-value") {
			t.Fatalf("expected %q, got %d %s", reason, code, log)
		}
	}
	build("miss (no cache record)")
	if code, log := invokeBuild(t, compiler, files[:1]); code != 0 || log != "FRESH "+source+"\n" {
		t.Fatalf("default output or cache key changed: %d %s", code, log)
	}
	write(source, "source2")
	build("miss (source changed)")
	write(filepath.Join(dir, "runtime.a"), "runtime2")
	build("miss (dependency changed: " + fmt.Sprintf("%q", filepath.Join(dir, "runtime.a")) + ")")
	build("miss (forced by --rebuild)", "--rebuild")
	write(output, "damaged")
	build("miss (output changed)")
	if err := os.Remove(output); err != nil {
		t.Fatal(err)
	}
	build("miss (output missing)")
	write(record, "broken")
	build("miss (invalid cache record)")
	write(record, `{"version":1}`)
	build("miss (cache format changed)")
	t.Setenv("HISS_TEST_SECRET", "private-value")
	build("miss (build environment changed)")
	build("miss (compiler options changed)", "-D", "KEY=private-value")
	if data, err := os.ReadFile(record); err != nil || bytes.Contains(data, []byte("private-value")) {
		t.Fatal("missing cache record or secret written to disk")
	}
	var stdout, stderr bytes.Buffer
	code := Run(context.Background(), []string{"run", "--compiler", compiler, source, "--explain-cache",
		"-D", "KEY=private-value"}, nil, &stdout, &stderr)
	if code != 0 || stdout.String() != "ran\n" || !strings.Contains(stderr.String(), "hit (inputs and output match)") {
		t.Fatalf("unexpected run result: %d %s %s", code, stdout.String(), stderr.String())
	}
	write(filepath.Join(dir, "uncacheable"), "")
	build("miss (incomplete build inputs)")
	build("miss (incomplete build inputs)")
}

func TestBuildJobsOverlapAndSerialMode(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	if code, output := invokeBuild(t, compiler, files); code != 0 {
		t.Fatal(output)
	}
	list := events(t, dir)
	if len(list) != 4 || list[0].Kind != "start" || list[1].Kind != "start" {
		t.Fatalf("compiler processes did not overlap: %v", list)
	}
	if code, output := invokeBuild(t, compiler, files, "--rebuild", "--jobs", "1"); code != 0 {
		t.Fatal(output)
	}
	list = events(t, dir)[4:]
	if len(list) != 4 || list[0].Kind != "start" || list[1].Kind != "end" || list[2].Kind != "start" {
		t.Fatalf("serial compiler processes overlapped: %v", list)
	}
}

func TestConcurrentBuildsShareOutputLockAcrossCaches(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	var group sync.WaitGroup
	for i := 0; i < 2; i++ {
		group.Add(1)
		go func() {
			defer group.Done()
			code, output := invokeBuild(t, compiler, files[:1])
			if code != 0 {
				t.Errorf("build: %s", output)
			}
		}()
	}
	group.Wait()
	if len(events(t, dir)) != 2 {
		t.Fatal("concurrent builds recompiled an unchanged output")
	}
	first, err := lockBuild(context.Background(), strings.TrimSuffix(files[0], ".tp")+".hiss-lock")
	if err != nil {
		t.Fatal(err)
	}
	defer first()
	ctx, cancel := context.WithTimeout(context.Background(), 50*time.Millisecond)
	defer cancel()
	var out, stderr bytes.Buffer
	code := Run(ctx, []string{"build", "--compiler", compiler, "--cache-dir", filepath.Join(dir, "other-cache"), files[0]}, nil, &out, &stderr)
	if code != 130 || len(events(t, dir)) != 2 {
		t.Fatalf("cancelled lock waiter compiled: %d %s", code, stderr.String())
	}
}

func TestBuildFailureDoesNotPublishOrRunStaleOutput(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	if code, output := invokeBuild(t, compiler, files[:1]); code != 0 {
		t.Fatal(output)
	}
	outputPath := strings.TrimSuffix(files[0], ".tp")
	original, _ := os.ReadFile(outputPath)
	if err := os.WriteFile(files[0], []byte("fail"), 0600); err != nil {
		t.Fatal(err)
	}
	var out, stderr bytes.Buffer
	code := Run(context.Background(), []string{"run", "--compiler", compiler, files[0]}, nil, &out, &stderr)
	current, _ := os.ReadFile(outputPath)
	if code != 1 || out.Len() != 0 || !bytes.Equal(original, current) {
		t.Fatalf("failed build published or ran output: %d %s %s", code, out.String(), stderr.String())
	}
	if code, output := invokeBuild(t, compiler, files[:1]); code != 1 || strings.Contains(output, "FRESH ") {
		t.Fatal("failed build was cached")
	}
	if len(events(t, dir)) != 4 {
		t.Fatal("failed build did not retry")
	}
}

func TestBuildOutputValidation(t *testing.T) {
	_, _, files := buildFixture(t)
	for _, output := range []string{files[0], filepath.Dir(files[0])} {
		if _, err := buildTargets(files[:1], output); err == nil {
			t.Fatalf("unsafe output accepted: %s", output)
		}
	}
	if _, err := buildTargets(files, "one-output"); err == nil {
		t.Fatal("ambiguous batch output accepted")
	}
	link := filepath.Join(filepath.Dir(files[0]), "link")
	if err := os.Symlink(files[1], link); err != nil {
		t.Fatal(err)
	}
	if _, err := buildTargets(files[:1], link); err == nil {
		t.Fatal("symlink output accepted")
	}
}

func TestBuildRejectsChangingInputAndCancelsCompilation(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	if code, output := invokeBuild(t, compiler, files[:1]); code != 0 {
		t.Fatal(output)
	}
	outputPath := strings.TrimSuffix(files[0], ".tp")
	original, _ := os.ReadFile(outputPath)
	finished := make(chan result, 1)
	go func() {
		var out, stderr bytes.Buffer
		code := Run(context.Background(), []string{"build", "--compiler", compiler, "--rebuild", files[0]}, nil, &out, &stderr)
		finished <- result{code: code, err: stderr.String()}
	}()
	deadline := time.Now().Add(5 * time.Second)
	for len(events(t, dir)) < 3 && time.Now().Before(deadline) {
		time.Sleep(time.Millisecond)
	}
	if len(events(t, dir)) < 3 {
		t.Fatal("compiler did not start")
	}
	if err := os.WriteFile(files[0], []byte("changed"), 0600); err != nil {
		t.Fatal(err)
	}
	r := <-finished
	current, _ := os.ReadFile(outputPath)
	if r.code != 1 || !strings.Contains(r.err, "source changed during build") || !bytes.Equal(current, original) {
		t.Fatalf("changing input published: %d %s", r.code, r.err)
	}
	if err := os.WriteFile(files[0], []byte("slow"), 0600); err != nil {
		t.Fatal(err)
	}
	ctx, cancel := context.WithTimeout(context.Background(), 1200*time.Millisecond)
	defer cancel()
	var out, stderr bytes.Buffer
	code := Run(ctx, []string{"build", "--compiler", compiler, files[0]}, nil, &out, &stderr)
	current, _ = os.ReadFile(outputPath)
	temporary, _ := filepath.Glob(filepath.Join(dir, ".hiss-build-*"))
	if code != 130 || !bytes.Equal(current, original) || len(temporary) != 0 {
		t.Fatalf("cancelled build published or leaked output: %d %s", code, stderr.String())
	}
}
