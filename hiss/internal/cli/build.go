package cli

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"maps"
	"os"
	"os/exec"
	"path/filepath"
	"regexp"
	"runtime"
	"slices"
	"sort"
	"strings"
	"sync"
)

type buildTarget struct {
	source, output string
}

type buildInputs struct {
	Version     int          `json:"version"`
	Files       []string     `json:"files"`
	Cacheable   *bool        `json:"cacheable,omitempty"`
	Incremental bool         `json:"incremental,omitempty"`
	Graph       *moduleGraph `json:"module_graph,omitempty"`
	Entrypoint  *bool        `json:"entrypoint,omitempty"`
}

const cacheVersion = 2

// Store digests only. Raw flags, environment values and input paths can
// contain private information and must not be copied into the cache.
type buildRecord struct {
	Version        int               `json:"version"`
	Source         string            `json:"source"`
	Compiler       string            `json:"compiler"`
	Options        string            `json:"options"`
	Environment    string            `json:"environment"`
	Dependencies   map[string]string `json:"dependencies"`
	LibraryDigests map[string]string `json:"library_digests,omitempty"`
	Graph          string            `json:"graph,omitempty"`
	Binary         string            `json:"binary"`
}

func openInput(path string) (*os.File, os.FileInfo, error) {
	file, err := os.Open(path)
	if err != nil {
		return nil, nil, err
	}
	info, err := file.Stat()
	if err != nil || !info.Mode().IsRegular() {
		file.Close()
		return nil, nil, fmt.Errorf("not a regular build input: %s", path)
	}
	return file, info, nil
}

func digestFile(path string) (string, error) {
	file, _, err := openInput(path)
	if err != nil {
		return "", err
	}
	defer file.Close()
	return hashFile(file)
}

func hashFile(file *os.File) (string, error) {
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
	return targetsIn(files, output, "")
}

