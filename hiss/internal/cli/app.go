package cli

import (
	"bytes"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"io/fs"
	"os"
	"os/exec"
	"path/filepath"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"sync"
	"time"
)

const help = `usage: hiss new PATH [--name NAME]
       hiss lsp [--stdio] [--server PATH] [--manifest-path FILE] [--module-path DIR]...
       hiss init [PATH] [--name NAME] [--entry FILE]
       hiss <build|run|check|verify|explain|test|fmt|lint|config> [options] [source.tp ...]

  lsp                      start taipan-fang over stdio (HISS_FANG overrides discovery)
  new                      create a runnable project in a new directory
  init                     initialize an existing directory (default: current)

With no sources, look for Hiss.toml here or in a parent directory.
Directories expand to .tp files for build, check, verify, explain, test, fmt and lint.
  config                   show resolved project settings as JSON
  --manifest-path FILE     use this project file, also with explicit sources
  --profile NAME           select a project build profile (default: dev)
  --output-dir DIR         build/run: place executables in DIR
  --summary                explain: summarize decisions and source locations
  verify                   check selected contracts statically with Z3
  --function NAME          explain/verify/test: select a function by name
  --property               test: run only @property functions
  --cases N                test: generated inputs per property (default: 100)
  --seed N                 test: reproduce a generated sequence with this uint64 seed
  --replay JSON            test: run one input array for --function NAME
  --json                   explain/verify: emit structured reports
  -o, --output PATH        build/run output (default: source without extension)
  -j, --jobs N             maximum parallel jobs (default: at most 4)
  --cache-dir PATH        build/run cache directory (default: .hiss/cache beside output)
  --explain-cache         build/run: explain cache hits and rebuilds on stderr
  --rebuild               build/run: rebuild even when inputs are unchanged
  --threads N|auto        total compiler thread budget (default: auto, at most 8)
  --lto thin|off          enable ThinLTO for build/run/test (default: off)
  --time-report           print compiler stage timings and selected parallelism
  --compiler PATH          taipanc path; also HISS_TAIPANC
  --module-path DIR        additional Taipan source module search root
  --target NAME            build/check/explain for a target from taipanc --list-targets
  --tools PATH             taipan-tools path; also HISS_FRONTEND_TOOLS
  -I DIR -D NAME=VALUE      foreign header search paths and definitions
  -L DIR -l NAME            native library search paths and libraries
  --link-object FILE        native object/archive to link
  --check                  fmt: report changes without writing files
  --deny-warnings          lint: warnings fail the command
  --no-deny-warnings       lint: override project warning policy
  --allow CODE             lint: suppress one rule (repeatable)
  --timeout SECONDS        test: per-case timeout, including compilation (default: 30)
  --                       run: arguments passed to the program
`

type options struct {
	property                         propertyOptions
	command, output, compiler, tools string
	manifest, profile, outputDir     string
	summary, json                    bool
	function                         string
	allow                            []string
	jobsSet, timeoutSet, denySet     bool
	cacheDir                         string
	explainCache                     bool
	target                           string
	files, arguments                 []string
	projectSources                   []string
	foreignArgs                      []string
	jobs, threads                    int
	lto                              string
	timeReport, threadsSet           bool
	timeout                          time.Duration
	check, deny, rebuild             bool
}

type result struct {
	code     int
	out, err string
	warning  bool
}

