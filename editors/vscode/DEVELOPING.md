# Editor integration

The workspace extension bundles vscode-languageclient with esbuild. It starts
`hiss lsp` over stdio in a trusted workspace. Language resources and task
templates are declarative and work without loading the server. The VSIX ships
no compiler, language server or toolchain downloader.

Hiss resolves the manifest and launches taipan-fang. Fang links the C++ frontend
and json-c. The client uses full document sync and UTF-16 positions. CLI task
matchers remain line-only because CLI diagnostic columns count UTF-8 bytes.

## Extension host test

Run `npm ci` and `npm test` here. Use a disposable trusted workspace with Hiss
and a Z3-enabled taipanc on PATH or a full toolchain with an absolute `taipan.hiss.path` and a file named `smoke.tp` containing

```tp
def main() -> None:
    answer:auto=i32(42)
    print(answer)

@ensures(result == x)
def identity(x: i32) -> i32:
    return x

@ensures(result > x)
def broken(x: i32) -> i32:
    return x
```

```sh
code --extensionDevelopmentPath="$PWD" --extensionTestsPath="$PWD/tests/editor.cjs" /path/to/fixture
codium --extensionDevelopmentPath="$PWD" --extensionTestsPath="$PWD/tests/editor.cjs" /path/to/fixture
```

The host test checks hover, definition, completion, formatting, references, rename,
semantic tokens, memory annotations and both proof outcomes. It then makes
and reverts an unsaved change to check diagnostics. Look for `FANG_EDITOR_OK`.
The CTest case `hiss_lsp` covers protocol behavior independently of the editor.
