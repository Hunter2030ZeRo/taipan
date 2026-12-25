const vscode = require("vscode");
const { execFile } = require("node:child_process");
const { existsSync, realpathSync } = require("node:fs");
const path = require("node:path");
const { promisify } = require("node:util");

const run = promisify(execFile);
const proofCommand = "taipan.verifyContract";

function manifestFor(file) {
  for (let dir = path.dirname(file); ; dir = path.dirname(dir)) {
    const manifest = path.join(dir, "Hiss.toml");
    if (existsSync(manifest)) return ["--manifest-path", manifest];
    if (path.dirname(dir) === dir) return [];
  }
}

async function report(doc, name, signal) {
  const file = doc.uri.fsPath;
  const command = vscode.workspace.getConfiguration("taipan").get("hiss.path", "hiss");
  const args = [name ? "verify" : "explain", "--json", ...manifestFor(file)];
  if (name) args.push("--function", name);
  args.push(file);
  const cwd = vscode.workspace.getWorkspaceFolder(doc.uri)?.uri.fsPath ?? path.dirname(file);
  let stdout;
  try {
    ({ stdout } = await run(command, args, { cwd, signal, timeout: 60000, maxBuffer: 16 << 20 }));
  } catch (error) {
    // A completed proof search can report FAILED, EMPTY or UNKNOWN and exit 1.
    if (!name || error.code !== 1 || !error.stdout?.trim()) throw error;
    stdout = error.stdout;
  }
  const reports = JSON.parse(stdout);
  if (!Array.isArray(reports) || reports.length !== 1 || reports[0].version !== 1 ||
      realpathSync(reports[0].source) !== realpathSync(file)) {
    throw new Error("Unexpected Hiss report for " + file);
  }
  return reports[0];
}

function annotate(doc, report) {
  if (report.engine !== "libmemprove") throw new Error("Expected a libmemprove report");
  const file = realpathSync(doc.uri.fsPath);
  const lines = new Map();
  const add = (location, label, details) => {
    const row = location.line - 1;
    if (row < 0 || row >= doc.lineCount || location.path !== file && location.path !== doc.uri.fsPath) return;
    if (!lines.has(row)) lines.set(row, { labels: [], hover: new vscode.MarkdownString() });
    const entry = lines.get(row);
    entry.labels.push(label);
    entry.hover.appendCodeblock(details, "plaintext");
  };
  for (const fn of report.functions) {
    if (fn.foreign) continue;
    const releases = fn.releases;
    const effects = ["allocate", "spawn", "suspend"].filter(key => fn["may_" + key]);
    const summary = [fn.name, fn.cleanup_points + " cleanup points", "release " + releases.status];
    if (effects.length) summary.push("may " + effects.join(", "));
    const details = [summary.join(" · "), fn.writes_checked + " checked writes"];
    if (releases.status === "certified")
      details.push("Direct " + releases.direct + ", guarded " + releases.guarded + ", skipped " + releases.skipped);
    for (const dep of fn.dependencies) details.push(dep.kind + " ← parameter " + dep.parameter);
    for (const edge of fn.lock_borrows) details.push("lock " + edge.lock + " borrows parameter " + edge.parameter);
    add(fn.location, summary.join(" · "), details.join("\n"));
    const names = new Map(fn.bindings.map(b => [b.id, b.name]));
    for (const b of fn.bindings) {
      const label = [b.name, b.mutable ? "mutable" : "immutable", b.storage].join(" · ");
      const info = [b.name + ": " + b.type, label, "Initial group " + b.initial_group];
      if (b.aliases.length) info.push("Aliases: " + b.aliases.map(id => names.get(id) ?? id).join(", "));
      if (b.last_read_instruction != null) info.push("Last read at TIR instruction " + b.last_read_instruction);
      add(b.location, label, info.join("\n"));
    }
    for (const event of fn.decisions) {
      const label = event.kind + (event.bounds ? " · bounds " + event.bounds : "");
      add(event.location, label, fn.name + " · " + label);
    }
  }
  return [...lines].map(([line, { labels, hover }]) => ({
    range: doc.lineAt(line).range, hoverMessage: hover,
    renderOptions: { after: { contentText: "  " + labels[0] + (labels.length > 1 ? "  +" + (labels.length - 1) : "") } }
  }));
}

