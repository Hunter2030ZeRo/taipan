# Editor integration boundary

The extension keeps the existing `taipan` language ID and `taipan-lang.taipan`
extension ID. Its grammar, snippets, problem matchers, configuration and task
examples are declarative. There is no extension activation code, language server,
compiler binary, LLVM dependency, toolchain downloader or editor-specific service.

The included process tasks are an initial integration with the existing Hiss CLI.
They work on explicitly selected saved source files. They do not assume a future
project manifest, package resolver, JSON diagnostic stream or `hiss explain` API.
The compiler/frontend remain responsible for parsing and semantic decisions;
editor regular expressions only recognize diagnostic envelopes and highlight text.

When Hiss and taipan-fang mature, extend this package along these boundaries:

- Task/command handling can delegate build, run, check, test, fmt and lint to Hiss.
  Preserve argument arrays, cancellation, Workspace Trust and remote execution in
  the workspace host. Do not duplicate Hiss caching or test scheduling in the editor.
- An LSP client can connect to taipan-fang using the existing language ID. The
  server should reuse `taipan_frontend`; it should not make LLVM a dependency of
  ordinary editor analysis. The current compiler/core boundary remains unchanged.
- Structured diagnostics should define source identity, severity, code and Unicode
  position encoding before replacing the line-only problem matchers. Unsaved
  document diagnostics and stale-result cancellation belong in that integration.
- Code navigation, completion, rename and semantic highlighting need actual
  frontend symbols. Test Explorer and formatting providers should use supported
  Hiss/server interfaces rather than infer behavior from terminal output.
- Memory explanations should display the compiler's actual analysis when a stable
  interface exists. Do not synthesize ownership or allocation claims in the editor.

These are implementation boundaries, not newly finalized language syntax or CLI
contracts. Publishing, automatic executable discovery/downloads, package-manager
commands and debugger integration remain separate work.

The same VSIX targets the common VS Code extension model used by VSCodium. Local
VSIX installation does not require a particular extension marketplace. Compiler
execution support is still limited by the host toolchain, independently of which
editor can load the language resources.
