package cli

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strings"
)

type buildTarget struct {
	source, output string
}

type buildInputs struct {
	Version    int      `json:"version"`
	Files      []string `json:"files"`
	Cacheable  *bool    `json:"cacheable,omitempty"`
	Entrypoint *bool    `json:"entrypoint,omitempty"`
}

type buildRecord struct {
	Version int    `json:"version"`
	Key     string `json:"key"`
	Binary  string `json:"binary"`
}

func digestFile(path string) (string, error) {
	file, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer file.Close()
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		return "", fmt.Errorf("not a regular build input: %s", path)
	}
	hash := sha256.New()
	if _, err := io.Copy(hash, file); err != nil {
		return "", err
	}
	return hex.EncodeToString(hash.Sum(nil)), nil
}

func digestValues(values ...string) string {
	data, _ := json.Marshal(values)
	hash := sha256.Sum256(data)
	return hex.EncodeToString(hash[:])
}

func buildTargets(files []string, output string) ([]buildTarget, error) {
	if output != "" && len(files) != 1 {
		return nil, errors.New("-o requires exactly one build source")
	}
	var targets []buildTarget
	seen := make(map[string]bool)
	for _, source := range files {
		path := output
		if path == "" {
			path = strings.TrimSuffix(source, filepath.Ext(source))
		}
		absolute, err := filepath.Abs(path)
		if err != nil {
			return nil, err
		}
		parent, err := filepath.EvalSymlinks(filepath.Dir(absolute))
		if err != nil {
			return nil, err
		}
		absolute = filepath.Join(parent, filepath.Base(absolute))
		if info, err := os.Lstat(absolute); err == nil {
			if info.Mode()&os.ModeSymlink != 0 || !info.Mode().IsRegular() {
				return nil, fmt.Errorf("output must be a regular file, not a symlink or directory: %s", absolute)
			}
			for _, input := range files {
				inputInfo, err := os.Stat(input)
				if err != nil {
					return nil, err
				}
				if os.SameFile(info, inputInfo) {
					return nil, errors.New("output must not overwrite source")
				}
			}
		} else if !errors.Is(err, os.ErrNotExist) {
			return nil, err
		}
		for _, input := range files {
			if absolute == input {
				return nil, errors.New("output must not overwrite source")
			}
		}
		if seen[absolute] {
			return nil, fmt.Errorf("duplicate build output: %s", absolute)
		}
		seen[absolute] = true
		targets = append(targets, buildTarget{source: source, output: absolute})
	}
	return targets, nil
}

func compilerInputs(ctx context.Context, compiler, source string, arguments []string) ([]string, error) {
	r := capture(ctx, compiler, append([]string{"--build-inputs", source}, arguments...)...)
	if r.code != 0 {
		return nil, errors.New("compiler cannot report build inputs; building without cache")
	}
	var inputs buildInputs
	if err := json.Unmarshal([]byte(r.out), &inputs); err != nil || inputs.Version != 1 || len(inputs.Files) == 0 {
		return nil, errors.New("invalid compiler build inputs; building without cache")
	}
	inputs.Files = append(inputs.Files, compiler)
	seen := make(map[string]bool)
	var paths []string
	for _, path := range inputs.Files {
		if !filepath.IsAbs(path) {
			return nil, errors.New("compiler reported a relative build input; building without cache")
		}
		if !seen[path] {
			paths = append(paths, path)
			seen[path] = true
		}
	}
	sort.Strings(paths)
	if inputs.Cacheable != nil && !*inputs.Cacheable {
		return paths, errors.New("native library/script inputs are not fully tracked; building without cache")
	}
	return paths, nil
}

