package cli

import (
	"bytes"
	"context"
	"os"
	"path/filepath"
	"strings"
	"testing"
)

func runCreate(t *testing.T, want int, args ...string) string {
	t.Helper()
	var out, stderr bytes.Buffer
	code := Run(context.Background(), args, nil, &out, &stderr)
	if code != want || (code == 0) != (stderr.Len() == 0) {
		t.Fatalf("hiss %q returned %d, expected %d: %s%s", args, code, want, &out, &stderr)
	}
	return out.String() + stderr.String()
}

func checkContents(t *testing.T, path, want string) {
	t.Helper()
	got, err := os.ReadFile(path)
	if err != nil || string(got) != want {
		t.Fatalf("%s: got %q, expected %q (%v)", path, got, want, err)
	}
}

func TestNewProject(t *testing.T) {
	root := filepath.Join(t.TempDir(), "nested dir", "my-app")
	t.Setenv("HISS_TAIPANC", "missing-compiler")
	t.Setenv("HISS_FRONTEND_TOOLS", "missing-tools")
	runCreate(t, 0, "new", root)
	checkContents(t, filepath.Join(root, "src", "main.tp"), starterSource)
	checkContents(t, filepath.Join(root, ".gitignore"), projectIgnore)
	path := filepath.Join(root, "Hiss.toml")
	o := projectOptions(t, "build", "--manifest-path", path)
	if o.files[0] != filepath.Join(root, "src", "main.tp") || o.output != filepath.Join(root, "build", "dev", "my-app") {
		t.Fatalf("wrong entry or output: %+v", o)
	}
	if o := projectOptions(t, "build", "--manifest-path", path, "--profile", "release"); o.lto != "thin" {
		t.Fatal("expected a release profile with ThinLTO")
	}
	for _, command := range []string{"new", "init"} {
		runCreate(t, 1, command, root)
	}
	checkContents(t, filepath.Join(root, "src", "main.tp"), starterSource)
}

func TestInitAdoptsExistingSources(t *testing.T) {
	for _, entry := range []string{"main.tp", "src/main.tp", "custom dir/app.tp"} {
		t.Run(entry, func(t *testing.T) {
			root := filepath.Join(t.TempDir(), "my app")
			source := filepath.Join(root, entry)
			if err := os.MkdirAll(filepath.Dir(source), 0755); err != nil {
				t.Fatal(err)
			}
			ignore := filepath.Join(root, ".gitignore")
			for path, contents := range map[string]string{source: "# user source\r\n", ignore: "keep me\n"} {
				if err := os.WriteFile(path, []byte(contents), 0600); err != nil {
					t.Fatal(err)
				}
			}
			args := []string{"init", "--name=demo", root}
			if strings.HasPrefix(entry, "custom") {
				args = append(args, "--entry", entry)
			}
			runCreate(t, 0, args...)
			m := filepath.Join(root, "Hiss.toml")
			o := projectOptions(t, "run", "--manifest-path", m)
			if o.files[0] != source || filepath.Base(o.output) != "demo" {
				t.Fatalf("unexpected source or name: %+v", o)
			}
			checkContents(t, source, "# user source\r\n")
			checkContents(t, ignore, "keep me\n")
			if entry != "src/main.tp" {
				if _, err := os.Lstat(filepath.Join(root, "src")); !os.IsNotExist(err) {
					t.Fatal("unexpected src directory")
				}
			}
		})
	}
}

func TestInitHereIgnoresParentManifest(t *testing.T) {
	parent := t.TempDir()
	path := writeProject(t, parent, "invalid parent")
	root := filepath.Join(parent, "inner")
	if err := os.Mkdir(root, 0755); err != nil {
		t.Fatal(err)
	}
	cwd, err := os.Getwd()
	if err != nil {
		t.Fatal(err)
	}
	if err := os.Chdir(root); err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() {
		if err := os.Chdir(cwd); err != nil {
			t.Error(err)
		}
	})
	runCreate(t, 0, "init")
	checkContents(t, path, "invalid parent")
	if o := projectOptions(t, "run"); o.manifest != filepath.Join(root, "Hiss.toml") || filepath.Base(o.output) != "inner" {
		t.Fatalf("wrong project: %+v", o)
	}
}

