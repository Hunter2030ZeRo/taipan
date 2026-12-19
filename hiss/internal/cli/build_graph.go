package cli

import (
	"encoding/json"
	"errors"
	"os"
	"path/filepath"
	"slices"
)

// Only the compiler knows which roots it tried before resolving an import.
// A negative lookup matters just as much as the selected file.
type moduleLookup struct {
	Importer  string `json:"importer"`
	Candidate string `json:"candidate"`
	Resolved  string `json:"resolved"`
}

type moduleGraph struct {
	Version int            `json:"version"`
	Lookups []moduleLookup `json:"lookups"`
}

func (in buildInputs) replayable() bool {
	return in.Version == 1 && in.Cacheable != nil && *in.Cacheable &&
		in.Graph != nil && in.Graph.Version == 1 && in.Graph.Lookups != nil
}

func (in buildInputs) contains(path string) bool {
	_, ok := slices.BinarySearch(in.Files, path)
	return ok
}

func (in buildInputs) matchesLookups() bool {
	for _, lookup := range in.Graph.Lookups {
		if !filepath.IsAbs(lookup.Candidate) || !in.contains(lookup.Importer) {
			return false
		}
		info, err := os.Stat(lookup.Candidate)
		if lookup.Resolved == "" {
			if !errors.Is(err, os.ErrNotExist) && (err != nil || info.Mode().IsRegular()) {
				return false
			}
			continue
		}
		if err != nil || !info.Mode().IsRegular() || !in.contains(lookup.Resolved) {
			return false
		}
		resolved, err := filepath.EvalSymlinks(lookup.Candidate)
		if err != nil || resolved != lookup.Resolved {
			return false
		}
	}
	return true
}

// Paths stay in a private user cache. Never let a project record supply a
// filename to open. The key comes solely from the current invocation.
func graphPath(recordPath, source, compiler string) string {
	root, err := os.UserCacheDir()
	if err != nil || !filepath.IsAbs(root) {
		return ""
	}
	cwd, err := os.Getwd()
	if err != nil {
		return ""
	}
	return filepath.Join(root, "hiss", "graphs-v1", digestValues(cwd, recordPath, source, compiler)+".json")
}

// A change to dynamic loader search order can add a new compiler dependency
// without changing any previously loaded file.
func loaderState() string {
	for _, key := range []string{"LD_LIBRARY_PATH", "LD_PRELOAD", "LD_AUDIT"} {
		if os.Getenv(key) != "" {
			return ""
		}
	}
	var values []string
	for _, path := range []string{"/etc/ld.so.cache", "/etc/ld.so.preload"} {
		info, err := os.Stat(path)
		if errors.Is(err, os.ErrNotExist) {
			values = append(values, "missing")
			continue
		}
		if err != nil {
			return ""
		}
		stamp := fileStamp(info)
		if stamp == "" {
			return ""
		}
		values = append(values, stamp)
	}
	return digestValues(values...)
}

func (inputs buildInputs) graphID() string {
	if !inputs.replayable() {
		return ""
	}
	data, err := json.Marshal(inputs)
	if err != nil {
		return ""
	}
	return digestValues(string(data))
}

// A missing or unwritable user cache only costs a discovery pass.
func saveGraph(path string, inputs buildInputs) {
	if path == "" || !inputs.replayable() {
		return
	}
	if os.MkdirAll(filepath.Dir(path), 0700) != nil || !privateGraphDir(filepath.Dir(path)) {
		return
	}
	state := loaderState()
	if state == "" {
		return
	}
	data, err := json.Marshal(graphFile{Loader: state, Inputs: inputs})
	if err == nil {
		_ = writeCacheFile(path, data)
	}
}

type graphFile struct {
	Loader string      `json:"loader"`
	Inputs buildInputs `json:"inputs"`
}

func loadGraph(path, digest, source, compiler string) (buildInputs, bool) {
	var inputs buildInputs
	if path == "" || digest == "" || !privateGraphDir(filepath.Dir(path)) {
		return inputs, false
	}
	info, err := os.Lstat(path)
	if err != nil || !info.Mode().IsRegular() || info.Mode().Perm()&0077 != 0 {
		return inputs, false
	}
	data, err := os.ReadFile(path)
	var cached graphFile
	if err != nil || json.Unmarshal(data, &cached) != nil || cached.Loader == "" || cached.Loader != loaderState() {
		return buildInputs{}, false
	}
	inputs = cached.Inputs
	if inputs.graphID() != digest || !inputs.contains(source) || !inputs.contains(compiler) {
		return buildInputs{}, false
	}
	for _, p := range inputs.Files {
		if !filepath.IsAbs(p) {
			return buildInputs{}, false
		}
		info, err := os.Stat(p)
		if err != nil || !info.Mode().IsRegular() {
			return buildInputs{}, false
		}
	}
	return inputs, inputs.matchesLookups()
}

// Directory discovery may reuse a positive entry-point classification only.
// buildOne still validates the complete graph under the output lock.
func (d *buildDigests) knownEntry(o options, source, compiler, host string) bool {
	targets, err := targetsIn([]string{source}, o.output, o.outputDir)
	if err != nil {
		return false
	}
	target := targets[0]
	path := target.recordPath(o)
	old, reason := readRecord(path)
	if reason != "" || old.Environment != host {
		return false
	}
	inputs, ok := loadGraph(graphPath(path, source, compiler), old.Graph, source, compiler)
	if !ok || inputs.Entrypoint == nil || !*inputs.Entrypoint {
		return false
	}
	current, err := d.fingerprint(old, target, compiler, inputs.Files, o.compilerArgs(), host)
	return err == nil && current.changed(old, inputs.Files) == ""
}
