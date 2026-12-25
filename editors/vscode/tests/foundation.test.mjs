import assert from "node:assert/strict";
import { readFile, mkdtemp, writeFile, rm } from "node:fs/promises";
import { tmpdir } from "node:os";
import { dirname, resolve, join } from "node:path";
import { fileURLToPath } from "node:url";
import { spawnSync } from "node:child_process";
import { existsSync, readFileSync } from "node:fs";
import test from "node:test";

const root = process.env.TAIPAN_EXTENSION_ROOT ?? resolve(dirname(fileURLToPath(import.meta.url)), "..");
const manifest = JSON.parse(await readFile(join(root, "package.json"), "utf8"));
const template = JSON.parse(await readFile(join(root, "templates/tasks.json"), "utf8"));
const snippets = JSON.parse(await readFile(join(root, manifest.contributes.snippets[0].path), "utf8"));
const matchers = manifest.contributes.problemMatchers;
function diagnostic(text) {
  return matchers.flatMap((matcher) => {
    const p = matcher.pattern;
    const m = new RegExp(p.regexp).exec(text);
    return m ? [{ file: m[p.file], line: Number(m[p.location]), message: m[p.message],
      severity: matcher.severity, code: p.code ? m[p.code] : undefined }] : [];
  });
}

test("extension connects Taipan files to the bundled language client", () => {
  assert.ok(existsSync(join(root, manifest.main)));
  assert.deepEqual(manifest.activationEvents, ["onLanguage:taipan"]);
  assert.equal(manifest.contributes.configuration.properties["taipan.lsp.enabled"].default, true);
  assert.ok(manifest.contributes.commands.some(c => c.command === "taipan.restartServer"));
  assert.equal(manifest.dependencies, undefined);
  assert.equal(manifest.extensionDependencies, undefined);
  assert.equal(manifest.contributes.languages[0].id, "taipan");
  assert.equal(manifest.capabilities.untrustedWorkspaces.supported, true);
  assert.equal(manifest.contributes.configuration.properties["taipan.hiss.path"].default, "hiss");
  assert.equal(manifest.contributes.configuration.properties["taipan.hiss.path"].restricted, true);
  const lock = JSON.parse(readFileSync(new URL("../package-lock.json", import.meta.url), "utf8"));
  assert.equal(lock.version, manifest.version);
  assert.equal(lock.packages[""].version, manifest.version);
});

test("task template uses current Hiss verbs and process arguments", () => {
  assert.equal(template.version, "2.0.0");
  assert.deepEqual(template.tasks.map((task) => task.args[0]), ["build", "run", "check", "test", "fmt", "lint"]);
  for (const task of template.tasks) {
    assert.equal(task.type, "process");
    assert.equal(task.command, "${config:taipan.hiss.path}");
    assert.ok(task.args.includes("${file}"));
    assert.equal(task.options.cwd, "${workspaceFolder}");
    assert.deepEqual(task.problemMatcher, ["$taipan", "$taipan-lint"]);
    assert.equal(task.runOptions?.runOn, undefined);
  }
  assert.ok(template.tasks.find((task) => task.args[0] === "fmt").args.includes("--check"));
  assert.deepEqual(template.tasks.find((task) => task.args[0] === "build").group, {kind: "build", isDefault: true});
});

test("problem matchers distinguish errors/warnings and preserve colon/space paths", () => {
  for (const path of ["/tmp/project space/가.tp", "src/main.tp", "C:\\project space\\main.tp", "/tmp/colon:part.tp"]) {
    assert.deepEqual(diagnostic(`${path}:4:17: unknown local: missing`), [
      {file: path, line: 4, message: "unknown local: missing", severity: "error", code: undefined}
    ]);
    assert.deepEqual(diagnostic(`${path}:2:5: warning[TP1001]: unused variable: value`), [
      {file: path, line: 2, message: "unused variable: value", severity: "warning", code: "TP1001"}
    ]);
  }
  for (const text of ["BUILD /tmp/main.tp", "FRESH /tmp/main.tp", "1 passed", "hiss: cannot find compiler"])
    assert.deepEqual(diagnostic(text), []);
  // CLI columns count UTF-8 bytes. Until structured UTF-16 diagnostics exist,
  // navigate to the correct line instead of publishing an incorrect column.
  for (const matcher of matchers) {
    assert.equal(matcher.pattern.location, 2);
    assert.equal(matcher.pattern.column, undefined);
  }
});

