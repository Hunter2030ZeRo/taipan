// Run with --extensionTestsPath in a disposable, trusted workspace containing smoke.tp.
const vscode = require("vscode");
const assert = require("node:assert/strict");
const wait = ms => new Promise(resolve => setTimeout(resolve, ms));

exports.run = async function () {
  const uri = vscode.Uri.joinPath(vscode.workspace.workspaceFolders[0].uri, "smoke.tp");
  const doc = await vscode.workspace.openTextDocument(uri);
  await vscode.window.showTextDocument(doc);
  assert.equal(doc.languageId, "taipan");
  await vscode.extensions.getExtension("taipan-lang.taipan").activate();
  assert.ok(vscode.workspace.isTrusted, "test fixture must be trusted");
  const pos = new vscode.Position(2, 11);
  const run = (command, ...args) => vscode.commands.executeCommand("vscode.execute" + command, uri, ...args);
  let hover;
  for (let i = 0; i < 30; ++i) {
    hover = await run("HoverProvider", pos);
    if (hover.length) break;
    await wait(100);
  }
  assert.match(hover.flatMap(item => item.contents.map(c => c.value)).join(" "), /answer: i32/);
  const definitions = await run("DefinitionProvider", pos);
  assert.equal(definitions[0].range.start.line, 1);
  const completion = await run("CompletionItemProvider", pos);
  assert.ok(completion.items.some(item => item.label === "answer"));
  const edits = await run("FormatDocumentProvider", { tabSize: 4, insertSpaces: true });
  let formatted = doc.getText();
  for (const edit of edits.sort((a,b) => b.range.start.compareTo(a.range.start))) {
    formatted = formatted.slice(0, doc.offsetAt(edit.range.start)) + edit.newText +
      formatted.slice(doc.offsetAt(edit.range.end));
  }
  assert.match(formatted, /answer: auto = i32/);
  const references = await run("ReferenceProvider", pos);
  assert.deepEqual(references.map(item => item.range.start.line).sort(), [1, 2]);
  const rename = await run("DocumentRenameProvider", pos, "new_answer");
  assert.deepEqual(rename.get(uri).map(edit => edit.newText), ["new_answer", "new_answer"]);
  const tokens = await vscode.commands.executeCommand("vscode.provideDocumentSemanticTokens", uri);
  assert.ok(tokens.data.length >= 15);
  const lenses = async () => (await run("CodeLensProvider", 10))
    .map(lens => lens.command).filter(command => command?.command === "taipan.verifyContract");
  const commands = await lenses();
  assert.equal(commands.length, 2);
  for (const command of commands) {
    const result = await vscode.commands.executeCommand(command.command, ...command.arguments);
    assert.equal(result.status, result.name === "identity" ? "PROVED" : "FAILED");
  }
  const titles = (await lenses()).map(command => command.title);
  assert.ok(titles.some(title => title.includes("PROVED")), titles);
  assert.ok(titles.some(title => title.includes("FAILED · [")), titles);
  assert.ok(await vscode.commands.executeCommand("taipan.explainMemory") >= 4);
  await vscode.commands.executeCommand("taipan.clearMemory");
  const protocol = [
    "", "proto Named:", "    def label(self) -> str", "@follows(Named)", "struct First:",
    "    def label(self) -> str:", '        return "first"', "@follows(Named)", "struct Second:",
    "    def label(self) -> str:", '        return "second"', "def show[T: Named](item: T) -> str:",
    "    return item.label()", ""
  ].join("\n");
  const setup = new vscode.WorkspaceEdit();
  const start = doc.getText().length;
  setup.insert(uri, doc.positionAt(start), protocol);
  assert.ok(await vscode.workspace.applyEdit(setup));
  const requirement = doc.positionAt(start + protocol.indexOf("label"));
  const family = await run("DocumentRenameProvider", requirement, "describe");
  assert.equal(family.get(uri).length, 4);
  assert.ok(await vscode.workspace.applyEdit(family));
  assert.equal(doc.getText().slice(start), protocol.replaceAll("label", "describe"));
  await vscode.commands.executeCommand("workbench.action.files.revert");
  const change = new vscode.WorkspaceEdit();
  change.replace(uri, doc.getWordRangeAtPosition(pos), "missing_name");
  assert.ok(await vscode.workspace.applyEdit(change));
  for (let i = 0; i < 80; ++i) {
    const errors = vscode.languages.getDiagnostics(uri);
    if (errors.some(d => d.source === "taipan-fang" && d.message.includes("missing_name"))) {
      await vscode.commands.executeCommand("workbench.action.files.revert");
      assert.ok((await lenses()).every(command => command.title === "Verify contract"));
      console.log("FANG_EDITOR_OK", vscode.env.appName);
      return;
    }
    await wait(100);
  }
  throw new Error("No Taipan diagnostic for unsaved edit");
};
