# Changelog

## 0.4.0

- Find references and rename resolved Taipan symbols across workspace files.
- Highlight semantic tokens alongside the existing TextMate grammar.
- Show libmemprove annotations and verify individual contracts through CodeLens.

## 0.3.0

- Start Hiss and taipan-fang in trusted file workspaces.
- Add live diagnostics, hover, go to definition, completion and document formatting.
- Bundle the language client and retain syntax highlighting without the toolchain.

## 0.2.0

- Prepare one declarative VSIX for VS Code and VSCodium.
- Add snippets for the implemented Taipan syntax and Hiss tests.
- Supply six process task templates and the Hiss executable path setting.
- Connect compiler errors and lint warning codes to Problems at line granularity.
- Cover current Unicode char highlighting and quote pairing.
- Document future Hiss/LSP boundaries without adding an unfinished language server.

## 0.1.0

- Package the Taipan `.tp` language extension for local VSIX installation.
- Align syntax highlighting with the current Stage 0 grammar and `@follows(...)`.
- Add TextMate/Oniguruma token tests and basic editor configuration.
- Highlight `str`, `f32`, `f64`, `len` and decimal/exponent floating literals.
- Highlight complete `!=`, `<=` and `>=` comparison operators.
- Highlight `//`, `%` and the `& | ^ ~ << >>` bitwise operators.
