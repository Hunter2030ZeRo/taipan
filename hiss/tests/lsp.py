"""Exercise the built Hiss and Fang over actual LSP frames, without LLVM."""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def send(method, params=None, request=None):
    message = dict(jsonrpc="2.0", method=method, params=params or {})
    if request is not None:
        message["id"] = request
    body = json.dumps(message, ensure_ascii=False).encode()
    proc.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
    proc.stdin.flush()


def receive():
    header = proc.stdout.readline()
    assert header.startswith(b"Content-Length:"), header
    assert proc.stdout.readline() == b"\r\n"
    return json.loads(proc.stdout.read(int(header.split()[1])))


def diagnostics(uri, version):
    notice = receive()
    assert notice["method"] == "textDocument/publishDiagnostics", notice
    params = notice["params"]
    assert (params["uri"], params["version"]) == (uri, version), params
    return params["diagnostics"]


def query(method, line=0, character=0, *, error=False, **params):
    send("textDocument/" + method, dict(textDocument=dict(uri=main),
         position=dict(line=line, character=character), options=dict(insertSpaces=True, tabSize=4), **params), "query")
    response = receive()
    assert response.get("id") == "query", response
    if error:
        assert "error" in response, response
        return response["error"]
    assert "result" in response, response
    return response["result"]


def opened(uri, text):
    send("textDocument/didOpen", dict(textDocument=dict(uri=uri, version=1, languageId="taipan", text=text)))
    assert diagnostics(uri, 1) == []


def changed(uri, version, text):
    send("textDocument/didChange", dict(textDocument=dict(uri=uri, version=version),
                                          contentChanges=[dict(text=text)]))


