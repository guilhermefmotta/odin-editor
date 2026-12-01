#!/usr/bin/env python3
"""Fake Claude Code transcripts for the session-loading benchmark.

Writes <home>/.claude/projects/<slug>/<id>.jsonl (and <id>/subagents/agent-*.jsonl)
for a project folder: many small sessions and a few huge ones (hundreds of turns,
tool calls, big diffs and code blocks, subagents). Never point it at a real home.

  gen_fake_sessions.py --home /tmp/sesx/home --project /tmp/sesx/proj \
      [--sessions 200] [--huge 3] [--huge-mb 20]
"""
import argparse
import json
import os
import random
import re
import uuid
from datetime import datetime, timedelta, timezone

WORDS = ("alpha beta gamma delta value item index buffer render layout widget model parser "
         "config option thread worker cache entry block chunk frame scroll window panel list "
         "table column row header footer source target result status update refresh").split()


def words(rng, n):
    return " ".join(rng.choice(WORDS) for _ in range(n))


def code(rng, lines):
    out = []
    for i in range(lines):
        indent = "\t" * rng.randint(0, 3)
        kind = rng.randint(0, 5)
        if kind == 0:
            out.append(f"{indent}// {words(rng, 8)}")
        elif kind == 1:
            out.append(f"{indent}int {rng.choice(WORDS)}_{i} = {rng.choice(WORDS)}({rng.randint(0, 999)});")
        elif kind == 2:
            out.append(f"{indent}if ({rng.choice(WORDS)} > {rng.randint(0, 99)}) {{")
        elif kind == 3:
            out.append(f"{indent}}}")
        elif kind == 4:
            out.append(f"{indent}return {rng.choice(WORDS)}.{rng.choice(WORDS)}();")
        else:
            out.append(f"{indent}std::string s = \"{words(rng, 5)}\";")
    return "\n".join(out)


def markdown(rng, big):
    parts = [f"## {words(rng, 3).title()}", words(rng, 40), ""]
    for _ in range(rng.randint(2, 6)):
        parts.append(f"- **{rng.choice(WORDS)}**: {words(rng, 12)} `src/{rng.choice(WORDS)}.cpp:{rng.randint(1, 400)}`")
    parts.append("")
    if big or rng.random() < 0.4:
        parts.append("```cpp\n" + code(rng, rng.randint(20, 120 if big else 40)) + "\n```")
    if rng.random() < 0.3:
        parts.append("| name | value | note |\n|---|---|---|")
        for _ in range(rng.randint(3, 10)):
            parts.append(f"| {rng.choice(WORDS)} | {rng.randint(0, 9999)} | {words(rng, 4)} |")
    parts.append(words(rng, 30))
    return "\n".join(parts)


class Writer:
    def __init__(self, path, session, cwd, start, rng, sidechain=False, agent_id=None):
        self.f = open(path, "w", encoding="utf-8")
        self.session, self.cwd, self.t, self.rng = session, cwd, start, rng
        self.parent = None
        self.sidechain, self.agent_id = sidechain, agent_id

    def line(self, obj):
        self.t += timedelta(seconds=self.rng.randint(1, 20))
        u = str(uuid.UUID(int=self.rng.getrandbits(128)))
        base = {"parentUuid": self.parent, "isSidechain": self.sidechain, "userType": "external", "cwd": self.cwd,
                "sessionId": self.session, "version": "2.0.50", "gitBranch": "main"}
        if self.agent_id:
            base["agentId"] = self.agent_id
        base.update(obj)
        base["uuid"] = u
        base["timestamp"] = self.t.strftime("%Y-%m-%dT%H:%M:%S.") + f"{self.t.microsecond // 1000:03d}Z"
        self.parent = u
        self.f.write(json.dumps(base, ensure_ascii=False) + "\n")

    def user(self, text):
        self.line({"type": "user", "message": {"role": "user", "content": text}})

    def assistant(self, block, msg_id):
        self.line({"type": "assistant", "requestId": "req_" + msg_id[4:],
                   "message": {"id": msg_id, "type": "message", "role": "assistant", "model": "claude-model",
                               "content": [block], "stop_reason": None,
                               "usage": {"input_tokens": 10, "output_tokens": 200}}})

    def result(self, tool_id, content, extra=None):
        obj = {"type": "user", "message": {"role": "user", "content": [
            {"tool_use_id": tool_id, "type": "tool_result", "content": content}]}}
        if extra is not None:
            obj["toolUseResult"] = extra
        self.line(obj)

    def close(self):
        self.f.close()


