#!/usr/bin/env python3
# A tiny language server for the remote tests (docs/remote.md, phase 3): JSON-RPC over stdio with
# Content-Length framing. It answers initialize, publishes one diagnostic per opened file (its
# message names the URI it was given), answers definition / references with places in the same
# folder (file:/// URIs of this machine), rename / formatting with edits, and logs every message it
# got to $FAKE_LSP_LOG (default ~/.fake-lsp.log). No network, nothing outside its folder.
import json
import os
import sys

LOG = os.environ.get("FAKE_LSP_LOG", os.path.expanduser("~/.fake-lsp.log"))


def log(message):
    with open(LOG, "a") as f:
        f.write(json.dumps(message) + "\n")


def send(message):
    body = json.dumps(message).encode()
    sys.stdout.buffer.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
    sys.stdout.buffer.flush()


def read():
    length = 0
    while True:
        line = sys.stdin.buffer.readline()
        if not line:
            return None
        line = line.strip()
        if not line:
            break
        if line.lower().startswith(b"content-length:"):
            length = int(line.split(b":")[1])
    return json.loads(sys.stdin.buffer.read(length))


def sibling(uri, name):
    return uri.rsplit("/", 1)[0] + "/" + name


sys.stderr.write("fake-lsp: started in %s\n" % os.getcwd())
sys.stderr.flush()
while True:
    m = read()
    if m is None:
        break
    log(m)
    method = m.get("method")
    if method == "initialize":
        send({"jsonrpc": "2.0", "id": m["id"], "result": {
            "capabilities": {"textDocumentSync": 1, "definitionProvider": True, "referencesProvider": True,
                             "renameProvider": True, "documentFormattingProvider": True, "hoverProvider": True,
                             "positionEncoding": "utf-8"},
            "serverInfo": {"name": "fake-lsp", "version": "1.0"}}})
    elif method == "textDocument/didOpen":
        uri = m["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "method": "textDocument/publishDiagnostics", "params": {
            "uri": uri, "diagnostics": [{
                "range": {"start": {"line": 0, "character": 0}, "end": {"line": 0, "character": 7}},
                "severity": 1, "source": "fake-lsp", "message": "unused package (seen as %s)" % uri}]}})
    elif method == "textDocument/definition":
        uri = m["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "id": m["id"], "result": [
            {"uri": sibling(uri, "util.go"), "range": {"start": {"line": 2, "character": 5}, "end": {"line": 2, "character": 10}}}]})
    elif method == "textDocument/references":
        uri = m["params"]["textDocument"]["uri"]
        send({"jsonrpc": "2.0", "id": m["id"], "result": [
            {"uri": uri, "range": {"start": {"line": 4, "character": 1}, "end": {"line": 4, "character": 6}}},
            {"uri": sibling(uri, "util.go"), "range": {"start": {"line": 2, "character": 5}, "end": {"line": 2, "character": 10}}}]})
    elif method == "textDocument/rename":
        uri = m["params"]["textDocument"]["uri"]
        name = m["params"]["newName"]
        send({"jsonrpc": "2.0", "id": m["id"], "result": {"changes": {
            sibling(uri, "util.go"): [{"range": {"start": {"line": 2, "character": 5}, "end": {"line": 2, "character": 10}}, "newText": name}]}}})
    elif method == "textDocument/formatting":
        send({"jsonrpc": "2.0", "id": m["id"], "result": []})
    elif method == "textDocument/hover":
        send({"jsonrpc": "2.0", "id": m["id"], "result": {"contents": {"kind": "markdown", "value": "fake-lsp hover"}}})
    elif method == "shutdown":
        send({"jsonrpc": "2.0", "id": m["id"], "result": None})
    elif method == "exit":
        break
    elif "id" in m:
        send({"jsonrpc": "2.0", "id": m["id"], "result": None})