func parse(args []string) (options, error) {
	o := options{jobs: min(runtime.GOMAXPROCS(0), 4), timeout: 30 * time.Second}
	if len(args) == 0 {
		return o, errors.New("expected command")
	}
	o.command = args[0]
	switch o.command {
	case "build", "run", "check", "verify", "explain", "test", "fmt", "lint", "config":
	default:
		return o, fmt.Errorf("unknown command: %s", o.command)
	}
	args = append([]string(nil), args...)
	for i := 1; i < len(args); i++ {
		argument := args[i]
		if key, value, ok := strings.Cut(argument, "="); ok && (key == "--threads" || key == "--lto" || key == "--target" || key == "--seed" || key == "--cases" || key == "--replay") {
			argument = key
			args = append(args[:i+1], append([]string{value}, args[i+1:]...)...)
		}
		switch argument {
		case "--":
			if o.command != "run" {
				return o, errors.New("program arguments require run")
			}
			o.arguments = args[i+1:]
			i = len(args)
		case "--check":
			o.check = true
		case "--deny-warnings", "--no-deny-warnings":
			o.deny, o.denySet = argument == "--deny-warnings", true
		case "--property":
			if o.command != "test" {
				return o, errors.New("--property requires test")
			}
			o.property.only = true
		case "--seed", "--cases", "--replay":
			if o.command != "test" || i+1 == len(args) || args[i+1] == "" {
				return o, fmt.Errorf("%s requires test and a value", argument)
			}
			i++
			if err := o.property.option(argument, args[i]); err != nil {
				return o, err
			}
		case "--summary":
			o.summary = true
		case "--json":
			o.json = true
		case "--function", "--allow", "--manifest-path", "--profile", "--output-dir":
			if i+1 == len(args) || args[i+1] == "" || strings.HasPrefix(args[i+1], "-") {
				return o, fmt.Errorf("missing value for %s", argument)
			}
			i++
			switch argument {
			case "--manifest-path":
				o.manifest = args[i]
			case "--profile":
				o.profile = args[i]
			case "--output-dir":
				o.outputDir = args[i]
			case "--function":
				o.function = args[i]
			case "--allow":
				o.allow = append(o.allow, args[i])
			}
		case "--rebuild":
			o.rebuild = true
		case "--explain-cache":
			if o.command != "build" && o.command != "run" {
				return o, errors.New("--explain-cache requires build or run")
			}
			o.explainCache = true
		case "--time-report":
			o.timeReport = true
		case "--target":
			if o.command != "build" && o.command != "check" && o.command != "explain" {
				return o, errors.New("--target requires build, check or explain")
			}
			if i+1 == len(args) || args[i+1] == "" || strings.HasPrefix(args[i+1], "-") {
				return o, errors.New("--target requires a name from taipanc --list-targets")
			}
			i++
			o.target = args[i]
		case "--threads", "--lto":
			if argument == "--threads" {
				o.threadsSet = true
			}
			if i+1 == len(args) {
				return o, fmt.Errorf("missing value for %s", argument)
			}
			i++
			if argument == "--lto" {
				if args[i] != "thin" && args[i] != "off" {
					return o, errors.New("--lto requires thin or off")
				}
				o.lto = args[i]
			} else if args[i] != "auto" {
				n, err := strconv.Atoi(args[i])
				if err != nil || n < 1 || n > 256 {
					return o, errors.New("--threads requires auto or an integer from 1 to 256")
				}
				o.threads = n
			} else {
				o.threads = 0
			}
		case "-I", "-D", "-L", "-l", "--link-object", "--module-path":
			if i+1 == len(args) || args[i+1] == "" {
				return o, fmt.Errorf("missing value for %s", argument)
			}
			i++
			o.foreignArgs = append(o.foreignArgs, argument, args[i])
		case "-o", "--output", "--compiler", "--tools", "--cache-dir", "-j", "--jobs", "--timeout":
			if i+1 == len(args) || args[i+1] == "" {
				return o, fmt.Errorf("missing value for %s", argument)
			}
			i++
			switch argument {
			case "-o", "--output":
				o.output = args[i]
			case "--compiler":
				o.compiler = args[i]
			case "--tools":
				o.tools = args[i]
			case "--cache-dir":
				o.cacheDir = args[i]
			default:
				n, err := strconv.Atoi(args[i])
				if err != nil || n < 1 {
					return o, fmt.Errorf("%s requires a positive integer", argument)
				}
				if argument == "--timeout" {
					if o.command != "test" {
						return o, errors.New("--timeout requires test")
					}
					if n > 86400 {
						return o, errors.New("test timeout must be at most 86400 seconds")
					}
					o.timeout = time.Duration(n) * time.Second
					o.timeoutSet = true
				} else {
					o.jobs = n
					o.jobsSet = true
				}
			}
		default:
			if len(argument) > 2 && (strings.HasPrefix(argument, "-I") || strings.HasPrefix(argument, "-D") || strings.HasPrefix(argument, "-L") || strings.HasPrefix(argument, "-l")) {
				o.foreignArgs = append(o.foreignArgs, argument[:2], argument[2:])
				continue
			}
			if strings.HasPrefix(argument, "-") {
				return o, fmt.Errorf("unknown option: %s", argument)
			}
			o.files = append(o.files, argument)
		}
	}
	if o.command == "config" && len(o.files) != 0 {
		return o, errors.New("config takes no source files; use --manifest-path FILE")
	}
	if o.command != "explain" && (o.summary || (o.json && o.command != "verify")) {
		return o, errors.New("--summary requires explain; --json requires explain or verify")
	}
	if o.function != "" && o.command != "explain" && o.command != "verify" && o.command != "test" {
		return o, errors.New("--function requires explain, verify or test")
	}
	if o.property.replay != "" {
		if o.function == "" || o.property.seed != nil || o.property.cases != 0 {
			return o, errors.New("--replay requires --function and cannot be combined with --seed or --cases")
		}
		o.property.only = true
	}
	if o.summary && o.json {
		return o, errors.New("choose either --summary or --json")
	}
	if o.output != "" && o.outputDir != "" {
		return o, errors.New("choose either -o or --output-dir")
	}
	if (o.output != "" || o.outputDir != "") && o.command != "build" && o.command != "run" {
		return o, errors.New("output requires build or run")
	}
	if o.check && o.command != "fmt" {
		return o, errors.New("--check requires fmt")
	}
	if (o.denySet || len(o.allow) != 0) && o.command != "lint" {
		return o, errors.New("warning policy options require lint")
	}
	if (o.rebuild || o.cacheDir != "") && o.command != "build" && o.command != "run" {
		return o, errors.New("--rebuild and --cache-dir require build or run")
	}
	if (o.threadsSet || o.lto != "" || o.timeReport) && (o.command == "fmt" || o.command == "lint") {
		return o, errors.New("compiler options require build, run, check, explain or test")
	}
	if len(o.files) == 0 || o.manifest != "" || o.profile != "" {
		if err := o.loadProject(); err != nil {
			return o, err
		}
	}
	return o, validateRules(o.allow)
}

