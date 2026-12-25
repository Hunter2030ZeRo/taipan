package cli

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"regexp"
	"strings"
	"time"

	"github.com/BurntSushi/toml"
)

// Pointers distinguish omitted defaults from typos such as jobs = 0.
type profileSettings struct {
	Jobs    *int
	Threads *int
	LTO     *string
	Target  *string
}

type projectFile struct {
	Project struct {
		Name    string
		Entry   string
		Sources []string
	}
	Build struct {
		profileSettings
		OutputDir   string   `toml:"output-dir"`
		CacheDir    string   `toml:"cache-dir"`
		ModulePaths []string `toml:"module-paths"`
	}
	Profile map[string]profileSettings
	Test    struct {
		Timeout *int
	}
	Lint struct {
		Deny  bool `toml:"deny-warnings"`
		Allow []string
	}
}

const defaultEntry = "src/main.tp"

var simpleName = regexp.MustCompile(`^[A-Za-z0-9_][A-Za-z0-9_.-]*$`)

func validProjectName(name string) bool {
	return simpleName.MatchString(name) && !strings.HasSuffix(name, ".tp")
}

func validateRules(rules []string) error {
	for _, code := range rules {
		switch code {
		case "TP1001", "TP1002", "TP1003", "TP1004", "TP1005", "TP1006":
		default:
			return fmt.Errorf("unknown lint rule %q (expected TP1001 to TP1006)", code)
		}
	}
	return nil
}

func (p profileSettings) validate() error {
	switch {
	case p.Jobs != nil && *p.Jobs < 1:
		return errors.New("jobs must be positive")
	case p.Threads != nil && (*p.Threads < 1 || *p.Threads > 256):
		return errors.New("threads must be between 1 and 256")
	case p.LTO != nil && *p.LTO != "off" && *p.LTO != "thin":
		return errors.New("lto must be off or thin")
	case p.Target != nil && !simpleName.MatchString(*p.Target):
		return errors.New("target must be a name from taipanc --list-targets")
	}
	return nil
}

var errNoManifest = errors.New("no Hiss.toml found. Run 'hiss init', specify a source file or use --manifest-path FILE")

func findManifest() (string, error) {
	dir, err := os.Getwd()
	if err != nil {
		return "", err
	}
	for {
		path := filepath.Join(dir, "Hiss.toml")
		if _, err := os.Stat(path); err == nil {
			return path, nil
		} else if !errors.Is(err, os.ErrNotExist) {
			return "", err
		}
		if filepath.Dir(dir) == dir {
			return "", errNoManifest
		}
		dir = filepath.Dir(dir)
	}
}

func (o *options) loadProject() error {
	var err error
	if o.manifest == "" {
		o.manifest, err = findManifest()
	} else {
		o.manifest, err = filepath.Abs(o.manifest)
	}
	if err != nil {
		return err
	}
	var m projectFile
	meta, err := toml.DecodeFile(o.manifest, &m)
	if err != nil {
		return fmt.Errorf("%s: %w", o.manifest, err)
	}
	if unknown := meta.Undecoded(); len(unknown) != 0 {
		return fmt.Errorf("%s: unknown setting %s", o.manifest, unknown[0])
	}
	if err := o.applyProject(m); err != nil {
		return fmt.Errorf("%s: %w", o.manifest, err)
	}
	return nil
}

// A .tp symlink in a discovered directory must not silently cause writes
// outside the project. Explicitly supplied paths keep their usual behavior.
func checkFormatPaths(root string, files []string) error {
	root, err := filepath.EvalSymlinks(root)
	if err != nil {
		return err
	}
	for _, file := range files {
		relative, err := filepath.Rel(root, file)
		if err != nil || !filepath.IsLocal(relative) || filepath.Ext(file) != ".tp" {
			return fmt.Errorf("refusing to format %q: expected a .tp file within %s", file, root)
		}
	}
	return nil
}