function analysis(context, output, watcher, getClient) {
  const decoration = vscode.window.createTextEditorDecorationType({
    after: { color: new vscode.ThemeColor("editorCodeLens.foreground"), fontStyle: "italic" }
  });
  const memory = new Map();
  const proofs = new Map();
  const running = new Map();
  const refresh = () => {
    const feature = getClient()?.getFeature("textDocument/codeLens");
    for (const registration of feature?.getAllProviders() ?? []) registration.onDidChangeCodeLensEmitter.fire();
  };
  const paint = editors => {
    for (const editor of editors) {
      if (editor.document.languageId === "taipan")
        editor.setDecorations(decoration, memory.get(editor.document) ?? []);
    }
  };
  const clearMemory = () => {
    memory.clear();
    paint(vscode.window.visibleTextEditors);
  };
  const reset = () => {
    for (const controller of running.values()) controller.abort();
    running.clear();
    if (memory.size) clearMemory();
    if (proofs.size) {
      proofs.clear();
      refresh();
    }
  };
  const invalidate = doc => {
    if (doc.languageId === "taipan" || path.basename(doc.fileName) === "Hiss.toml") reset();
  };
  async function analyze(uri, name, version) {
    const doc = vscode.window.activeTextEditor?.document;
    if (!vscode.workspace.isTrusted || doc?.languageId !== "taipan" || doc.uri.scheme !== "file") return;
    if (name && (uri !== doc.uri.toString() || doc.version !== version)) return;
    if (vscode.workspace.textDocuments.some(d => d.isDirty &&
        (d.languageId === "taipan" || path.basename(d.fileName) === "Hiss.toml"))) {
      void vscode.window.showWarningMessage("Save Taipan and Hiss.toml changes before running analysis.");
      return;
    }
    const key = JSON.stringify([doc.uri.toString(), name]);
    running.get(key)?.abort();
    const controller = new AbortController();
    running.set(key, controller);
    try {
      const result = await vscode.window.withProgress({
        location: vscode.ProgressLocation.Window, title: name ? "Verifying " + name : "Running libmemprove"
      }, () => report(doc, name, controller.signal));
      if (controller.signal.aborted || doc.isClosed || doc.isDirty) return;
      if (name) {
        const proof = result.contracts.find(row => row.name === name);
        if (!proof || !["PROVED", "FAILED", "EMPTY", "UNKNOWN"].includes(proof.status))
          throw new Error("No verification result for " + name);
        output.appendLine(doc.fileName + ":" + proof.line + " " + proof.message);
        proofs.set(key, proof);
        refresh();
        return proof;
      }
      const annotations = annotate(doc, result);
      memory.set(doc, annotations);
      paint(vscode.window.visibleTextEditors);
      output.appendLine("libmemprove · " + doc.fileName + " · " + annotations.length + " annotated lines");
      return annotations.length;
    } catch (error) {
      if (controller.signal.aborted) return;
      output.appendLine(error.message);
      void vscode.window.showErrorMessage("Taipan analysis failed. See the Taipan output channel.", "Show output")
        .then(action => { if (action) output.show(); });
    } finally {
      if (running.get(key) === controller) running.delete(key);
    }
  }
  const middleware = {
    async provideCodeLenses(doc, token, next) {
      const lenses = await next(doc, token);
      for (const lens of lenses ?? []) {
        if (lens.command?.command !== proofCommand) continue;
        const [uri, name, version] = lens.command.arguments;
        const proof = proofs.get(JSON.stringify([uri, name]));
        if (!proof || doc.version !== version) continue;
        const example = proof.counterexample ? " · " + proof.counterexample : "";
        lens.command.title = proof.status + example + " · Verify again";
        lens.command.tooltip = proof.message;
      }
      return lenses;
    }
  };
  context.subscriptions.push(
    { dispose: reset }, decoration,
    vscode.commands.registerCommand(proofCommand, (uri, name, version) => {
      if (typeof name === "string" && name.length) return analyze(uri, name, version);
    }),
    vscode.commands.registerCommand("taipan.explainMemory", () => analyze()),
    vscode.commands.registerCommand("taipan.clearMemory", () => {
      for (const [key, controller] of running) if (!JSON.parse(key)[1]) controller.abort();
      clearMemory();
    }),
    vscode.window.onDidChangeVisibleTextEditors(paint),
    vscode.workspace.onDidChangeTextDocument(event => { if (event.contentChanges.length) invalidate(event.document); }),
    vscode.workspace.onDidCloseTextDocument(invalidate),
    watcher.onDidCreate(reset), watcher.onDidChange(reset), watcher.onDidDelete(reset)
  );
  return { reset, middleware };
}

module.exports = { analysis };