func (o options) compilerArgs() []string {
	args := append([]string{}, o.foreignArgs...)
	if o.target != "" {
		args = append(args, "--target", o.target)
	}
	if o.threads > 0 {
		args = append(args, "--threads", strconv.Itoa(o.threads))
	}
	if o.lto != "" {
		args = append(args, "--lto", o.lto)
	}
	if o.timeReport {
		args = append(args, "--time-report")
	}
	return args
}

// The same finite budget covers process-level jobs and threads inside each
// compiler. Tiny compilation units can use fewer threads than their share.
func (o options) budget(tasks int) options {
	budget := o.threads
	if budget == 0 {
		budget = min(runtime.GOMAXPROCS(0), 8)
	}
	o.jobs = max(1, min(o.jobs, max(1, tasks), budget))
	o.threads = max(1, budget/o.jobs)
	return o
}

func (o options) frontendArgs() []string {
	var args []string
	for i := 0; i < len(o.foreignArgs); i += 2 {
		if o.foreignArgs[i] == "-I" || o.foreignArgs[i] == "-D" || o.foreignArgs[i] == "--module-path" {
			args = append(args, o.foreignArgs[i:i+2]...)
		}
	}
	return args
}

func sources(paths []string, single bool) ([]string, error) {
	seen := make(map[string]bool)
	var files []string
	add := func(path string) error {
		absolute, err := filepath.Abs(path)
		if err != nil {
			return err
		}
		absolute, err = filepath.EvalSymlinks(absolute)
		if err != nil {
			return err
		}
		info, err := os.Stat(absolute)
		if err != nil {
			return err
		}
		if !info.Mode().IsRegular() {
			return fmt.Errorf("not a source file: %s", path)
		}
		if !seen[absolute] {
			files = append(files, absolute)
			seen[absolute] = true
		}
		return nil
	}
	for _, path := range paths {
		info, err := os.Stat(path)
		if err != nil {
			return nil, err
		}
		if !info.IsDir() {
			if err := add(path); err != nil {
				return nil, err
			}
			continue
		}
		if single {
			return nil, errors.New("build/run require one source file")
		}
		if err := filepath.WalkDir(path, func(name string, entry fs.DirEntry, err error) error {
			if err != nil {
				return err
			}
			if entry.IsDir() {
				if name != path && (strings.HasPrefix(entry.Name(), ".") || entry.Name() == "node_modules" || entry.Name() == "build") {
					return filepath.SkipDir
				}
				return nil
			}
			if filepath.Ext(name) == ".tp" {
				return add(name)
			}
			return nil
		}); err != nil {
			return nil, err
		}
	}
	sort.Strings(files)
	if len(files) == 0 {
		return nil, errors.New("no .tp source files found")
	}
	if single && (len(paths) != 1 || len(files) != 1) {
		return nil, errors.New("build/run require one source file")
	}
	return files, nil
}

