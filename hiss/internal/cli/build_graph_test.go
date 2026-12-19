package cli

import (
	"bytes"
	"encoding/json"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func TestGraphSkipsDiscoveryOnlyForValidatedHits(t *testing.T) {
	dir, helper, files := buildFixture(t)
	t.Setenv("XDG_CACHE_HOME", filepath.Join(dir, "user"))
	for _, key := range []string{"LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"} {
		t.Setenv(key, "")
	}
	if loaderState() == "" {
		t.Skip("loader state unavailable")
	}
	write := func(path string, data []byte) {
		t.Helper()
		if err := os.WriteFile(path, data, 0700); err != nil {
			t.Fatal(err)
		}
	}
	source := files[0]
	module := files[1]
	compiler := filepath.Join(dir, "wrapper")
	write(compiler, []byte(`#!/bin/sh
if [ "$1" = "--build-inputs" ]; then
  echo probe >> "$HISS_BUILD_HELPER/calls"
  cat "$HISS_BUILD_HELPER/inputs"
  exit $?
fi
exec "$HISS_BUILD_HELPER/compiler" "$@"
`))
	higher := filepath.Join(dir, "first.tp")
	yes := true
	inputs := buildInputs{Version: 1, Files: []string{source, module, helper}, Cacheable: &yes, Entrypoint: &yes,
		Graph: &moduleGraph{Version: 1, Lookups: []moduleLookup{{source, higher, ""}, {source, module, module}}}}
	publish := func() {
		data, err := json.Marshal(inputs)
		if err != nil {
			t.Fatal(err)
		}
		write(filepath.Join(dir, "inputs"), data)
	}
	publish()
	count := 0
	build := func(probes int, want string, extra ...string) {
		t.Helper()
		code, log := invokeBuild(t, compiler, files[:1], append(extra, "--explain-cache")...)
		data, err := os.ReadFile(filepath.Join(dir, "calls"))
		count += probes
		if err != nil || code != 0 || !strings.Contains(log, want) || bytes.Count(data, []byte("probe\n")) != count || strings.Contains(log, "GRAPH ") != (probes == 0) {
			t.Fatalf("want %d calls and %s, got %q, %v, %d: %s", count, want, data, err, code, log)
		}
	}
	build(2, "BUILD ")
	build(0, "FRESH ")
	path := buildTarget{source: source, output: strings.TrimSuffix(source, ".tp")}.recordPath(options{})
	graph := graphPath(path, source, compiler)
	if data, err := os.ReadFile(path); err != nil || bytes.Contains(data, []byte(dir)) {
		t.Fatalf("raw path in project record or missing record: %v", err)
	}
	write(graph, []byte("broken"))
	build(1, "FRESH ")
	build(0, "FRESH ")
	write(module, []byte("source2"))
	build(2, "dependency changed")
	build(0, "FRESH ")
	write(higher, []byte("new module"))
	inputs.Graph.Lookups = []moduleLookup{{source, higher, higher}}
	inputs.Files[1] = higher
	publish()
	build(2, "BUILD ")
	build(0, "FRESH ")
	build(2, "forced by --rebuild", "--rebuild")
	build(2, "compiler options changed", "--lto", "thin")
	t.Setenv("HISS_GRAPH_TEST", "changed")
	build(2, "build environment changed", "--lto", "thin")
	write(source, []byte("source2"))
	inputs.Graph = nil
	publish()
	build(2, "source changed", "--lto", "thin")
	build(1, "FRESH ", "--lto", "thin")
}

func TestGraphTracksSymlinkResolutionWithSameFileSet(t *testing.T) {
	dir, compiler, files := buildFixture(t)
	source := filepath.Join(dir, "main.tp")
	alias := filepath.Join(dir, "alias.tp")
	if err := os.Symlink(files[0], alias); err != nil {
		t.Fatal(err)
	}
	yes := true
	in := buildInputs{Version: 1, Files: []string{files[0], files[1], compiler, source}, Cacheable: &yes,
		Graph: &moduleGraph{Version: 1, Lookups: []moduleLookup{{source, alias, files[0]}}}}
	if !in.matchesLookups() {
		t.Fatal("expected initial resolution")
	}
	before := in.graphID()
	if err := os.Remove(alias); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(files[1], alias); err != nil {
		t.Fatal(err)
	}
	if in.matchesLookups() {
		t.Fatal("missed symlink retarget")
	}
	in.Graph.Lookups[0].Resolved = files[1]
	if before == in.graphID() {
		t.Fatal("different resolutions have the same graph ID")
	}
}