func entrySources(ctx context.Context, o options, files []string, compiler string) ([]string, error) {
	o = o.budget(len(files))
	var tasks []func(context.Context) result
	for _, file := range files {
		tasks = append(tasks, func(ctx context.Context) result {
			return capture(ctx, compiler, append([]string{"--build-inputs", file}, o.compilerArgs()...)...)
		})
	}
	results := parallel(ctx, o.jobs, tasks)
	var entries []string
	for i, r := range results {
		if r.code != 0 {
			return nil, fmt.Errorf("%s: %s", files[i], r.err)
		}
		var info buildInputs
		if err := json.Unmarshal([]byte(r.out), &info); err != nil || info.Version != 1 {
			return nil, fmt.Errorf("invalid module metadata for %s", files[i])
		}
		if info.Entrypoint == nil || *info.Entrypoint {
			entries = append(entries, files[i])
		}
	}
	if len(entries) == 0 {
		return nil, errors.New("no main entry points found in build directory")
	}
	return entries, nil
}

func protectBuildInputs(output string, paths []string) error {
	info, err := os.Stat(output)
	if errors.Is(err, os.ErrNotExist) {
		return nil
	}
	if err != nil {
		return err
	}
	for _, path := range paths {
		input, err := os.Stat(path)
		if err != nil {
			return err
		}
		if os.SameFile(info, input) {
			return fmt.Errorf("output must not overwrite build input: %s", path)
		}
	}
	return nil
}

func fingerprint(paths, environment []string) (string, error) {
	values := []string{"hiss-build-v1", runtime.GOOS, runtime.GOARCH}
	values = append(values, environment...)
	for _, path := range paths {
		digest, err := digestFile(path)
		if err != nil {
			return "", err
		}
		values = append(values, path, digest)
	}
	return digestValues(values...), nil
}

func cacheHit(recordPath, key, output string) bool {
	data, err := os.ReadFile(recordPath)
	if err != nil {
		return false
	}
	var record buildRecord
	if json.Unmarshal(data, &record) != nil || record.Version != 1 || record.Key != key {
		return false
	}
	info, err := os.Stat(output)
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0100 == 0 {
		return false
	}
	digest, err := digestFile(output)
	return err == nil && digest == record.Binary
}

func writeRecord(path string, record buildRecord) error {
	data, err := json.Marshal(record)
	if err != nil {
		return err
	}
	file, err := os.CreateTemp(filepath.Dir(path), ".record-*")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	defer file.Close()
	if _, err = file.Write(data); err != nil {
		return err
	}
	if err = file.Close(); err != nil {
		return err
	}
	return os.Rename(file.Name(), path)
}