func tool(explicit, environment, name, directory string) (string, error) {
	if explicit == "" {
		explicit = os.Getenv(environment)
	}
	if explicit != "" {
		return exec.LookPath(explicit)
	}
	if executable, err := os.Executable(); err == nil {
		if resolved, err := filepath.EvalSymlinks(executable); err == nil {
			executable = resolved
		}
		base := filepath.Dir(executable)
		for _, candidate := range []string{filepath.Join(base, name), filepath.Join(base, "..", directory, name)} {
			if found, err := exec.LookPath(candidate); err == nil {
				return found, nil
			}
		}
	}
	if found, err := exec.LookPath(name); err == nil {
		return found, nil
	}
	return "", fmt.Errorf("cannot find %s; set %s or pass its tool path option", name, environment)
}

func status(err error) int {
	if err == nil {
		return 0
	}
	var exit *exec.ExitError
	if errors.As(err, &exit) && exit.ExitCode() > 0 {
		return exit.ExitCode()
	}
	return 1
}

func capture(ctx context.Context, executable string, arguments ...string) result {
	command := exec.CommandContext(ctx, executable, arguments...)
	var out, stderr bytes.Buffer
	command.Stdout, command.Stderr = &out, &stderr
	command.WaitDelay = 2 * time.Second
	err := command.Run()
	if err != nil && stderr.Len() == 0 {
		fmt.Fprintln(&stderr, err)
	}
	return result{code: status(err), out: out.String(), err: stderr.String()}
}

func parallel(ctx context.Context, limit int, tasks []func(context.Context) result) []result {
	results := make([]result, len(tasks))
	queue := make(chan int, len(tasks))
	for i := range tasks {
		queue <- i
	}
	close(queue)
	var workers sync.WaitGroup
	for i := 0; i < min(limit, len(tasks)); i++ {
		workers.Add(1)
		go func() {
			defer workers.Done()
			for index := range queue {
				if ctx.Err() != nil {
					results[index] = result{code: 130, err: "operation cancelled\n"}
					continue
				}
				results[index] = tasks[index](ctx)
			}
		}()
	}
	workers.Wait()
	return results
}