func TestCreationErrorsLeaveFilesAlone(t *testing.T) {
	root := t.TempDir()
	target := filepath.Join(root, "unused")
	for _, args := range [][]string{
		{"new"}, {"new", ""}, {"new", target, "second"}, {"new", target, "--name"},
		{"new", target, "--name", "../oops"}, {"new", target, "--name=demo.tp"},
		{"new", target, "--name=x", "--name=y"}, {"new", target, "--entry", "app.tp"},
		{"init", root, "extra"}, {"init", root, "--entry="}, {"init", "--profile", "release"},
	} {
		runCreate(t, 2, args...)
	}
	for _, cmd := range []string{"new", "init"} {
		if message := runCreate(t, 0, cmd, "--help"); !strings.Contains(message, "hiss "+cmd) {
			t.Fatal(message)
		}
	}
	runCreate(t, 1, "new", root)
	runCreate(t, 1, "init", target)
	for _, entry := range []string{"../escape.tp", "missing.tp", "wrong.go", filepath.Join(root, "abs.tp")} {
		runCreate(t, 1, "init", root, "--entry", entry)
	}
	if items, err := os.ReadDir(root); err != nil || len(items) != 0 {
		t.Fatalf("unexpected changes: %v, %v", items, err)
	}
	path := writeProject(t, root, "# existing manifest\n")
	runCreate(t, 1, "init", root)
	checkContents(t, path, "# existing manifest\n")
	if items, err := os.ReadDir(root); err != nil || len(items) != 1 {
		t.Fatalf("init modified existing project: %v, %v", items, err)
	}
}

func TestInitAmbiguousAndLinkedPaths(t *testing.T) {
	root := t.TempDir()
	if err := os.Mkdir(filepath.Join(root, "src"), 0755); err != nil {
		t.Fatal(err)
	}
	for _, name := range []string{"src/main.tp", "main.tp"} {
		if err := os.WriteFile(filepath.Join(root, name), []byte(name), 0644); err != nil {
			t.Fatal(err)
		}
	}
	if msg := runCreate(t, 1, "init", root); !strings.Contains(msg, "--entry") {
		t.Fatal(msg)
	}
	runCreate(t, 0, "init", root, "--entry=main.tp")
	checkContents(t, filepath.Join(root, "src/main.tp"), "src/main.tp")
	checkContents(t, filepath.Join(root, "main.tp"), "main.tp")

	for _, name := range []string{"src", "Hiss.toml", "main.tp", "link.tp"} {
		t.Run(name, func(t *testing.T) {
			dir, outside := t.TempDir(), t.TempDir()
			dest := outside
			if name != "src" {
				dest = filepath.Join(outside, "data.tp")
				if name == "link.tp" {
					if err := os.WriteFile(dest, nil, 0600); err != nil {
						t.Fatal(err)
					}
				}
			}
			if err := os.Symlink(dest, filepath.Join(dir, name)); err != nil {
				t.Skip(err)
			}
			args := []string{"init", dir}
			if name == "link.tp" {
				args = append(args, "--entry", name)
			}
			runCreate(t, 1, args...)
			if items, err := os.ReadDir(dir); err != nil || len(items) != 1 {
				t.Fatalf("unexpected files after refusal: %v, %v", items, err)
			}
			if _, err := os.Lstat(filepath.Join(outside, "main.tp")); !os.IsNotExist(err) {
				t.Fatal("wrote outside project")
			}
		})
	}
}

func TestConcurrentInit(t *testing.T) {
	root := t.TempDir()
	results := make(chan int, 2)
	for range 2 {
		go func() {
			results <- Run(context.Background(), []string{"init", root}, nil, &bytes.Buffer{}, &bytes.Buffer{})
		}()
	}
	if a, b := <-results, <-results; a+b != 1 {
		t.Fatalf("expected one success and one refusal, got %d and %d", a, b)
	}
	checkContents(t, filepath.Join(root, "src", "main.tp"), starterSource)
	projectOptions(t, "build", "--manifest-path", filepath.Join(root, "Hiss.toml"))
}