with tempfile.TemporaryDirectory(prefix="fang test ") as folder:
    root = Path(folder)
    (root / "src").mkdir()
    (root / "Hiss.toml").write_text('[build]\nmodule-paths = ["library"]\n')
    main = (root / "src/테스트.tp").as_uri()
    lib = (root / "library/helper.tp").as_uri()
    env = {**os.environ, "HISS_FANG": sys.argv[2]}
    proc = subprocess.Popen([sys.argv[1], "lsp", "--stdio"], cwd=root / "src", env=env,
                            stdin=subprocess.PIPE, stdout=subprocess.PIPE)
    try:
        send("initialize", dict(capabilities={}), 0)
        response = receive()
        assert response["result"]["capabilities"]["positionEncoding"] == "utf-16"
        caps = response["result"]["capabilities"]
        assert caps["renameProvider"]["prepareProvider"] and caps["referencesProvider"]
        types = caps["semanticTokensProvider"]["legend"]["tokenTypes"]
        assert caps["semanticTokensProvider"]["full"] and "codeLensProvider" in caps
        send("initialized")
        opened(lib, "def double(n: i32) -> i32:\n    return n + n\n")
        source = "from helper import double\ndef main() -> None:\n    x:auto=double(3)\n    print(x)\n"
        opened(main, source)
        assert query("hover", 3, 10)["contents"]["value"] == "x: i32"
        assert query("definition", 3, 10)["range"]["start"] == dict(line=2, character=4)
        target = query("definition", 2, 12)
        assert target["uri"] == lib and target["range"]["start"] == dict(line=0, character=4)
        assert "x: auto = double(3)" in query("formatting")[0]["newText"]
        assert "x" in {x["label"] for x in query("completion", 3, 10)}
        other = root / "src/closed.tp"
        other.write_text("from helper import double as twice\ndef other() -> i32:\n    return twice(3)\n")
        refs = query("references", 2, 12, context=dict(includeDeclaration=True))
        assert len(refs) == 6 and {ref["uri"] for ref in refs} == {lib, main, other.as_uri()}, refs
        assert len(query("references", 2, 12, context=dict(includeDeclaration=False))) == 5
        assert query("prepareRename", 2, 12)["placeholder"] == "double"
        edits = query("rename", 2, 12, newName="scaled")["changes"]
        assert {uri: len(items) for uri, items in edits.items()} == {main: 2, lib: 1, other.as_uri(): 1}
        assert edits[other.as_uri()][0]["range"]["start"] == dict(line=0, character=19)
        assert other.read_text().startswith("from helper import double as twice")
        other.unlink()
        assert query("prepareRename", 1, 5) is None
        assert len(query("rename", 3, 10, newName="value")["changes"][main]) == 2
        for invalid in ("for", "bad name", "1bad"):
            query("rename", 3, 10, newName=invalid, error=True)
        data = query("semanticTokens/full")["data"]
        line = column = 0
        tokens = {}
        for dl, dc, length, kind, mods in zip(*[iter(data)] * 5):
            line += dl
            column = dc if dl else column + dc
            tokens[line, column] = (types[kind], length, mods)
        assert tokens[2, 4] == ("variable", 1, 1) and tokens[2, 11] == ("function", 6, 0), tokens
        changed(lib, 2, "def double(n: i64) -> i64:\n    return n + n\n")
        assert diagnostics(lib, 2) == []
        assert diagnostics(main, 1) == []
        assert query("hover", 3, 10)["contents"]["value"] == "x: i64"
        changed(main, 2, 'def main() -> None:\n    print("한😀" + missing)\n')
        error = diagnostics(main, 2)[0]
        assert "missing" in error["message"] and error["severity"] == 1, error
        assert error["range"]["start"] == dict(line=1, character=18), error
        changed(main, 3, "def main() -> None:\n    unused: i32 = 3\n")
        warning = diagnostics(main, 3)[0]
        assert warning["severity"] == 2 and warning["code"] == "TP1001", warning
        changed(main, 4, "struct Point:\n    x: i32\n\ndef main() -> None:\n    p: auto = Point(1)\n    p.\n")
        assert diagnostics(main, 4)[0]["code"] == "parse"
        assert "x" in {x["label"] for x in query("completion", 5, 6)}
        changed(main, 5, "struct Point:\n    x: i32\n    def get(self) -> i32:\n        return self.x\n"
                "@ensures(result == n)\ndef identity(n: i32) -> i32:\n    return n\n"
                "def main() -> None:\n    p: Point = Point(x=3)\n    p.x = 3\n    print(p.get())\n")
        assert diagnostics(main, 5) == []
        assert len(query("rename", 1, 4, newName="coord")["changes"][main]) == 4
        assert len(query("rename", 5, 14, newName="arg")["changes"][main]) == 3
        lens, = query("codeLens")
        assert lens["command"]["command"] == "taipan.verifyContract"
        assert lens["command"]["arguments"] == [main, "identity", 5]
        changed(main, 6, "enum Event:\n    Data(value: i32)\n    End\n"
                "def identity[T](value: T) -> T:\n    return value\n"
                "def main() -> None:\n    event: Event = Event.Data(identity[i32](1))\n"
                "    match event:\n        case Event.Data(value):\n            print(value)\n"
                "        case Event.End:\n            print(0)\n")
        assert diagnostics(main, 6) == []
        assert len(query("rename", 1, 6, newName="Item")["changes"][main]) == 3
        assert len(query("rename", 3, 6, newName="keep")["changes"][main]) == 2
        changed(main, 7, 'def main() -> None:\n    x: str = "x"\n    y: str = "y"\n'
                '    print("한😀" + x + y)\n')
        assert diagnostics(main, 7) == []
        query("rename", 1, 4, newName="y", error=True)
        assert query("references", 1, 4, context=dict(includeDeclaration=False))[0]["range"]["start"] == dict(line=3, character=18)
        changed(main, 8, "import helper as lib\ndef run() -> i64:\n    return lib.double(3)\n")
        assert diagnostics(main, 8) == []
        assert len(query("rename", 2, 12, newName="tools")["changes"][main]) == 2
        changed(main, 9, "from helper import double as twice\ndef run() -> i64:\n    return twice(3)\n")
        assert diagnostics(main, 9) == []
        edits = query("rename", 2, 12, newName="two")["changes"]
        assert list(edits) == [main] and len(edits[main]) == 2
        changed(main, 10, source)
        changed(main, 9, "def broken")
        assert diagnostics(main, 10) == []
        send("textDocument/didClose", dict(textDocument=dict(uri=main)))
        assert diagnostics(main, 10) == []
        send("shutdown", request=9)
        assert receive()["result"] is None
        send("exit")
        assert proc.wait(timeout=5) == 0
        assert not list(root.rglob("*.tp"))
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