func replaceSource(path string, original, formatted []byte, mode fs.FileMode) error {
	current, err := os.ReadFile(path)
	if err != nil {
		return err
	}
	if !bytes.Equal(current, original) {
		return fmt.Errorf("source changed during formatting: %s", path)
	}
	file, err := os.CreateTemp(filepath.Dir(path), ".hiss-fmt-*")
	if err != nil {
		return err
	}
	defer os.Remove(file.Name())
	defer file.Close()
	if err := file.Chmod(mode.Perm()); err != nil {
		return err
	}
	if _, err := file.Write(formatted); err != nil {
		return err
	}
	if err := file.Sync(); err != nil {
		return err
	}
	if err := file.Close(); err != nil {
		return err
	}
	return os.Rename(file.Name(), path)
}

func formatDiff(path string, original, formatted []byte) string {
	lines := func(text []byte) []string {
		parts := strings.SplitAfter(string(text), "\n")
		if parts[len(parts)-1] == "" {
			parts = parts[:len(parts)-1]
		}
		return parts
	}
	old, next := lines(original), lines(formatted)
	prefix, suffix := 0, 0
	for prefix < min(len(old), len(next)) && old[prefix] == next[prefix] {
		prefix++
	}
	for suffix < min(len(old), len(next))-prefix && old[len(old)-suffix-1] == next[len(next)-suffix-1] {
		suffix++
	}
	begin := max(0, prefix-3)
	oldEnd, nextEnd := min(len(old), len(old)-suffix+3), min(len(next), len(next)-suffix+3)
	var out strings.Builder
	fmt.Fprintf(&out, "--- %s\n+++ %s (formatted)\n@@ -%d,%d +%d,%d @@\n", path, path, begin+1, oldEnd-begin, begin+1, nextEnd-begin)
	write := func(marker byte, line string) {
		out.WriteByte(marker)
		out.WriteString(line)
		if !strings.HasSuffix(line, "\n") {
			out.WriteString("\n\\ No newline at end of file\n")
		}
	}
	for _, line := range old[begin:prefix] {
		write(' ', line)
	}
	for _, line := range old[prefix : len(old)-suffix] {
		write('-', line)
	}
	for _, line := range next[prefix : len(next)-suffix] {
		write('+', line)
	}
	for _, line := range old[len(old)-suffix : oldEnd] {
		write(' ', line)
	}
	return out.String()
}