func targetsIn(files []string, output, directory string) ([]buildTarget, error) {
	if output != "" && len(files) != 1 {
		return nil, errors.New("-o requires exactly one build source")
	}
	var targets []buildTarget
	seen := make(map[string]bool)
	for _, source := range files {
		path := output
		if path == "" {
			path = strings.TrimSuffix(source, filepath.Ext(source))
			if directory != "" {
				path = filepath.Join(directory, filepath.Base(path))
			}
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

func compilerInputs(ctx context.Context, compiler, source string, arguments []string) (buildInputs, error) {
	r := capture(ctx, compiler, append([]string{"--build-inputs", source}, arguments...)...)
	if r.code != 0 {
		return buildInputs{}, errors.New("compiler cannot report build inputs; building without cache")
	}
	var inputs buildInputs
	if err := json.Unmarshal([]byte(r.out), &inputs); err != nil || inputs.Version != 1 || len(inputs.Files) == 0 {
		return buildInputs{}, errors.New("invalid compiler build inputs; building without cache")
	}
	inputs.Files = append(inputs.Files, compiler)
	seen := make(map[string]bool)
	var paths []string
	for _, path := range inputs.Files {
		if !filepath.IsAbs(path) {
			return buildInputs{}, errors.New("compiler reported a relative build input; building without cache")
		}
		if !seen[path] {
			paths = append(paths, path)
			seen[path] = true
		}
	}
	sort.Strings(paths)
	inputs.Files = paths
	if inputs.Cacheable != nil && !*inputs.Cacheable {
		return inputs, errors.New("native library/script inputs are not fully tracked; building without cache")
	}
	return inputs, nil
}

func entrySources(ctx context.Context, o options, files []string, compiler string) ([]string, error) {
	o = o.budget(len(files))
	absolute, err := filepath.Abs(compiler)
	if err != nil {
		return nil, err
	}
	var digests buildDigests
	host := buildEnvironment()
	var tasks []func(context.Context) result
	entry := make([]bool, len(files))
	for i, file := range files {
		tasks = append(tasks, func(ctx context.Context) result {
			if !o.rebuild && digests.knownEntry(o, file, absolute, host) {
				entry[i] = true
				return result{}
			}
			r := capture(ctx, compiler, append([]string{"--build-inputs", file}, o.compilerArgs()...)...)
			if r.code != 0 {
				return r
			}
			var info buildInputs
			if err := json.Unmarshal([]byte(r.out), &info); err != nil || info.Version != 1 {
				return result{code: 1, err: "invalid module metadata"}
			}
			entry[i] = info.Entrypoint == nil || *info.Entrypoint
			return result{}
		})
	}
	results := parallel(ctx, o.jobs, tasks)
	var entries []string
	for i, r := range results {
		if r.code != 0 {
			return nil, fmt.Errorf("%s: %s", files[i], r.err)
		}
		if entry[i] {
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

// Share the first read across aliases, parallel targets and both sides of
// compilation. A new invocation starts empty, including for --rebuild.
type buildDigests struct {
	files sync.Map // file stamp -> func() (string, error)
}

var libraryName = regexp.MustCompile(`[.](a|so([.][0-9]+)*)$`)

func (d *buildDigests) input(path string, compiler bool, old, current buildRecord) (string, error) {
	file, info, err := openInput(path)
	if err != nil {
		return "", err
	}
	defer file.Close()
	if info.Size() < 128<<10 || (!compiler && !libraryName.MatchString(filepath.Base(path))) {
		return hashFile(file)
	}
	stamp := fileStamp(info)
	if stamp == "" {
		return hashFile(file)
	}
	// Treat persisted entries as hints only for the same input in the
	// last successful record. Never open a path supplied by the cache.
	digest, ok := old.LibraryDigests[stamp]
	if ok && compiler {
		ok = digestValues(path, digest) == old.Compiler
	} else if ok {
		ok = digest == old.Dependencies[digestValues(path)]
	}
	if !ok {
		read, _ := d.files.LoadOrStore(stamp, sync.OnceValues(func() (string, error) {
			return hashFile(file)
		}))
		digest, err = read.(func() (string, error))()
		if err != nil {
			return "", err
		}
	}
	after, err := os.Stat(path)
	if err != nil {
		return "", err
	}
	if fileStamp(after) != stamp {
		return "", fmt.Errorf("build input changed while hashing: %s; retry", path)
	}
	current.LibraryDigests[stamp] = digest
	return digest, nil
}

func (d *buildDigests) fingerprint(old buildRecord, target buildTarget, compiler string, paths, args []string, environment string) (buildRecord, error) {
	source, err := digestFile(target.source)
	if err != nil {
		return buildRecord{}, err
	}
	record := buildRecord{
		Version:        cacheVersion,
		Source:         digestValues(target.source, source),
		Options:        digestValues(append([]string{target.output, "--emit-executable"}, args...)...),
		Environment:    environment,
		Dependencies:   make(map[string]string),
		LibraryDigests: make(map[string]string),
	}
	for _, path := range paths {
		if path == target.source {
			continue
		}
		digest, err := d.input(path, path == compiler, old, record)
		if err != nil {
			return buildRecord{}, err
		}
		if path == compiler {
			record.Compiler = digestValues(path, digest)
		} else {
			record.Dependencies[digestValues(path)] = digest
		}
	}
	return record, nil
}

// Report the first difference in a stable order. Only use paths obtained
// from this compiler invocation, never strings read from a cache record.
func (r buildRecord) changed(old buildRecord, paths []string) string {
	switch {
	case r.Source != old.Source:
		return "source changed"
	case r.Compiler != old.Compiler:
		return "compiler changed"
	case r.Options != old.Options:
		return "compiler options changed"
	case r.Environment != old.Environment:
		return "build environment changed"
	case len(r.Dependencies) != len(old.Dependencies):
		return "dependency list changed"
	}
	for _, path := range paths {
		key := digestValues(path)
		if digest, ok := r.Dependencies[key]; ok && digest != old.Dependencies[key] {
			return fmt.Sprintf("dependency changed: %q", path)
		}
	}
	return ""
}

func readRecord(recordPath string) (buildRecord, string) {
	data, err := os.ReadFile(recordPath)
	if errors.Is(err, os.ErrNotExist) {
		return buildRecord{}, "no cache record"
	}
	if err != nil {
		return buildRecord{}, "unreadable cache record"
	}
	var record buildRecord
	if json.Unmarshal(data, &record) != nil || record.Version == 0 {
		return buildRecord{}, "invalid cache record"
	}
	if record.Version != cacheVersion {
		return buildRecord{}, "cache format changed"
	}
	if record.Dependencies == nil || record.Binary == "" || record.Source == "" || record.Compiler == "" || record.Options == "" || record.Environment == "" {
		return buildRecord{}, "invalid cache record"
	}
	return record, ""
}

func (r buildRecord) cacheMiss(record buildRecord, output string, paths []string) string {
	if reason := r.changed(record, paths); reason != "" {
		return reason
	}
	info, err := os.Stat(output)
	if errors.Is(err, os.ErrNotExist) {
		return "output missing"
	}
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0100 == 0 {
		return "output unavailable or not executable"
	}
	digest, err := digestFile(output)
	if err != nil || digest != record.Binary {
		return "output changed"
	}
	return ""
}

func writeRecord(path string, record buildRecord) error {
	data, err := json.Marshal(record)
	if err != nil {
		return err
	}
	return writeCacheFile(path, data)
}

func writeCacheFile(path string, data []byte) error {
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

func (d *buildDigests) buildOne(ctx context.Context, o options, target buildTarget, compiler, environment string) result {
	var report string
	fail := func(err error) result {
		return result{code: 1, err: report + fmt.Sprintf("%s: %v\n", target.source, err)}
	}
	recordPath := target.recordPath(o)
	cacheDir := filepath.Dir(recordPath)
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
	// Read and validate the graph only after taking the output lock.
	args := o.compilerArgs()
	graphPathname := graphPath(recordPath, target.source, compiler)
	var old buildRecord
	var reason string
	if o.rebuild {
		reason = "forced by --rebuild"
	} else {
		old, reason = readRecord(recordPath)
	}
	inputs, reused := loadGraph(graphPathname, old.Graph, target.source, compiler)
	var record buildRecord
	if reused {
		record, err = d.fingerprint(old, target, compiler, inputs.Files, args, environment)
		// A changed input can add or remove imports. Never compile from
		// a cached graph, even when the only miss is the final executable.
		reused = err == nil && record.cacheMiss(old, target.output, inputs.Files) == ""
	}
	var inputErr error
	if reused {
		record.Graph = old.Graph
	} else {
		inputs, inputErr = compilerInputs(ctx, compiler, target.source, args)
		if inputErr != nil {
			report = fmt.Sprintf("hiss: %v\n", inputErr)
			reason = "incomplete build inputs"
		}
		record, err = d.fingerprint(old, target, compiler, inputs.Files, args, environment)
		if err != nil {
			return fail(err)
		}
		if reason == "" {
			reason = record.cacheMiss(old, target.output, inputs.Files)
		}
		if reason == "" {
			record.Graph = inputs.graphID()
			if old.Graph != "" && record.Graph != old.Graph {
				reason = "module resolution changed"
			}
		}
	}
	paths := inputs.Files
	if err := protectBuildInputs(target.output, paths); err != nil {
		return fail(err)
	}
	if ctx.Err() != nil {
		return fail(ctx.Err())
	}
	if o.explainCache && reused {
		report += fmt.Sprintf("GRAPH %s: hit\n", target.source)
	}
	if o.explainCache {
		if reason == "" {
			report += fmt.Sprintf("CACHE %s: hit (inputs and output match)\n", target.source)
		} else {
			report += fmt.Sprintf("CACHE %s: miss (%s)\n", target.source, reason)
		}
	}
	if reason == "" {
		if !reused {
			saveGraph(graphPathname, inputs)
		}
		// Upgrade older records and remember metadata-only changes once.
		if record.Graph != old.Graph || !maps.Equal(record.LibraryDigests, old.LibraryDigests) {
			record.Binary = old.Binary
			if err := writeRecord(recordPath, record); err != nil {
				report += fmt.Sprintf("cache not saved: %v\n", err)
			}
		}
		return result{err: report + "FRESH " + target.source + "\n"}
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
	compileArgs := append([]string{target.source, "-o", temporary}, args...)
	if o.rebuild && inputs.Incremental {
		compileArgs = append(compileArgs, "--no-incremental")
	}
	r := capture(ctx, compiler, compileArgs...)
	r.err = report + "BUILD " + target.source + "\n" + r.err
	if r.code != 0 {
		return r
	}
	if ctx.Err() != nil {
		return fail(ctx.Err())
	}
	if len(paths) != 0 {
		fresh, err := compilerInputs(ctx, compiler, target.source, args)
		if (err != nil) != (inputErr != nil) || !slices.Equal(fresh.Files, paths) || fresh.graphID() != inputs.graphID() {
			return fail(errors.New("build dependencies changed during build; retry"))
		}
	}
	next, err := d.fingerprint(record, target, compiler, paths, args, environment)
	if err != nil {
		return fail(err)
	}
	if change := next.changed(record, paths); change != "" {
		return fail(fmt.Errorf("%s during build; retry", change))
	}
	if ctx.Err() != nil {
		return fail(ctx.Err())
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
	if inputErr == nil {
		next.Binary = binary
		next.Graph = inputs.graphID()
		saveGraph(graphPathname, inputs)
		if err := writeRecord(recordPath, next); err != nil {
			r.err += fmt.Sprintf("cache not saved: %v\n", err)
		}
	}
	return r
}

func buildEnvironment() string {
	environment := os.Environ()
	sort.Strings(environment)
	return digestValues(append([]string{runtime.GOOS, runtime.GOARCH}, environment...)...)
}

func (target buildTarget) recordPath(o options) string {
	dir := o.cacheDir
	if dir == "" {
		dir = filepath.Join(filepath.Dir(target.output), ".hiss", "cache")
	}
	return filepath.Join(dir, digestValues(target.output)+".json")
}

func runBuild(ctx context.Context, o options, files []string, compiler string, stdin io.Reader, stdout, stderr io.Writer) int {
	o = o.budget(len(files))
	if o.outputDir != "" {
		if err := os.MkdirAll(o.outputDir, 0755); err != nil {
			fmt.Fprintln(stderr, err)
			return 2
		}
	}
	targets, err := targetsIn(files, o.output, o.outputDir)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 2
	}
	compiler, err = filepath.Abs(compiler)
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 2
	}
	if o.manifest != "" {
		for _, target := range targets {
			if err := protectBuildInputs(target.output, []string{o.manifest}); err != nil {
				fmt.Fprintln(stderr, err)
				return 2
			}
		}
	}
	host := buildEnvironment()
	var digests buildDigests
	var tasks []func(context.Context) result
	for _, target := range targets {
		tasks = append(tasks, func(ctx context.Context) result {
			return digests.buildOne(ctx, o, target, compiler, host)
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
