package cli

import (
	"context"
	"errors"
	"flag"
	"fmt"
	"io"
	"os/exec"
	"path/filepath"
)

func runLSP(ctx context.Context, args []string, stdin io.Reader, stdout, stderr io.Writer) int {
	flags := flag.NewFlagSet("hiss lsp", flag.ContinueOnError)
	flags.SetOutput(stderr)
	server := flags.String("server", "", "path to taipan-fang")
	stdio := flags.Bool("stdio", true, "communicate over stdin/stdout")
	o := options{command: "lsp"}
	flags.StringVar(&o.manifest, "manifest-path", "", "project file (optional)")
	flags.Func("module-path", "additional module search directory", func(dir string) error {
		if dir == "" {
			return errors.New("empty module path")
		}
		o.foreignArgs = append(o.foreignArgs, "--module-path", dir)
		return nil
	})
	if err := flags.Parse(args); err != nil {
		if errors.Is(err, flag.ErrHelp) {
			return 0
		}
		return 2
	}
	if flags.NArg() != 0 || !*stdio {
		fmt.Fprintln(stderr, "hiss lsp expects stdio and no source files")
		return 2
	}
	// Editors also open loose files in directories without a manifest.
	if err := o.loadProject(); err != nil && !errors.Is(err, errNoManifest) {
		fmt.Fprintln(stderr, "hiss lsp:", err)
		return 2
	}
	if o.manifest != "" {
		o.foreignArgs = append(o.foreignArgs, "--workspace", filepath.Dir(o.manifest))
	}
	path, err := tool(*server, "HISS_FANG", "taipan-fang", "frontend")
	if err != nil {
		fmt.Fprintln(stderr, "hiss lsp:", err)
		return 1
	}
	cmd := exec.CommandContext(ctx, path, append([]string{"--stdio"}, o.foreignArgs...)...)
	cmd.Stdin, cmd.Stdout, cmd.Stderr = stdin, stdout, stderr
	if err := cmd.Run(); err != nil {
		fmt.Fprintln(stderr, "hiss lsp:", err)
		return status(err)
	}
	return 0
}