func Run(ctx context.Context, args []string, stdin io.Reader, stdout, stderr io.Writer) int {
	if len(args) == 1 && (args[0] == "--help" || args[0] == "help") {
		fmt.Fprint(stdout, help)
		return 0
	}
	if len(args) == 1 && args[0] == "--version" {
		fmt.Fprintln(stdout, "hiss 0.1.0")
		return 0
	}
	if len(args) > 0 && args[0] == "lsp" {
		return runLSP(ctx, args[1:], stdin, stdout, stderr)
	}
	if len(args) > 0 && (args[0] == "new" || args[0] == "init") {
		return createProject(args, stdout, stderr)
	}
	o, err := parse(args)
	if err != nil {
		fmt.Fprintf(stderr, "hiss: %v\nRun 'hiss --help' for usage.\n", err)
		return 2
	}
	if o.command == "config" {
		return o.showConfig(stdout, stderr)
	}
	files, err := sources(o.files, o.command == "run")
	if err == nil && o.command == "fmt" && o.projectSources != nil {
		err = checkFormatPaths(filepath.Dir(o.manifest), files)
	}
	if err != nil {
		fmt.Fprintf(stderr, "hiss: %v\n", err)
		return 2
	}
	directoryBuild := false
	for _, path := range o.files {
		if info, err := os.Stat(path); err == nil && info.IsDir() {
			root, err := filepath.Abs(path)
			if err != nil {
				fmt.Fprintln(stderr, err)
				return 2
			}
			o.foreignArgs = append(o.foreignArgs, "--module-path", root)
			directoryBuild = o.command == "build" || directoryBuild
		}
	}
	var compiler, frontend string
	if o.command == "build" || o.command == "run" || o.command == "check" || o.command == "verify" || o.command == "explain" || o.command == "test" {
		compiler, err = tool(o.compiler, "HISS_TAIPANC", "taipanc", "compiler")
		if err != nil {
			fmt.Fprintf(stderr, "hiss: %v\n", err)
			return 2
		}
	}
	if o.command == "fmt" || o.command == "lint" || o.command == "test" {
		frontend, err = tool(o.tools, "HISS_FRONTEND_TOOLS", "taipan-tools", "frontend")
		if err != nil {
			fmt.Fprintf(stderr, "hiss: %v\n", err)
			return 2
		}
	}
	if o.command == "build" || o.command == "run" {
		if directoryBuild {
			files, err = entrySources(ctx, o, files, compiler)
			if err != nil {
				fmt.Fprintln(stderr, err)
				return 1
			}
		}
		return runBuild(ctx, o, files, compiler, stdin, stdout, stderr)
	}
	if o.command == "test" {
		return runTests(ctx, o, files, compiler, frontend, stdout, stderr)
	}
	if o.command == "check" || o.command == "verify" || o.command == "explain" {
		o = o.budget(len(files))
	}
	if o.command == "explain" && (o.summary || o.json || o.function != "") {
		return explain(ctx, o, files, compiler, stdout, stderr)
	}
	var tasks []func(context.Context) result
	for _, file := range files {
		tasks = append(tasks, func(ctx context.Context) result {
			switch o.command {
			case "verify":
				flag := "--verify"
				if o.json {
					flag = "--verify-json"
				}
				if o.function != "" {
					flag += "=" + o.function
				}
				r := capture(ctx, compiler, append([]string{flag, file}, o.compilerArgs()...)...)
				// Exit 3 means this module had no selected contract.
				if r.code == 3 {
					return result{}
				}
				if !o.json && len(files) > 1 && r.out != "" {
					r.out = file + ":\n" + r.out
				}
				return r
			case "check":
				return capture(ctx, compiler, append([]string{"--check", file}, o.compilerArgs()...)...)
			case "explain":
				r := capture(ctx, compiler, append([]string{"--explain-memory", file}, o.compilerArgs()...)...)
				if len(files) > 1 && r.out != "" {
					r.out = file + ":\n" + r.out
				}
				return r
			case "lint":
				args := append([]string{"lint", file}, o.frontendArgs()...)
				for _, code := range o.allow {
					args = append(args, "--allow", code)
				}
				r := capture(ctx, frontend, args...)
				r.warning = strings.Contains(r.err, ": warning[")
				if r.warning && o.deny && r.code == 0 {
					r.code = 1
				}
				return r
			case "fmt":
				original, err := os.ReadFile(file)
				if err != nil {
					return result{code: 1, err: err.Error() + "\n"}
				}
				info, err := os.Stat(file)
				if err != nil {
					return result{code: 1, err: err.Error() + "\n"}
				}
				r := capture(ctx, frontend, "fmt", file)
				if r.code != 0 {
					return r
				}
				formatted := []byte(r.out)
				r.out = ""
				if bytes.Equal(original, formatted) {
					return r
				}
				if o.check {
					r.code = 1
					r.out = "needs formatting: " + file + "\n" + formatDiff(file, original, formatted)
					return r
				}
				if err := replaceSource(file, original, formatted, info.Mode()); err != nil {
					return result{code: 1, err: err.Error() + "\n"}
				}
				r.out = "formatted: " + file + "\n"
				return r
			default:
				return result{code: 2, err: "unsupported command\n"}
			}
		})
	}
	code := 0
	reported := false
	var reports []json.RawMessage
	for _, r := range parallel(ctx, o.jobs, tasks) {
		if o.command == "verify" && o.json && r.out != "" {
			if !json.Valid([]byte(r.out)) {
				fmt.Fprintln(stderr, "hiss: invalid verification report")
				code = 1
			} else {
				reports = append(reports, json.RawMessage(r.out))
			}
		} else {
			fmt.Fprint(stdout, r.out)
		}
		reported = reported || r.out != ""
		fmt.Fprint(stderr, r.err)
		if code == 0 && r.code != 0 {
			code = r.code
		}
	}
	if ctx.Err() != nil {
		return 130
	}
	if len(reports) > 0 {
		if err := json.NewEncoder(stdout).Encode(reports); err != nil {
			fmt.Fprintln(stderr, err)
			return 1
		}
	}
	if o.command == "verify" && code == 0 && !reported {
		fmt.Fprintln(stderr, "no matching contracts found")
		return 1
	}
	return code
}