function expand(body) {
  const defaults = new Map();
  return body.join("\n").replace(/\$\{(\d+):([^}]*)\}/g, (_, id, text) => {
    if (!defaults.has(id)) defaults.set(id, text);
    return defaults.get(id);
  }).replace(/\$(\d+)/g, (_, id) => defaults.get(id) ?? "") + "\n";
}

const repo = process.env.TAIPAN_REPO_ROOT ?? resolve(root, "../..");
const hiss = join(repo, "build/hiss/hiss");
const compiler = join(repo, "build/compiler/taipanc");
const tools = join(repo, "build/frontend/taipan-tools");
const available = [hiss, compiler, tools].every(existsSync);
function execute(executable, args, cwd) {
  return spawnSync(executable, args, {cwd, encoding: "utf8", timeout: 30000});
}

test("snippet defaults compile with the current Taipan frontend", {skip: !available}, async () => {
  const directory = await mkdtemp(join(tmpdir(), "taipan-snippets-"));
  try {
    for (const [name, snippet] of Object.entries(snippets)) {
      assert.ok(snippet.prefix.startsWith("tp-"));
      let source = expand(snippet.body);
      if (name === "Protocol conformance") source = "proto Readable:\n    def get(self) -> i32\n" + source;
      if (["For range", "If branch"].includes(name)) source = "def main() -> None:\n" + source.split("\n").filter(Boolean).map((line) => "    " + line + "\n").join("");
      const path = join(directory, name + ".tp");
      await writeFile(path, source);
      const result = execute(hiss, ["check", path, "--compiler", compiler, "--tools", tools], directory);
      assert.equal(result.status, 0, `${name}: ${result.stderr}`);
    }
  } finally { await rm(directory, {recursive: true, force: true}); }
});

test("the shipped task arguments execute real Hiss and parse its diagnostics", {skip: !available}, async () => {
  const directory = await mkdtemp(join(tmpdir(), "taipan tasks ; "));
  try {
    const main = join(directory, "main ; literal.tp");
    const tests = join(directory, "unit.tp");
    await writeFile(main, 'def main() -> None:\n    print("Hiss editor foundation")\n');
    await writeFile(tests, '@test\ndef arithmetic() -> None:\n    assert(2 + 3 == 5)\n');
    for (const task of template.tasks) {
      const target = task.args[0] === "test" ? tests : main;
      const args = task.args.map((value) => value === "${file}" ? target : value);
      args.push("--compiler", compiler, "--tools", tools);
      const result = execute(hiss, args, directory);
      assert.equal(result.status, 0, `${task.label}: ${result.stderr}`);
      if (task.args[0] === "run") assert.equal(result.stdout, "Hiss editor foundation\n");
      if (task.args[0] === "test") assert.match(result.stdout + result.stderr, /1 passed/);
    }
    const bad = join(directory, "diagnostic 가.tp");
    await writeFile(bad, 'def main() -> None:\n    print(missing)\n');
    const error = execute(hiss, ["check", bad, "--compiler", compiler, "--tools", tools], directory);
    assert.notEqual(error.status, 0);
    const errors = error.stderr.split(/\r?\n/).flatMap(diagnostic);
    assert.ok(errors.some((d) => d.file === bad && d.line === 2 && d.severity === "error" && d.message.includes("unknown local")), error.stderr);
    await writeFile(bad, 'def main() -> None:\n    unused: i32 = 1\n');
    const lint = execute(hiss, ["lint", bad, "--compiler", compiler, "--tools", tools], directory);
    assert.equal(lint.status, 0, lint.stderr);
    const warnings = lint.stderr.split(/\r?\n/).flatMap(diagnostic);
    assert.ok(warnings.some((d) => d.file === bad && d.line === 2 && d.code === "TP1001" && d.severity === "warning"), lint.stderr);
  } finally { await rm(directory, {recursive: true, force: true}); }
});