def tool_turn(w, rng, cwd, big, subagent_dir=None):
    msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    kind = rng.choice(["Read", "Edit", "Bash", "Grep", "Write", "Edit", "Read"])
    tid = "toolu_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    path = f"{cwd}/src/{rng.choice(WORDS)}/{rng.choice(WORDS)}.cpp"
    if kind == "Read":
        w.assistant({"type": "tool_use", "id": tid, "name": "Read", "input": {"file_path": path}}, msg)
        body = code(rng, rng.randint(50, 400 if big else 100))
        numbered = "\n".join(f"{i + 1:>6}→{l}" for i, l in enumerate(body.split("\n")))
        w.result(tid, numbered, {"type": "text", "file": {"filePath": path, "content": body, "numLines": body.count("\n") + 1}})
    elif kind == "Edit":
        old = code(rng, rng.randint(3, 30 if big else 10))
        new = code(rng, rng.randint(3, 40 if big else 12))
        w.assistant({"type": "tool_use", "id": tid, "name": "Edit", "input": {"file_path": path, "old_string": old, "new_string": new}}, msg)
        original = code(rng, rng.randint(100, 800 if big else 150))
        hunk = {"oldStart": 10, "oldLines": old.count("\n") + 1, "newStart": 10, "newLines": new.count("\n") + 1,
                "lines": ["-" + l for l in old.split("\n")] + ["+" + l for l in new.split("\n")]}
        w.result(tid, f"The file {path} has been updated.", {"filePath": path, "oldString": old, "newString": new,
                                                             "originalFile": original, "structuredPatch": [hunk], "userModified": False})
    elif kind == "Write":
        content = code(rng, rng.randint(30, 300 if big else 60))
        w.assistant({"type": "tool_use", "id": tid, "name": "Write", "input": {"file_path": path, "content": content}}, msg)
        w.result(tid, f"File created successfully at: {path}", {"type": "create", "filePath": path, "content": content, "structuredPatch": []})
    elif kind == "Bash":
        cmd = rng.choice(["cmake --build build -j10", "git status --short", "ctest --output-on-failure", "ls -la src", "git diff --stat"])
        w.assistant({"type": "tool_use", "id": tid, "name": "Bash", "input": {"command": cmd, "description": words(rng, 4)}}, msg)
        out = "\n".join(f"[{i}/{200}] Building CXX object src/{rng.choice(WORDS)}.cpp.o" for i in range(rng.randint(5, 200 if big else 30)))
        w.result(tid, out, {"stdout": out, "stderr": "", "interrupted": False, "isImage": False})
    else:
        pat = rng.choice(WORDS)
        w.assistant({"type": "tool_use", "id": tid, "name": "Grep", "input": {"pattern": pat, "path": cwd + "/src"}}, msg)
        out = "\n".join(f"src/{rng.choice(WORDS)}.cpp:{rng.randint(1, 900)}:  {words(rng, 6)}" for _ in range(rng.randint(3, 60)))
        w.result(tid, out, {"mode": "content", "numFiles": 9, "content": out})


def agent_turn(w, rng, cwd, session_dir, n):
    msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    tid = "toolu_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    task = words(rng, 6)
    w.assistant({"type": "tool_use", "id": tid, "name": "Task",
                 "input": {"description": task, "prompt": words(rng, 60), "subagent_type": "general-purpose"}}, msg)
    agent_id = uuid.UUID(int=rng.getrandbits(128)).hex[:8]
    sub_dir = os.path.join(session_dir, "subagents")
    os.makedirs(sub_dir, exist_ok=True)
    sw = Writer(os.path.join(sub_dir, f"agent-{agent_id}.jsonl"), w.session, cwd, w.t, rng, sidechain=True, agent_id=agent_id)
    sw.user(words(rng, 60))
    for _ in range(n):
        tool_turn(sw, rng, cwd, False)
    m2 = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
    report = markdown(rng, False)
    sw.assistant({"type": "text", "text": report}, m2)
    sw.close()
    w.result(tid, [{"type": "text", "text": report}], {"status": "completed", "prompt": task, "agentId": agent_id,
                                                       "content": [{"type": "text", "text": report}], "totalDurationMs": 51234,
                                                       "totalTokens": 21400, "totalToolUseCount": n})


def session(path, sid, cwd, start, rng, turns, big, target_bytes=0):
    w = Writer(path, sid, cwd, start, rng)
    session_dir = path[:-len(".jsonl")]
    t = 0
    while True:
        w.user(("Please " if t == 0 else "") + words(rng, rng.randint(8, 40)))
        for _ in range(rng.randint(0, 2)):
            msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
            w.assistant({"type": "thinking", "thinking": words(rng, 60), "signature": "x" * 40}, msg)
        for _ in range(rng.randint(1, 8 if big else 4)):
            tool_turn(w, rng, cwd, big)
        if big and rng.random() < 0.08:
            agent_turn(w, rng, cwd, session_dir, rng.randint(5, 30))
        msg = "msg_" + uuid.UUID(int=rng.getrandbits(128)).hex[:24]
        w.assistant({"type": "text", "text": markdown(rng, big)}, msg)
        t += 1
        if target_bytes:
            if w.f.tell() >= target_bytes and t >= turns:
                break
        elif t >= turns:
            break
    w.close()
    return t


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--home", required=True)
    ap.add_argument("--project", required=True)
    ap.add_argument("--sessions", type=int, default=200)
    ap.add_argument("--huge", type=int, default=3)
    ap.add_argument("--huge-mb", type=float, default=20)
    ap.add_argument("--seed", type=int, default=7)
    a = ap.parse_args()
    if not a.home.startswith("/tmp/"):
        raise SystemExit("refusing: --home must be under /tmp")
    rng = random.Random(a.seed)
    cwd = os.path.realpath(a.project)
    os.makedirs(cwd, exist_ok=True)
    slug = re.sub(r"[^A-Za-z0-9]", "-", cwd)
    out = os.path.join(a.home, ".claude", "projects", slug)
    os.makedirs(out, exist_ok=True)
    now = datetime.now(timezone.utc)
    for i in range(a.sessions):
        sid = str(uuid.UUID(int=rng.getrandbits(128)))
        start = now - timedelta(hours=i * 7 + 1)
        path = os.path.join(out, sid + ".jsonl")
        if i < a.huge:
            n = session(path, sid, cwd, start, rng, 500, True, int(a.huge_mb * 1024 * 1024))
        else:
            n = session(path, sid, cwd, start, rng, rng.randint(2, 30), False)
        ts = (start + timedelta(minutes=30)).timestamp() if i >= a.huge else (now - timedelta(minutes=i + 1)).timestamp()
        os.utime(path, (ts, ts))
        print(f"{sid} {n} turns {os.path.getsize(path) / 1e6:.1f} MB" if i < a.huge else "", end="\n" if i < a.huge else "")
    print(f"\n{a.sessions} sessions in {out}")


if __name__ == "__main__":
    main()
