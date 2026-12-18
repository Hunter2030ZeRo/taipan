package cli

import (
	"errors"
	"fmt"
	"io"
	"os"
	"path/filepath"
	"strings"

	"github.com/BurntSushi/toml"
)

const starterSource = `def greeting() -> str:
    return "Hello, world!"

def main() -> None:
    print(greeting())

@test
def test_greeting() -> None:
    assert(greeting() == "Hello, world!")
`

const projectIgnore = "/build/\n/.hiss/\n*.hiss-lock\n"

type createOptions struct {
	newDir            bool
	root, name, entry string
}

// Creation commands must work before a manifest, compiler or frontend exists.
func createProject(args []string, stdout, stderr io.Writer) int {
	usage := "hiss init [PATH] [--name NAME] [--entry FILE]"
	if args[0] == "new" {
		usage = "hiss new PATH [--name NAME]"
	}
	if len(args) == 2 && (args[1] == "--help" || args[1] == "-h") {
		fmt.Fprintln(stdout, "usage:", usage)
		fmt.Fprintln(stdout, "Project names default to the directory name. Existing files are preserved.")
		if args[0] == "init" {
			fmt.Fprintln(stdout, "--entry selects an existing .tp file relative to PATH.")
		}
		return 0
	}
	o, err := parseCreate(args)
	if err != nil {
		fmt.Fprintf(stderr, "hiss: %v\nusage: %s\n", err, usage)
		return 2
	}
	if err := o.initialize(); err != nil {
		fmt.Fprintf(stderr, "hiss: %v\n", err)
		return 1
	}
	fmt.Fprintf(stdout, "Created project %q in %s\nRun 'hiss run' from the project directory.\n", o.name, o.root)
	return 0
}

func parseCreate(args []string) (createOptions, error) {
	o := createOptions{newDir: args[0] == "new"}
	for i := 1; i < len(args); i++ {
		arg := args[i]
		key, value, inline := strings.Cut(arg, "=")
		switch {
		case key == "--name" || (key == "--entry" && !o.newDir):
			if !inline {
				i++
				if i == len(args) || strings.HasPrefix(args[i], "-") {
					return o, fmt.Errorf("missing value for %s", key)
				}
				value = args[i]
			}
			if value == "" {
				return o, fmt.Errorf("missing value for %s", key)
			}
			field := &o.name
			if key == "--entry" {
				field = &o.entry
			}
			if *field != "" {
				return o, fmt.Errorf("%s specified more than once", key)
			}
			*field = value
		case strings.HasPrefix(arg, "-"):
			return o, fmt.Errorf("unknown option: %s", arg)
		case arg == "" || o.root != "":
			return o, errors.New("expected one directory path")
		default:
			o.root = arg
		}
	}
	if o.root == "" && o.newDir {
		return o, errors.New("new requires a directory path")
	}
	root, err := filepath.Abs(o.root)
	if err != nil {
		return o, err
	}
	o.root = root
	if o.name == "" {
		o.name = filepath.Base(root)
	}
	if !validProjectName(o.name) {
		return o, fmt.Errorf("invalid project name %q. Use --name with a name such as my-app", o.name)
	}
	return o, nil
}

func (o createOptions) chooseEntry() (string, bool, error) {
	if o.entry != "" {
		if !filepath.IsLocal(o.entry) || filepath.Ext(o.entry) != ".tp" {
			return "", false, errors.New("--entry requires a project-relative .tp file")
		}
		path := filepath.Join(o.root, o.entry)
		files, err := sources([]string{path}, true)
		if err != nil {
			return "", false, err
		}
		root, err := filepath.EvalSymlinks(o.root)
		if err != nil {
			return "", false, err
		}
		relative, err := filepath.Rel(root, files[0])
		if err != nil || !filepath.IsLocal(relative) {
			return "", false, fmt.Errorf("entry points outside the project: %s", path)
		}
		return filepath.ToSlash(filepath.Clean(o.entry)), false, nil
	}

	src := filepath.Join(o.root, "src")
	if info, err := os.Lstat(src); err == nil && !info.IsDir() {
		return "", false, fmt.Errorf("expected a directory at %s. Use --entry for another source", src)
	} else if err != nil && !errors.Is(err, os.ErrNotExist) {
		return "", false, err
	}
	entry := ""
	for _, candidate := range []string{defaultEntry, "main.tp"} {
		path := filepath.Join(o.root, candidate)
		info, err := os.Lstat(path)
		if errors.Is(err, os.ErrNotExist) {
			continue
		}
		if err != nil {
			return "", false, err
		}
		if !info.Mode().IsRegular() {
			return "", false, fmt.Errorf("expected a regular source file: %s", path)
		}
		if entry != "" {
			return "", false, errors.New("found both src/main.tp and main.tp. Select one with --entry FILE")
		}
		entry = candidate
	}
	if entry == "" {
		return defaultEntry, true, nil
	}
	return entry, false, nil
}

func (o createOptions) initialize() (err error) {
	// Claim the manifest before creating other files, so concurrent init calls
	// cannot both adopt the same starter. Roll back only paths we created.
	var created []string
	defer func() {
		if err != nil {
			for i := len(created) - 1; i >= 0; i-- {
				if cleanup := os.Remove(created[i]); cleanup != nil && !errors.Is(cleanup, os.ErrNotExist) {
					err = errors.Join(err, cleanup)
				}
			}
		}
	}()
	if o.newDir {
		if err := os.MkdirAll(filepath.Dir(o.root), 0755); err != nil {
			return err
		}
		if err := os.Mkdir(o.root, 0755); err != nil {
			if errors.Is(err, os.ErrExist) {
				return fmt.Errorf("%s already exists. Use 'hiss init' in an existing directory", o.root)
			}
			return err
		}
		created = append(created, o.root)
	} else if info, err := os.Stat(o.root); err != nil {
		return err
	} else if !info.IsDir() {
		return fmt.Errorf("expected a directory: %s", o.root)
	}
	entry, starter, err := o.chooseEntry()
	if err != nil {
		return err
	}
	var manifest strings.Builder
	if err := toml.NewEncoder(&manifest).Encode(map[string]any{
		"project": map[string]string{"name": o.name, "entry": entry},
	}); err != nil {
		return err
	}
	manifest.WriteString("\n[profile.release]\nlto = \"thin\"\n")

	write := func(name, contents string) error {
		path := filepath.Join(o.root, name)
		file, err := os.OpenFile(path, os.O_WRONLY|os.O_CREATE|os.O_EXCL, 0644)
		if err != nil {
			return err
		}
		created = append(created, path)
		_, err = file.WriteString(contents)
		return errors.Join(err, file.Close())
	}
	if err := write("Hiss.toml", manifest.String()); err != nil {
		if errors.Is(err, os.ErrExist) {
			return fmt.Errorf("%s already exists. No files changed", filepath.Join(o.root, "Hiss.toml"))
		}
		return err
	}
	if starter {
		src := filepath.Join(o.root, "src")
		if err := os.Mkdir(src, 0755); err == nil {
			created = append(created, src)
		} else if !errors.Is(err, os.ErrExist) {
			return err
		}
		if err := write(entry, starterSource); err != nil {
			return err
		}
	}
	if err := write(".gitignore", projectIgnore); err != nil && !errors.Is(err, os.ErrExist) {
		return err
	}
	return nil
}
