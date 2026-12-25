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


def query(method, line=0, character=0):
    send("textDocument/" + method, dict(textDocument=dict(uri=main),
         position=dict(line=line, character=character), options=dict(insertSpaces=True, tabSize=4)), "query")
    response = receive()
    assert response.get("id") == "query" and "result" in response, response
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
        changed(main, 6, source)
        changed(main, 5, "def broken")
        assert diagnostics(main, 6) == []
        send("textDocument/didClose", dict(textDocument=dict(uri=main)))
        assert diagnostics(main, 6) == []
        send("shutdown", request=9)
        assert receive()["result"] is None
        send("exit")
        assert proc.wait(timeout=5) == 0
        assert not list(root.rglob("*.tp"))
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