func (o *options) applyProject(m projectFile) error {
	root := filepath.Dir(o.manifest)
	if o.profile == "" {
		o.profile = "dev"
	}
	if err := m.Build.validate(); err != nil {
		return fmt.Errorf("[build] %w", err)
	}
	for name, settings := range m.Profile {
		if !simpleName.MatchString(name) {
			return fmt.Errorf("invalid profile name %q", name)
		}
		if err := settings.validate(); err != nil {
			return fmt.Errorf("[profile.%s] %w", name, err)
		}
	}
	selected, ok := m.Profile[o.profile]
	if !ok && o.profile != "dev" {
		return fmt.Errorf("unknown profile %q; define [profile.%s]", o.profile, o.profile)
	}
	for _, s := range []profileSettings{m.Build.profileSettings, selected} {
		if !o.jobsSet && s.Jobs != nil {
			o.jobs = *s.Jobs
		}
		if !o.threadsSet && s.Threads != nil {
			o.threads = *s.Threads
		}
	}
	for _, s := range []profileSettings{selected, m.Build.profileSettings} {
		if o.lto == "" && s.LTO != nil {
			o.lto = *s.LTO
		}
		if o.target == "" && s.Target != nil {
			o.target = *s.Target
		}
	}
	if (o.command == "run" || o.command == "test") && o.target != "" && o.target != "native" {
		return errors.New("run and test require the native target; use build for cross compilation")
	}
	if seconds := m.Test.Timeout; seconds != nil {
		if *seconds < 1 || *seconds > 86400 {
			return errors.New("test.timeout must be between 1 and 86400 seconds")
		}
		if !o.timeoutSet {
			o.timeout = time.Duration(*seconds) * time.Second
		}
	}
	if !o.denySet {
		o.deny = m.Lint.Deny
	}
	if err := validateRules(m.Lint.Allow); err != nil {
		return err
	}
	o.allow = append(o.allow, m.Lint.Allow...)

	entry := m.Project.Entry
	if entry == "" {
		entry = defaultEntry
	}
	if !filepath.IsLocal(entry) || filepath.Ext(entry) != ".tp" {
		return errors.New("project.entry must be a project-relative .tp file")
	}
	name := m.Project.Name
	if name == "" {
		name = strings.TrimSuffix(filepath.Base(entry), ".tp")
	}
	if !validProjectName(name) {
		return fmt.Errorf("invalid project name %q", name)
	}
	roots := m.Project.Sources
	if roots == nil {
		roots = []string{filepath.Dir(entry)}
	}
	if len(roots) == 0 {
		return errors.New("project.sources cannot be empty")
	}
	for i, path := range roots {
		if !filepath.IsLocal(path) {
			return fmt.Errorf("project.sources must be project-relative: %q", path)
		}
		roots[i] = filepath.Join(root, path)
	}
	for _, path := range m.Build.ModulePaths {
		if path == "" {
			return errors.New("empty build.module-paths entry")
		}
		if !filepath.IsAbs(path) {
			path = filepath.Join(root, path)
		}
		o.foreignArgs = append(o.foreignArgs, "--module-path", path)
	}
	for _, dir := range []string{m.Build.OutputDir, m.Build.CacheDir} {
		if dir != "" && !filepath.IsLocal(dir) {
			return fmt.Errorf("project output and cache directories must be project-relative: %q", dir)
		}
	}
	if o.cacheDir == "" && m.Build.CacheDir != "" {
		o.cacheDir = filepath.Join(root, m.Build.CacheDir)
	}
	if o.outputDir == "" && o.output == "" {
		dir := m.Build.OutputDir
		if dir == "" {
			dir = "build"
		}
		o.outputDir = filepath.Join(root, dir, o.profile)
		if o.target != "" && o.target != "native" {
			if !simpleName.MatchString(o.target) {
				return errors.New("invalid target name")
			}
			o.outputDir = filepath.Join(o.outputDir, o.target)
		}
	}
	if len(o.files) == 0 {
		o.projectSources = roots
		o.files = []string{filepath.Join(root, entry)}
		switch o.command {
		case "build", "run", "config":
			if o.output == "" {
				o.output = filepath.Join(o.outputDir, name)
			}
		case "check", "verify", "test", "lint", "fmt":
			o.files = roots
		}
	}
	return nil
}

func (o options) showConfig(stdout, stderr io.Writer) int {
	modulePaths := []string{}
	for i := 0; i < len(o.foreignArgs); i += 2 {
		if o.foreignArgs[i] == "--module-path" {
			modulePaths = append(modulePaths, o.foreignArgs[i+1])
		}
	}
	if o.cacheDir == "" {
		o.cacheDir = filepath.Join(o.outputDir, ".hiss", "cache")
	}
	if o.target == "" {
		o.target = "native"
	}
	if o.lto == "" {
		o.lto = "off"
	}
	encoder := json.NewEncoder(stdout)
	encoder.SetIndent("", "  ")
	err := encoder.Encode(map[string]any{
		"manifest": o.manifest, "profile": o.profile, "entry": o.files[0], "sources": o.projectSources,
		"output": o.output, "cache_dir": o.cacheDir, "module_paths": modulePaths,
		"target": o.target, "jobs": o.jobs, "thread_budget": o.budget(1).threads, "lto": o.lto,
		"test_timeout": int(o.timeout.Seconds()), "deny_warnings": o.deny, "allow": append([]string{}, o.allow...),
	})
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 1
	}
	return 0
}
