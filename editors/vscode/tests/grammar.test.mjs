import assert from "node:assert/strict";
import { readFile } from "node:fs/promises";
import { createRequire } from "node:module";
import { dirname, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import test from "node:test";
import textmate from "vscode-textmate";
import oniguruma from "vscode-oniguruma";

const here = dirname(fileURLToPath(import.meta.url));
const root = process.env.TAIPAN_EXTENSION_ROOT ?? resolve(here, "..");
const require = createRequire(import.meta.url);
const wasm = await readFile(require.resolve("vscode-oniguruma/release/onig.wasm"));
await oniguruma.loadWASM(wasm.buffer.slice(wasm.byteOffset, wasm.byteOffset + wasm.byteLength));
const manifest = JSON.parse(await readFile(resolve(root, "package.json"), "utf8"));
const configuration = JSON.parse(await readFile(resolve(root, "language-configuration.json"), "utf8"));
const grammarPath = resolve(root, manifest.contributes.grammars[0].path);
const rawGrammar = textmate.parseRawGrammar(await readFile(grammarPath, "utf8"), grammarPath);
const registry = new textmate.Registry({
  onigLib: Promise.resolve({
    createOnigScanner: (patterns) => new oniguruma.OnigScanner(patterns),
    createOnigString: (text) => new oniguruma.OnigString(text)
  }),
  loadGrammar: async (scope) => scope === "source.taipan" ? rawGrammar : null
});
const grammar = await registry.loadGrammar("source.taipan");
assert.ok(grammar);

function scopesAt(line, text, state = textmate.INITIAL) {
  const start = line.indexOf(text);
  assert.ok(start >= 0, `Missing fixture text: ${text}`);
  const result = grammar.tokenizeLine(line, state);
  const token = result.tokens.find((item) => item.startIndex <= start && item.endIndex > start);
  assert.ok(token, `No token for ${text}`);
  return token.scopes;
}

function expectScope(line, text, scope) {
  assert.ok(scopesAt(line, text).includes(scope), `${text} did not receive ${scope}`);
}

test("manifest registers .tp and a declarative grammar", () => {
  assert.equal(manifest.contributes.languages[0].id, "taipan");
  assert.deepEqual(manifest.contributes.languages[0].extensions, [".tp"]);
  assert.equal(manifest.contributes.grammars[0].scopeName, rawGrammar.scopeName);
  assert.equal(manifest.contributes.grammars[0].language, "taipan");
  assert.equal(manifest.contributes.grammars[0].scopeName, "source.taipan");
  assert.equal(manifest.dependencies, undefined);
});

test("declarations, receiver and built-in types", () => {
  expectScope("def main() -> None:", "def", "storage.type.function.taipan");
  expectScope("def main() -> None:", "main", "entity.name.function.taipan");
  expectScope("struct Point:", "Point", "entity.name.type.taipan");
  expectScope("proto Summable:", "proto", "storage.type.taipan");
  expectScope("proto Summable:", "Summable", "entity.name.type.taipan");
  for (const type of ["i8", "u8", "i16", "u16", "i32", "i64", "u32", "u64", "isize", "usize", "f32", "f64", "str", "char", "bool", "Buffer", "None", "Self", "Array", "Slice", "Vec"])
    expectScope(`def f(self, value: ${type}) -> ${type}:`, type, "support.type.builtin.taipan");
  expectScope("return self.x", "self", "variable.language.self.taipan");
  expectScope("count: auto = 1", "auto", "storage.type.auto.taipan");
  assert.ok(scopesAt("auto_count: i64 = 1", "auto_count").every((scope) => scope !== "storage.type.auto.taipan"));
});

test("attributes use the current parenthesized conformance spelling", () => {
  expectScope("@follows(Summable, Factory)", "@", "punctuation.definition.annotation.taipan");
  expectScope("@follows(Summable, Factory)", "follows", "entity.name.function.attribute.taipan");
  expectScope("@follows(Summable, Factory)", "Summable", "entity.name.type.taipan");
  expectScope("@follows(Summable, Factory)", "(", "punctuation.section.parens.begin.taipan");
  expectScope("@no_alloc", "no_alloc", "entity.name.function.attribute.taipan");
});

test("resource and external memory contracts use ordinary attributes", () => {
  for (const attribute of ["resource", "reads", "writes", "read_write", "noescape"])
    expectScope(`@${attribute}(handle)`, attribute, "entity.name.function.attribute.taipan");
});

test("enum, match and Optional use the implemented spellings", () => {
  expectScope("enum Message:", "enum", "storage.type.taipan");
  expectScope("enum Message:", "Message", "entity.name.type.taipan");
  expectScope("value: Optional[i64] = None", "Optional", "support.type.builtin.taipan");
  for (const keyword of ["match", "case"])
    expectScope(`${keyword} value:`, keyword, "keyword.control.conditional.taipan");
  expectScope("if value is not None:", "is", "keyword.operator.logical.taipan");
});

test("Result, prefix try and lambda use complete keyword tokens", () => {
  expectScope("def load() -> Result[i64, str]:", "Result", "support.type.builtin.taipan");
  expectScope("return Result.Err(reason)", "Result", "support.type.builtin.taipan");
  expectScope("value: auto = try read()", "try", "keyword.control.flow.taipan");
  expectScope("double: auto = lambda x: x * 2", "lambda", "storage.type.function.taipan");
  expectScope("(lambda: 42)()", "lambda", "storage.type.function.taipan");
  expectScope("ResultSet()", "ResultSet", "entity.name.type.taipan");
  expectScope("retry()", "retry", "entity.name.function.call.taipan");
  expectScope("lambda_value()", "lambda_value", "entity.name.function.call.taipan");
  expectScope('"try lambda Result"', "try", "string.quoted.double.taipan");
  assert.deepEqual(scopesAt("read()?", "?"), ["source.taipan"]);
});

test("string methods highlight only in member calls", () => {
  for (const name of ["find", "rfind", "split", "rsplit", "splitlines", "join", "count", "startswith", "endswith", "remove",
    "strip", "lstrip", "rstrip", "replace", "upper", "lower", "casefold", "isalpha", "isalnum", "isascii",
    "isdecimal", "isdigit", "isnumeric", "isspace", "islower", "isupper", "istitle", "isprintable"]) {
    expectScope("text." + name + "()", name, "support.function.builtin.taipan");
    expectScope(name + "(text)", name, "entity.name.function.call.taipan");
    assert.deepEqual(scopesAt("text." + name, name), ["source.taipan"]);
  }
  expectScope('"가".remove("가").rstrip()', "rstrip", "support.function.builtin.taipan");
  for (const name of ["removeprefix", "removesuffix"]) {
    assert.ok(!scopesAt("text." + name + "()", name).includes("support.function.builtin.taipan"));
  }
});

test("generic declarations and unsafe pointer expressions tokenize", () => {
  expectScope("def identity[T](value: T) -> T:", "identity", "entity.name.function.taipan");
  expectScope("struct Pair[T]:", "Pair", "entity.name.type.taipan");
  expectScope("unsafe:", "unsafe", "keyword.control.flow.taipan");
  expectScope("struct Tile[T, comptime N: i64]:", "comptime", "keyword.control.flow.taipan");
  expectScope("comptime size: auto = 3", "comptime", "keyword.control.flow.taipan");
  expectScope("p: i32* = &value", "&", "keyword.operator.bitwise.taipan");
  expectScope("*pointer = 1", "*", "keyword.operator.arithmetic.taipan");
});

test("source module import, from and aliases tokenize", () => {
  for (const word of ["import", "from", "as"])
    expectScope(`from geometry import Point as P`, word, "keyword.control.import.taipan");
  expectScope("import pkg.geometry as geo", "import", "keyword.control.import.taipan");
  expectScope('import c "native.h" as c', "native.h", "string.quoted.double.taipan");
});

test("branch, loop and logical operators", () => {
  for (const keyword of ["if", "elif", "else"])
    expectScope(`${keyword} flag:`, keyword, "keyword.control.conditional.taipan");
  for (const keyword of ["for", "while", "in", "break", "continue"])
    expectScope(`${keyword} index`, keyword, "keyword.control.loop.taipan");
  for (const keyword of ["and", "or", "not"])
    expectScope(`True ${keyword} False`, keyword, "keyword.operator.logical.taipan");
  expectScope("return True", "return", "keyword.control.flow.taipan");
  expectScope("return True", "True", "constant.language.boolean.taipan");
});

test("calls, integers and complete arrow tokens", () => {
  for (const name of ["print", "Print", "range", "len", "bin", "oct", "hex"])
    expectScope(`${name}(42)`, name, "support.function.builtin.taipan");
  expectScope("buffer.write(0, 255)", "write", "entity.name.function.call.taipan");
  expectScope("x: i32 = -42", "42", "constant.numeric.integer.taipan");
  expectScope("def f() -> None:", "->", "keyword.operator.type.taipan");
  const arrow = grammar.tokenizeLine("def f() -> None:", textmate.INITIAL).tokens
    .find((token) => token.scopes.includes("keyword.operator.type.taipan"));
  assert.equal("def f() -> None:".slice(arrow.startIndex, arrow.endIndex), "->");
  expectScope("a == b", "==", "keyword.operator.comparison.taipan");
  for (const op of ["!=", "<=", ">="]) {
    const line = `a ${op} b`;
    const token = grammar.tokenizeLine(line, textmate.INITIAL).tokens
      .find((item) => item.scopes.includes("keyword.operator.comparison.taipan"));
    assert.ok(token, op);
    assert.equal(line.slice(token.startIndex, token.endIndex), op);
  }
});

test("floating literals include decimal and exponent forms", () => {
  for (const number of ["1.25", ".5", "1.", "1e3", "1.e-3", ".5E+2"])
    expectScope(`x: auto = ${number}`, number, "constant.numeric.float.taipan");
  expectScope("print(s[::-1])", "[", "punctuation.section.brackets.begin.taipan");
});

test("integer and bitwise operators remain complete tokens", () => {
  for (const [scope, operators] of [
    ["keyword.operator.bitwise.taipan", ["&", "|", "^", "~", "<<", ">>"]],
    ["keyword.operator.arithmetic.taipan", ["//", "%"]]
  ]) for (const op of operators) {
    const line = op === "~" ? "~value" : `a ${op} b`;
    const token = grammar.tokenizeLine(line, textmate.INITIAL).tokens
      .find((item) => item.scopes.includes(scope));
    assert.ok(token, op);
    assert.equal(line.slice(token.startIndex, token.endIndex), op);
  }
});

test("strings isolate comments and recognize only the supported escapes", () => {
  const line = String.raw`print("# if \0 \" \\ \n \r \t") # actual comment`;
  expectScope(line, "# if", "string.quoted.double.taipan");
  for (const escape of [String.raw`\0`, String.raw`\"`, String.raw`\\`, String.raw`\n`, String.raw`\r`, String.raw`\t`])
    expectScope(line, escape, "constant.character.escape.taipan");
  expectScope(line, "# actual comment", "comment.line.number-sign.taipan");
  expectScope(String.raw`print("\q")`, String.raw`\q`, "invalid.illegal.escape.taipan");
  assert.ok(scopesAt(line, "# if").every((scope) => !scope.startsWith("comment.")));
});

test("unterminated strings do not color the next line as a string", () => {
  const previous = grammar.tokenizeLine('print("unfinished', textmate.INITIAL);
  assert.ok(scopesAt("return 1", "return", previous.ruleStack).includes("keyword.control.flow.taipan"));
});

test("comments suppress keywords; unsupported spellings are not invented", () => {
  expectScope("# struct Point: return 1", "struct", "comment.line.number-sign.taipan");
  for (const word of ["class", "protocol", "void", "except", "finally"])
    assert.deepEqual(scopesAt(word, word), ["source.taipan"]);
  assert.ok(scopesAt("if_flag = 1", "if_flag").every((scope) => !scope.startsWith("keyword.")));
});

test("editor configuration follows indentation and quote literals", () => {
  const increase = new RegExp(configuration.indentationRules.increaseIndentPattern);
  const decrease = new RegExp(configuration.indentationRules.decreaseIndentPattern);
  for (const header of ["def f() -> None:", "struct Point:", "proto P:", "enum Message:", "match value:", "case Message.Text(text):", "unsafe:", "comptime:", "if True: # body", "else:", "for i in range(3):"])
    assert.ok(increase.test(header), header);
  assert.ok(!increase.test('# comment:'));
  assert.ok(!increase.test('print("text:")'));
  assert.ok(decrease.test("    elif flag:"));
  assert.ok(decrease.test("    else:"));
  assert.ok(!decrease.test("    else_value = 1"));
  assert.ok(configuration.autoClosingPairs.some((pair) => pair.open === "'"));
  assert.equal(configuration.comments.lineComment, "#");
});

test("the complete example tokenizes through real Oniguruma", async () => {
  const fixture = await readFile(resolve(here, "fixtures/highlighting.tp"), "utf8");
  let state = textmate.INITIAL;
  const observed = new Set();
  for (const line of fixture.split(/\r?\n/)) {
    const result = grammar.tokenizeLine(line, state);
    state = result.ruleStack;
    for (const token of result.tokens) for (const scope of token.scopes) observed.add(scope);
  }
  for (const scope of ["entity.name.function.attribute.taipan", "storage.type.taipan",
    "keyword.control.loop.taipan", "string.quoted.double.taipan", "support.type.builtin.taipan"])
    assert.ok(observed.has(scope), scope);
});

test("char literals isolate quotes, comments and supported escapes", () => {
  expectScope("symbol: char = '#' # comment", "'#", "string.quoted.single.taipan");
  expectScope("symbol: char = '가'", "가", "string.quoted.single.taipan");
  expectScope(String.raw`symbol: char = '\''`, String.raw`\'`, "constant.character.escape.taipan");
  expectScope(String.raw`symbol: char = '\n'`, String.raw`\n`, "constant.character.escape.taipan");
  expectScope(String.raw`symbol: char = '\q'`, String.raw`\q`, "invalid.illegal.escape.taipan");
  expectScope("symbol: char = '#' # comment", "# comment", "comment.line.number-sign.taipan");
  const previous = grammar.tokenizeLine("print('unfinished", textmate.INITIAL);
  assert.ok(scopesAt("return 1", "return", previous.ruleStack).includes("keyword.control.flow.taipan"));
});