func buildOne(ctx context.Context, o options, target buildTarget, compiler string, paths, environment []string, toolchain string) result {
	fail := func(err error) result { return result{code: 1, err: fmt.Sprintf("%s: %v\n", target.source, err)} }
	if err := protectBuildInputs(target.output, paths); err != nil {
		return fail(err)
	}
	trackedInputs := toolchain
	if trackedInputs == "" && len(paths) != 0 {
		var err error
		trackedInputs, err = fingerprint(paths, environment)
		if err != nil {
			return fail(err)
		}
	}
	cacheDir := o.cacheDir
	if cacheDir == "" {
		cacheDir = filepath.Join(filepath.Dir(target.output), ".hiss", "cache")
	}
	if err := os.MkdirAll(cacheDir, 0755); err != nil {
		return fail(err)
	}
	unlock, err := lockBuild(ctx, target.output+".hiss-lock")
	if err != nil {
		return fail(err)
	}
	defer unlock()
	if ctx.Err() != nil {
		return fail(ctx.Err())
	}
	if toolchain != "" {
		current, err := fingerprint(paths, environment)
		if err != nil || current != toolchain {
			return fail(errors.New("toolchain inputs changed before build; retry"))
		}
	}
	source, err := digestFile(target.source)
	if err != nil {
		return fail(err)
	}
	key := digestValues(append([]string{toolchain, target.source, source, target.output, "--emit-executable"}, o.compilerArgs()...)...)
	recordPath := filepath.Join(cacheDir, digestValues(target.output)+".json")
	if toolchain != "" && !o.rebuild && cacheHit(recordPath, key, target.output) {
		return result{err: "FRESH " + target.source + "\n"}
	}
	file, err := os.CreateTemp(filepath.Dir(target.output), ".hiss-build-*")
	if err != nil {
		return fail(err)
	}
	temporary := file.Name()
	if err := file.Close(); err != nil {
		os.Remove(temporary)
		return fail(err)
	}
	defer os.Remove(temporary)
	r := capture(ctx, compiler, append([]string{target.source, "-o", temporary}, o.compilerArgs()...)...)
	r.err = "BUILD " + target.source + "\n" + r.err
	if r.code != 0 {
		return r
	}
	if ctx.Err() != nil {
		return fail(ctx.Err())
	}
	nextSource, err := digestFile(target.source)
	if err != nil || nextSource != source {
		return fail(errors.New("source changed during build; retry"))
	}
	if trackedInputs != "" {
		nextPaths, err := compilerInputs(ctx, compiler, target.source, o.compilerArgs())
		if (err != nil && len(nextPaths) == 0) || strings.Join(nextPaths, "\n") != strings.Join(paths, "\n") {
			return fail(errors.New("build dependencies changed during build; retry"))
		}
		nextToolchain, err := fingerprint(paths, environment)
		if err != nil || nextToolchain != trackedInputs {
			return fail(errors.New("toolchain inputs changed during build; retry"))
		}
	}
	info, err := os.Stat(temporary)
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0100 == 0 {
		return fail(errors.New("compiler did not produce an executable"))
	}
	binary, err := digestFile(temporary)
	if err != nil {
		return fail(err)
	}
	if _, err := buildTargets([]string{target.source}, target.output); err != nil {
		return fail(err)
	}
	if err := protectBuildInputs(target.output, paths); err != nil {
		return fail(err)
	}
	if err := os.Rename(temporary, target.output); err != nil {
		return fail(err)
	}
	if toolchain != "" {
		if err := writeRecord(recordPath, buildRecord{Version: 1, Key: key, Binary: binary}); err != nil {
			r.err += fmt.Sprintf("cache not saved: %v\n", err)
		}
	}
	return r
}

func runBuild(ctx context.Context, o options, files []string, compiler string, stdin io.Reader, stdout, stderr io.Writer) int {
	o = o.budget(len(files))
	targets, err := buildTargets(files, o.output)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 2
	}
	compiler, err = filepath.Abs(compiler)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 2
	}
	environment := os.Environ()
	sort.Strings(environment)
	var tasks []func(context.Context) result
	for _, target := range targets {
		tasks = append(tasks, func(ctx context.Context) result {
			paths, inputErr := compilerInputs(ctx, compiler, target.source, o.compilerArgs())
			var toolchain string
			if inputErr == nil {
				toolchain, inputErr = fingerprint(paths, environment)
			}
			r := buildOne(ctx, o, target, compiler, paths, environment, toolchain)
			if inputErr != nil {
				r.err = fmt.Sprintf("hiss: %v\n", inputErr) + r.err
			}
			return r
		})
	}
	code := 0
	for _, r := range parallel(ctx, o.jobs, tasks) {
		fmt.Fprint(stdout, r.out)
		fmt.Fprint(stderr, r.err)
		if code == 0 && r.code != 0 {
			code = r.code
		}
	}
	if ctx.Err() != nil {
		return 130
	}
	if code != 0 || o.command == "build" {
		return code
	}
	command := exec.CommandContext(ctx, targets[0].output, o.arguments...)
	command.Stdin, command.Stdout, command.Stderr = stdin, stdout, stderr
	err = command.Run()
	if err != nil {
		var exit *exec.ExitError
		if !errors.As(err, &exit) {
			fmt.Fprintln(stderr, err)
		}
	}
	if ctx.Err() != nil {
		return 130
	}
	return status(err)
}
