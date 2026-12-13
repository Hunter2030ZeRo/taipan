package cli

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"strings"
)

// Keep the compiler's objects intact for JSON consumers. The human summary
// only needs the subset of version 1 fields below.
type memoryReport struct {
	Version     int               `json:"version"`
	Engine      string            `json:"engine"`
	Source      string            `json:"source"`
	LeanChecked bool              `json:"lean_checked_initialization_rules"`
	Functions   []json.RawMessage `json:"functions"`
}

type sourcePoint struct {
	Path         string
	Line, Column int
}

type memoryFunction struct {
	Name        string
	Location    sourcePoint
	Foreign     bool
	MayAllocate bool `json:"may_allocate"`
	MaySpawn    bool `json:"may_spawn"`
	MaySuspend  bool `json:"may_suspend"`
	Cleanups    int  `json:"cleanup_points"`
	Writes      int  `json:"writes_checked"`
	Releases    struct {
		Status                   string
		Direct, Skipped, Guarded int
	}
	Bindings []struct {
		ID                  int
		Name, Type, Storage string
		Mutable             bool
		Group               int `json:"initial_group"`
		Aliases             []int
		Location            sourcePoint
	}
	Decisions []struct {
		Kind, Bounds string
		Location     sourcePoint
	}
	Dependencies []struct {
		Kind            string
		Parameter       int
		Fields          []int
		ParameterFields []int `json:"parameter_fields"`
	}
}

func (f memoryFunction) writeSummary(out io.Writer) {
	fmt.Fprintf(out, "\n%s  %s:%d:%d\n", f.Name, f.Location.Path, f.Location.Line, f.Location.Column)
	if f.Foreign {
		if f.MayAllocate {
			fmt.Fprintln(out, "  Foreign call. Allocation and ownership depend on its external contract.")
		} else {
			fmt.Fprintln(out, "  Foreign call. Allocation relies on the trusted @no_alloc declaration.")
		}
		return
	}
	effects := []string{"no heap allocation inferred"}
	if f.MayAllocate {
		effects[0] = "may allocate"
	}
	if f.MaySpawn {
		effects = append(effects, "may start tasks")
	}
	if f.MaySuspend {
		effects = append(effects, "may suspend")
	}
	fmt.Fprintf(out, "  %s. RAII cleanup points: %d. Managed writes checked: %d.\n",
		strings.Join(effects, ", "), f.Cleanups, f.Writes)
	name := func(id int) string {
		if id >= 0 && id < len(f.Bindings) && f.Bindings[id].Name != "" {
			return f.Bindings[id].Name
		}
		return fmt.Sprintf("#%d", id)
	}
	for _, binding := range f.Bindings {
		if binding.Name == "" {
			continue
		}
		access := "immutable"
		if binding.Mutable {
			access = "mutable"
		}
		fmt.Fprintf(out, "  L%d  %s: %s (%s, %s)", binding.Location.Line, binding.Name, binding.Type, access, binding.Storage)
		if binding.Group != binding.ID && len(binding.Aliases) == 0 &&
			binding.Group < len(f.Bindings) && binding.Group >= 0 && f.Bindings[binding.Group].Name != "" {
			fmt.Fprintf(out, "  initial value shared with %s", name(binding.Group))
		}
		if len(binding.Aliases) > 0 {
			var names []string
			for _, id := range binding.Aliases {
				names = append(names, name(id))
			}
			fmt.Fprintf(out, "  read reference to the value from %s", strings.Join(names, ", "))
		}
		fmt.Fprintln(out)
	}
	for _, dep := range f.Dependencies {
		if dep.Kind == "slice" {
			fmt.Fprintf(out, "  Returned slice borrows %s. The backing storage must outlive the view.\n", name(dep.Parameter))
		} else {
			fmt.Fprintf(out, "  %s%s may share storage with %s%s.\n", dep.Kind, fieldPath(dep.Fields),
				name(dep.Parameter), fieldPath(dep.ParameterFields))
		}
	}
	for _, d := range f.Decisions {
		var message string
		switch d.Kind {
		case "buffer_read", "buffer_write":
			message = "Buffer." + strings.TrimPrefix(d.Kind, "buffer_")
			switch d.Bounds {
			case "proven":
				message += " bounds proven at compile time"
			case "runtime":
				message += " needs a runtime bounds check"
			default:
				message += " bounds unknown"
			}
		case "possible_automatic_join":
			message = "Task may block at scope exit. Call .join() to choose when to wait."
		case "explicit_join":
			message = "Task.join() releases the task's captures"
		case "shared_lock":
			message = "shared read lock, unlock checked on every exit"
		case "exclusive_lock":
			message = "exclusive write lock, unlock checked on every exit"
		default:
			message = d.Kind
		}
		fmt.Fprintf(out, "  L%d:%d  %s\n", d.Location.Line, d.Location.Column, message)
	}
	switch r := f.Releases; r.Status {
	case "certified":
		fmt.Fprintf(out, "  Certified release plan: %d direct, %d skipped, %d guarded sites.\n", r.Direct, r.Skipped, r.Guarded)
	case "guarded":
		fmt.Fprintln(out, "  No physical lifetime certificate. Guarded RAII checks for remaining aliases before release.")
	}
}

