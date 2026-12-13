package cli

import (
	"bytes"
	"context"
	"encoding/json"
	"os"
	"path/filepath"
	"slices"
	"strings"
	"testing"
	"time"
)

func writeProject(t *testing.T, root, manifest string) string {
	t.Helper()
	if err := os.MkdirAll(root, 0755); err != nil {
		t.Fatal(err)
	}
	path := filepath.Join(root, "Hiss.toml")
	if err := os.WriteFile(path, []byte(manifest), 0600); err != nil {
		t.Fatal(err)
	}
	return path
}

func projectOptions(t *testing.T, args ...string) options {
	t.Helper()
	o, err := parse(args)
	if err != nil {
		t.Fatalf("%q: %v", args, err)
	}
	return o
}

func TestProjectDiscovery(t *testing.T) {
	outer := t.TempDir()
	writeProject(t, outer, "invalid parent")
	root := filepath.Join(outer, "my project")
	path := writeProject(t, root, `[project]
name = "hello"
entry = "source files/start.tp"
sources = ["source files", "test files"]
[build]
output-dir = "compiled files"
cache-dir = "build cache"
module-paths = ["module files"]
jobs = 2
threads = 6
[profile.dev]
jobs = 3
[test]
timeout = 17
[lint]
deny-warnings = true
allow = ["TP1001"]
`)
	nested := filepath.Join(root, "source files", "nested")
	if err := os.MkdirAll(nested, 0755); err != nil {
		t.Fatal(err)
	}
	cwd, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	if err := os.Chdir(nested); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		if err := os.Chdir(cwd); err != nil {
			t.Error(err)
		}
	})

	entry := filepath.Join(root, "source files", "start.tp")
	output := filepath.Join(root, "compiled files", "dev", "hello")
	roots := []string{filepath.Dir(entry), filepath.Join(root, "test files")}
	for _, command := range []string{"build", "run", "explain"} {
		o := projectOptions(t, command)
		if o.manifest != path || !slices.Equal(o.files, []string{entry}) || (command != "explain" && o.output != output) {
			t.Fatalf("%s resolved the wrong project or entry: %+v", command, o)
		}
	}
	for _, command := range []string{"check", "test", "fmt", "lint"} {
		o := projectOptions(t, command)
		if !slices.Equal(o.files, roots) || !slices.Equal(o.frontendArgs(), []string{"--module-path", filepath.Join(root, "module files")}) {
			t.Fatalf("%s has incorrect source or module roots: %+v", command, o)
		}
	}

	// Config is read-only and does not need the compiler, tools or an existing entry.
	var out, stderr bytes.Buffer
	if status := Run(context.Background(), []string{"config"}, nil, &out, &stderr); status != 0 || stderr.Len() != 0 {
		t.Fatalf("config returned %d: %s", status, &stderr)
	}
	var cfg struct {
		Manifest, Profile, Entry, Output, Target, LTO string
		Sources, Allow                                []string
		ModulePaths                                   []string `json:"module_paths"`
		CacheDir                                      string   `json:"cache_dir"`
		Jobs                                          int
		Threads                                       int  `json:"thread_budget"`
		Timeout                                       int  `json:"test_timeout"`
		Deny                                          bool `json:"deny_warnings"`
	}
	if err := json.Unmarshal(out.Bytes(), &cfg); err != nil {
		t.Fatal(err)
	}
	if cfg.Manifest != path || cfg.Profile != "dev" || cfg.Entry != entry || cfg.Output != output ||
		cfg.CacheDir != filepath.Join(root, "build cache") || !slices.Equal(cfg.Sources, roots) ||
		!slices.Equal(cfg.ModulePaths, []string{filepath.Join(root, "module files")}) ||
		cfg.Target != "native" || cfg.Jobs != 3 || cfg.Threads != 6 || cfg.LTO != "off" ||
		cfg.Timeout != 17 || !cfg.Deny || !slices.Equal(cfg.Allow, []string{"TP1001"}) {
		t.Fatalf("incorrect effective config: %s", &out)
	}
	if _, err := os.Stat(filepath.Dir(output)); !os.IsNotExist(err) {
		t.Fatal("config created build directories")
	}

	o := projectOptions(t, "lint", "--no-deny-warnings", "--allow", "TP1002", "--allow", "TP1003")
	if o.deny || !slices.Contains(o.allow, "TP1001") || !slices.Contains(o.allow, "TP1002") || !slices.Contains(o.allow, "TP1003") {
		t.Fatalf("lint policy overrides lost: %+v", o)
	}
	if o := projectOptions(t, "test", "--timeout", "5"); o.timeout != 5*time.Second {
		t.Fatal("manifest overrode CLI timeout")
	}
	if o := projectOptions(t, "build", "--profile", "dev", "single file.tp"); o.manifest != path || o.files[0] != "single file.tp" || o.jobs != 3 {
		t.Fatalf("profile did not opt explicit files into project settings: %+v", o)
	}
	writeProject(t, nested, "invalid nearest manifest")
	if _, err := parse([]string{"build"}); err == nil {
		t.Fatal("skipped invalid nearest manifest")
	}
	if o := projectOptions(t, "build", "single file.tp"); o.manifest != "" || o.outputDir != "" || o.files[0] != "single file.tp" {
		t.Fatalf("explicit file unexpectedly used project settings: %+v", o)
	}
}

