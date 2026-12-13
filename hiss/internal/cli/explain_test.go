package cli

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"runtime"
	"strings"
	"testing"
)

func TestExplainStructured(t *testing.T) {
	if runtime.GOOS == "windows" {
		t.Skip("shell fixture")
	}
	root := t.TempDir()
	compiler := filepath.Join(root, "taipanc")
	if err := os.WriteFile(compiler, []byte("#!/bin/sh\n[ \"$1\" = --explain-memory=json ] || exit 2\ncat \"$2\"\n"), 0700); err != nil {
		t.Fatal(err)
	}
	const report = `{"version":1,"engine":"libmemprove","source":"main.tp","lean_checked_initialization_rules":false,
		"functions":[{"name":"tail[i32]","location":{"path":"main.tp","line":1,"column":1},"extra_field":42,
		"releases":{"status":"guarded"},"decisions":[{"kind":"possible_automatic_join","location":{"line":4,"column":5}}],
		"dependencies":[{"kind":"slice","parameter":0}],"bindings":[{"id":0,"name":"values","storage":"borrowed view","type":"Slice[i32]"}]},
		{"name":"other","releases":{"status":"not_applicable"}}]}`
	var files []string
	for i, body := range []string{report, report, "invalid", `{"version":2}`} {
		file := filepath.Join(root, string(rune('a'+i))+".tp")
		if err := os.WriteFile(file, []byte(body), 0600); err != nil {
			t.Fatal(err)
		}
		files = append(files, file)
	}
	var out, stderr bytes.Buffer
	run := func(args ...string) int {
		out.Reset()
		stderr.Reset()
		return Run(context.Background(), append([]string{"explain", "--compiler", compiler}, args...), nil, &out, &stderr)
	}
	if status := run(files[0], "--function", "tail"); status != 0 {
		t.Fatal(stderr.String())
	}
	for _, fragment := range []string{"tail[i32]", "borrows values", "Guarded RAII", "L4:5", ".join()", "Lean verification was not run"} {
		if !strings.Contains(out.String(), fragment) {
			t.Fatalf("missing %q in %s", fragment, &out)
		}
	}
	if status := run("--function", "tail", "--json", files[0], files[1]); status != 0 {
		t.Fatal(stderr.String())
	}
	var reports []memoryReport
	if json.Unmarshal(out.Bytes(), &reports) != nil || len(reports) != 2 || len(reports[0].Functions) != 1 ||
		!strings.Contains(out.String(), "extra_field") || strings.Contains(out.String(), "other") {
		t.Fatalf("expected two filtered reports with original fields: %s", &out)
	}
	for _, args := range [][]string{
		{files[0], "--json", files[2]}, {files[3], "--json"}, {files[0], "--function", "missing"},
		{files[0], "--function"}, {files[0], "--summary", "--json"},
	} {
		if status := run(args...); status == 0 || out.Len() != 0 || stderr.Len() == 0 {
			t.Fatalf("invalid or partial output for %v: %d %s %s", args, status, &out, &stderr)
		}
	}
	for _, command := range []string{"check", "run", "fmt", "test", "build", "lint"} {
		if _, err := parse([]string{command, "file.tp", "--summary"}); err == nil {
			t.Fatalf("%s accepted --summary", command)
		}
	}
}