func fieldPath(fields []int) string {
	var path strings.Builder
	for _, field := range fields {
		fmt.Fprintf(&path, ".%d", field)
	}
	return path.String()
}

func explain(ctx context.Context, o options, files []string, compiler string, stdout, stderr io.Writer) int {
	var tasks []func(context.Context) result
	for _, file := range files {
		tasks = append(tasks, func(ctx context.Context) result {
			return capture(ctx, compiler, append([]string{"--explain-memory=json", file}, o.compilerArgs()...)...)
		})
	}
	results := parallel(ctx, o.jobs, tasks)
	if ctx.Err() != nil {
		return 130
	}
	var reports []memoryReport
	var summary strings.Builder
	code := 0
	for i, r := range results {
		fmt.Fprint(stderr, r.err)
		if r.code != 0 {
			code = r.code
			continue
		}
		var report memoryReport
		if err := json.Unmarshal([]byte(r.out), &report); err != nil || report.Version != 1 ||
			report.Engine != "libmemprove" || report.Source == "" || report.Functions == nil {
			fmt.Fprintf(stderr, "hiss: invalid memory report for %s. Use a matching taipanc with --explain-memory=json.\n", files[i])
			code = 1
			continue
		}
		kept := report.Functions[:0]
		for _, raw := range report.Functions {
			var f memoryFunction
			if err := json.Unmarshal(raw, &f); err != nil || f.Name == "" || f.Releases.Status == "" {
				fmt.Fprintf(stderr, "hiss: invalid function in memory report for %s\n", files[i])
				code = 1
				break
			}
			if o.function != "" && f.Name != o.function && !strings.HasPrefix(f.Name, o.function+"[") {
				continue
			}
			if !o.json {
				if len(kept) == 0 {
					fmt.Fprintf(&summary, "libmemprove  %s\n", report.Source)
					if report.LeanChecked {
						fmt.Fprintln(&summary, "  Initialization rules checked with Lean at build time.")
					} else {
						fmt.Fprintln(&summary, "  Native initialization checks. Lean verification was not run at build time.")
					}
					fmt.Fprintln(&summary, "  Counts describe the static plan. General heap ownership is not formally verified.")
				}
				f.writeSummary(&summary)
			}
			kept = append(kept, raw)
		}
		if o.function == "" || len(kept) > 0 {
			report.Functions = kept
			reports = append(reports, report)
		}
	}
	if code != 0 {
		return code
	}
	if len(reports) == 0 {
		fmt.Fprintf(stderr, "hiss: no function named %q in the selected sources\n", o.function)
		return 1
	}
	var err error
	if o.json {
		err = json.NewEncoder(stdout).Encode(reports)
	} else {
		_, err = io.WriteString(stdout, summary.String())
	}
	if err != nil {
		fmt.Fprintln(stderr, err)
		return 1
	}
	return 0
}