func TestProjectProfilePrecedence(t *testing.T) {
	root := t.TempDir()
	path := writeProject(t, root, `[build]
jobs = 1
threads = 2
lto = "off"
module-paths = ["libs"]
[profile.release]
jobs = 3
threads = 8
target = "aarch64-linux"
lto = "thin"
`)
	o := projectOptions(t, "build", "--manifest-path", path, "--profile", "release")
	if o.jobs != 3 || o.threads != 8 || o.lto != "thin" || o.target != "aarch64-linux" ||
		o.output != filepath.Join(root, "build", "release", "aarch64-linux", "main") ||
		o.files[0] != filepath.Join(root, "src", "main.tp") {
		t.Fatalf("release profile did not override build defaults: %+v", o)
	}
	o = projectOptions(t, "build", "--manifest-path", path, "--profile", "release", "-j", "5", "--threads=auto",
		"--lto=off", "--target=native", "--output-dir", "custom bin", "--cache-dir", "custom cache", "--module-path", "local libs")
	if o.jobs != 5 || o.threads != 0 || o.lto != "off" || o.target != "native" ||
		o.output != filepath.Join("custom bin", "main") || o.cacheDir != "custom cache" ||
		!slices.Equal(o.frontendArgs(), []string{"--module-path", "local libs", "--module-path", filepath.Join(root, "libs")}) {
		t.Fatalf("flags did not override the profile: %+v", o)
	}
	o = projectOptions(t, "build", "--manifest-path", path, "other.tp", "-o", "other bin")
	if o.output != "other bin" || !slices.Equal(o.files, []string{"other.tp"}) || o.threads != 2 {
		t.Fatalf("explicit manifest should apply defaults to explicit sources: %+v", o)
	}
	for _, command := range []string{"run", "test"} {
		if _, err := parse([]string{command, "--manifest-path", path, "--profile", "release"}); err == nil {
			t.Fatalf("%s accepted a cross target", command)
		}
	}
}

func TestProjectValidation(t *testing.T) {
	root := t.TempDir()
	for _, invalid := range []string{
		`[build`, `build.threds = 4`, `build.jobs = 0`, `build.threads = 257`,
		`build.lto = "full"`, `build.jobs = "auto"`, `build.target = "../escape"`,
		`profile.release.threads = 0`, `profile."../escape".jobs = 1`,
		`test.timeout = 86401`, `lint.allow = ["TP9999"]`, `project.entry = "../outside.tp"`,
		`project.entry = "src/main"`, `project.entry = "/outside.tp"`, `project.name = "source.tp"`, `project.sources = []`,
		`project.sources = ["../outside"]`, `build.output-dir = "../outside"`,
		`build.cache-dir = "../outside"`, `build.module-paths = [""]`,
	} {
		path := writeProject(t, root, invalid)
		if _, err := parse([]string{"build", "--manifest-path", path}); err == nil || !strings.Contains(err.Error(), path) {
			t.Errorf("expected a manifest-specific error for %q, got %v", invalid, err)
		}
	}
	path := writeProject(t, root, "")
	for _, args := range [][]string{
		{"build", "--manifest-path", path, "--profile", "missing"}, {"config", "main.tp"},
		{"build", "main.tp", "-o", "bin", "--output-dir", "out"}, {"check", "main.tp", "--output-dir", "out"},
		{"lint", "main.tp", "--allow", "TP0000"}, {"build", "main.tp", "--allow", "TP1001"},
		{"fmt", "main.tp", "--no-deny-warnings"}, {"lint", "main.tp", "--allow"},
	} {
		if _, err := parse(args); err == nil {
			t.Errorf("accepted invalid flags %q", args)
		}
	}
}

func TestProjectBuildOutputs(t *testing.T) {
	root, compiler, files := buildFixture(t)
	path := writeProject(t, root, "[project]\nname = \"example\"\nentry = \"a.tp\"\n")
	if code, stderr := invokeBuild(t, compiler, nil, "--manifest-path", path); code != 0 {
		t.Fatalf("project build failed: %s", stderr)
	}
	if _, err := os.Stat(filepath.Join(root, "build", "dev", "example")); err != nil {
		t.Fatal(err)
	}
	if code, stderr := invokeBuild(t, compiler, nil, "--manifest-path", path, "-o", path); code == 0 || !strings.Contains(stderr, "overwrite") {
		t.Fatalf("manifest overwrite was not rejected: %d %s", code, stderr)
	}
	duplicate := filepath.Join(root, "second", "a.tp")
	if err := os.MkdirAll(filepath.Dir(duplicate), 0755); err != nil {
		t.Fatal(err)
	}
	if err := os.WriteFile(duplicate, nil, 0600); err != nil {
		t.Fatal(err)
	}
	if code, stderr := invokeBuild(t, compiler, []string{files[0], duplicate}, "--output-dir", filepath.Join(root, "shared bin")); code == 0 || !strings.Contains(stderr, "duplicate build output") {
		t.Fatalf("ambiguous build outputs were not rejected: %d %s", code, stderr)
	}
}

func TestProjectFormattingConfinesDiscoveredFiles(t *testing.T) {
	root := t.TempDir()
	path := writeProject(t, root, "project.sources = ['.']\n")
	outside := filepath.Join(t.TempDir(), "external.tp")
	if err := os.WriteFile(outside, []byte("def f()->None:\n  return\n"), 0600); err != nil {
		t.Fatal(err)
	}
	if err := os.Symlink(outside, filepath.Join(root, "linked.tp")); err != nil {
		t.Skip(err)
	}
	var stderr bytes.Buffer
	if status := Run(context.Background(), []string{"fmt", "--manifest-path", path}, nil, &bytes.Buffer{}, &stderr); status != 2 ||
		!strings.Contains(stderr.String(), "refusing to format") {
		t.Fatalf("format followed a symlink out of the project: %d %s", status, &stderr)
	}
}