type testCase struct {
	Parameters []propertyParameter `json:"parameters"`
	Name       string              `json:"name"`
	Offset     int                 `json:"offset"`
}
type testList struct {
	Version int        `json:"version"`
	Tests   []testCase `json:"tests"`
}

func runTests(ctx context.Context, o options, files []string, compiler, frontend string, stdout, stderr io.Writer) int {
	var discovery []func(context.Context) result
	for _, file := range files {
		discovery = append(discovery, func(ctx context.Context) result {
			return capture(ctx, frontend, append([]string{"tests", file}, o.frontendArgs()...)...)
		})
	}
	lists := parallel(ctx, o.budget(len(files)).jobs, discovery)
	temporary, err := os.MkdirTemp("", "hiss-tests-*")
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 1
	}
	defer os.RemoveAll(temporary)
	var tasks []func(context.Context) result
	for i, r := range lists {
		if r.code != 0 {
			fmt.Fprint(stderr, r.err)
			return r.code
		}
		var list testList
		if err := json.Unmarshal([]byte(r.out), &list); err != nil || list.Version != 1 {
			fmt.Fprintf(stderr, "invalid test discovery response for %s\n", files[i])
			return 1
		}
		for _, entry := range list.Tests {
			property := len(entry.Parameters) > 0
			if (o.property.only && !property) || (o.function != "" && o.function != entry.Name) {
				continue
			}
			file, entry, output := files[i], entry, filepath.Join(temporary, strconv.Itoa(len(tasks)))
			tasks = append(tasks, func(ctx context.Context) result {
				ctx, cancel := context.WithTimeout(ctx, o.timeout)
				defer cancel()
				r := capture(ctx, compiler, append([]string{file, "--test", entry.Name, "-o", output}, o.compilerArgs()...)...)
				if r.code == 0 {
					if property {
						r = runProperty(ctx, o.property, file, entry, output)
					} else {
						r = capture(ctx, output)
					}
				}
				label := "PASS"
				if r.code != 0 {
					label = "FAIL"
				}
				if ctx.Err() != nil {
					r.code = 1
					r.err += "test cancelled or timed out\n"
					label = "FAIL"
				}
				r.out = fmt.Sprintf("%s %s::%s\n%s", label, file, entry.Name, r.out)
				if r.err != "" {
					r.err = fmt.Sprintf("%s::%s:\n%s", file, entry.Name, r.err)
				}
				return r
			})
		}
	}
	if o.property.replay != "" && len(tasks) != 1 {
		fmt.Fprintln(stderr, "replay requires exactly one matching @property; select a source file")
		return 2
	}
	if len(tasks) == 0 {
		if o.property.only {
			fmt.Fprintln(stderr, "no matching @property functions found")
		} else {
			fmt.Fprintln(stderr, "no @test functions or properties found")
		}
		return 1
	}
	o = o.budget(len(tasks))
	failed := 0
	for _, r := range parallel(ctx, o.jobs, tasks) {
		fmt.Fprint(stdout, r.out)
		fmt.Fprint(stderr, r.err)
		if r.code != 0 {
			failed++
		}
	}
	fmt.Fprintf(stdout, "%d passed; %d failed\n", len(tasks)-failed, failed)
	if ctx.Err() != nil {
		return 130
	}
	if failed != 0 {
		return 1
	}
	return 0
}
