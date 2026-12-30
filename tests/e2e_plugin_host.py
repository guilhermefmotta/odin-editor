#!/usr/bin/env python3
"""End to end: the editor with odin-plugin-host and real plugins (docs/plans/plugins.md, P3).

  python3 tests/e2e_plugin_host.py <build dir> [--shots <folder>]

A temporary HOME, no engine CLIs (a PATH of fakes), EDITOR_RUN drives the window. Takes about a minute.
"""
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.abspath(sys.argv[1])
SHOTS = os.path.abspath(sys.argv[sys.argv.index("--shots") + 1]) if "--shots" in sys.argv else None
EXE = ".exe" if os.name == "nt" else ""
failures = []


def check(name, ok, output=""):
    print(("ok      " if ok else "FAILED  ") + name)
    if not ok:
        failures.append(name)
        if output:
            print("\n".join("    " + l for l in output.splitlines() if "[plugin" in l)[-3000:])


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def plugin(base, name, code, permissions="", commands=()):
    declared = ", ".join('{ id = "t.%s.%s", title = "T: %s" }' % (name, c, c) for c in commands)
    write(f"{base}/{name}/odin-plugin.toml",
          f'id = "t.{name}"\nname = "{name}"\nversion = "1.0.0"\nmain = "main.lua"\npermissions = [{permissions}]\n'
          f"[contributes]\ncommands = [{declared}]\n")
    write(f"{base}/{name}/main.lua", code)
    return f"{base}/{name}"


def run(tmp, plugins, steps, during=None, env=None):
    home = tempfile.mkdtemp(dir=tmp)
    e = {k: v for k, v in os.environ.items() if not k.startswith(("CLAUDE", "ODIN_", "EDITOR_"))}
    e.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", APPDATA=home, ODIN_NO_CRASH_UPLOAD="1",
             ODIN_CLAUDE_CMD=ROOT + "/tests/fakes/fake_claude.py", PATH=tmp + "/bin" + os.pathsep + os.environ["PATH"],
             EDITOR_FRAMES="120", EDITOR_RUN=",".join(["open:" + tmp + "/ws", "pause:1500"] + steps))
    e.update(env or {})
    args = [BUILD + "/odin-editor" + EXE]
    for p in plugins:
        args += ["--plugin-dev", p]
    p = subprocess.Popen(args, env=e, cwd=tmp + "/ws", stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    lines = []

    def read():
        for raw in p.stdout:
            line = raw.decode(errors="replace").rstrip()
            lines.append(line)
            if during:
                during(line)

    t = threading.Thread(target=read)
    t.start()
    try:
        p.wait(timeout=90)
    except subprocess.TimeoutExpired:
        p.kill()
        failures.append("the editor did not end")
    t.join()
    out = "\n".join(lines)
    if p.returncode != 0:
        check(f"the editor ends well (code {p.returncode})", False, out + "\n".join(lines[-20:]))
    return out


def main():
    tmp = os.path.realpath(tempfile.mkdtemp(prefix="odin-e2e-plugins-"))
    try:
        os.makedirs(tmp + "/bin")
        for cli in ("claude", "codex", "gemini", "codex-acp", "kiro-cli", "opencode", "agy"):
            write(f"{tmp}/bin/{cli}", "#!/bin/sh\nexit 1\n")
            os.chmod(f"{tmp}/bin/{cli}", 0o755)
        write(tmp + "/ws/notes.txt", "one two three\nTODO four\n")
        write(tmp + "/ws/src/a.txt", "needle here\n")
        write(tmp + "/secret.txt", "secret")
        os.symlink(tmp, tmp + "/ws/out")
        samples = [f"{ROOT}/sdk/samples/{s}" for s in ("word-count", "quick-search", "save-watch")]

        # the samples: commands in the palette that return, a status item, the on-save handler
        out = run(tmp, samples, [
            "file:" + tmp + "/ws/notes.txt", "pause:300", "plugins:dump",
            "plugins:invoke:odin-samples.quick-search.find:query=needle;first=yes", "pause:800",
            "plugins:invoke:odin-samples.quick-search.find:query=needle", "pause:800", "plugins:dialog", "plugins:pick:0", "pause:300",
            "plugins:invoke:odin-samples.word-count.count", "pause:300", "plugins:modal:OK", "pause:300",
            "cursor:1:1", "file.save", "pause:800", "plugins:dump"])
        check("three samples loaded", len(re.findall(r"\[plugins\] plugin odin-samples\S+ loaded", out)) >= 6, out)
        check("a command in the palette", 'command odin-samples.word-count.count "Word Count: Count Words in the Document"' in out
              and "of odin-samples.word-count, in palette 1" in out, out)
        check("a command returns its result", re.search(r'invoke odin-samples.quick-search.find -> ok \{.*src/a.txt', out) is not None, out)
        check("a quick pick is answered", "dialog quickpick of odin-samples.quick-search" in out
              and len(re.findall(r"invoke odin-samples.quick-search.find -> ok \{", out)) == 2, out)
        check("a modal is answered", re.search(r'invoke odin-samples.word-count.count -> ok \{.*"words":5', out) is not None, out)
        check("a status item shows", re.search(r"\[plugins\] status odin-samples.word-count\S*count=.*words", out) is not None, out)
        check("the file_saved handler ran", re.search(r"save-watch info: saved \S*notes.txt \(3 lines, save #1\): 0 trailing, 1 TODO", out) is not None, out)

        # a bad plugin stops alone; the editor refuses what was not granted
        base = tmp + "/plugins"
        good = plugin(base, "good", 'odin.commands.register("t.good.ping", function() return "pong" end)', commands=["ping"])
        loop = plugin(base, "loop", 'odin.commands.register("t.loop.go", function() while true do pcall(string.find, ("a"):rep(40), ("a-"):rep(40) .. "b") end end)')
        reach = plugin(base, "reach", '''odin.commands.register("t.reach.go", function()
	local r = {}
	for i, p in ipairs({ "notes.txt", "../secret.txt", "out/secret.txt", "out/../notes.txt", "%s/secret.txt" }) do
		local ok, v = pcall(odin.workspace.read, p)
		r[i] = ok
	end
	r[6] = pcall(odin.workspace.write, "out/written.txt", "x")
	return r
end)''' % tmp, '"fs:workspace"')
        noperm = plugin(base, "noperm", '''odin.commands.register("t.noperm.go", function()
	local doc = odin.editor.active({ text = true })
	local sel = odin.editor.selections()[1]
	return { read = pcall(odin.workspace.read, "notes.txt"), doc = doc.text ~= nil, name = doc.name, sel = sel.text ~= nil }
end)''')
        out = run(tmp, [good, loop, reach, noperm], [
            "file:" + tmp + "/ws/notes.txt", "pause:300",
            "plugins:invoke:t.reach.go", "plugins:invoke:t.noperm.go", "pause:500",
            "plugins:invoke:t.loop.go", "pause:2000", "plugins:dump", "plugins:invoke:t.good.ping", "pause:500"],
            env={"ODIN_PLUGIN_TIME_MS": "500"})
        check("only the workspace is reached", "invoke t.reach.go -> ok [true,false,false,true,false,false]" in out and not os.path.exists(tmp + "/written.txt"), out)
        check("no text without a permission", re.search(r'invoke t.noperm.go -> ok .*"doc":false', out) is not None and '"sel":false' in out
              and '"read":false' in out and '"name":"notes.txt"' in out, out)
        check("the looping plugin stopped", re.search(r"plugin t.loop failed: .*time budget", out) is not None, out)
        check("the other one goes on", 'invoke t.good.ping -> ok "pong"' in out and "plugin t.good loaded" in out, out)

        # a plugin stuck in one C call: the host ends, the others come back without it
        stuck = plugin(base, "stuck", 'odin.commands.register("t.stuck.go", function() local s = "x=1 " for i = 1, 26 do s = s .. s end load(s) end)')
        out = run(tmp, [good, stuck], ["plugins:invoke:t.stuck.go", "pause:6000", "plugins:dump", "plugins:invoke:t.good.ping", "pause:500"],
                  env={"ODIN_PLUGIN_TIME_MS": "300", "ODIN_PLUGIN_MEMORY_MB": "2000"})
        check("a stuck plugin stays off", re.search(r"plugin t.stuck failed: .*stuck in one call", out) is not None, out)
        check("the others come back, no crash counted", 'invoke t.good.ping -> ok "pong"' in out and re.search(r"host running, pid \d+, crashes 0", out) is not None, out)

        # an editor command needs the permission `commands`; some are never for a plugin; titles stay private
        cmds = """odin.commands.register("t.%s.go", function()
	local r = {}
	for i, c in ipairs({ "t.%s.own", "view.sidebar", "plugins.open", "t.good.ping" }) do
		local ok, v = pcall(odin.commands.execute, c)
		r[i] = ok
	end
	return r
end)
odin.commands.register("t.%s.own", function() return 1 end)
for _, k in ipairs({ "activity_changed", "session_started", "workspace_switched" }) do
	odin.events.on(k, function() odin.log.info("heard " .. k) end)
end"""
        plain = plugin(base, "plain", cmds.replace("%s", "plain"))
        runner = plugin(base, "runner", cmds.replace("%s", "runner"), '"commands", "ai:sessions"')
        out = run(tmp, [good, plain, runner], ["plugins:invoke:t.plain.go", "plugins:invoke:t.runner.go", "pause:900",
                  "plugins:event:activity_changed", "plugins:event:session_started", "plugins:event:workspace_switched", "pause:700"])
        check("only its own commands without the permission", "invoke t.plain.go -> ok [true,false,false,false]" in out, out)
        check("other commands with it, never the user's", "invoke t.runner.go -> ok [true,true,false,true]" in out, out)
        check("activity_changed reaches no plugin", "heard activity_changed" not in out, out)
        check("sessions only with ai:sessions", "t.runner info: heard session_started" in out and "t.plain info: heard session_started" not in out, out)
        check("the other events reach both", "t.runner info: heard workspace_switched" in out and "t.plain info: heard workspace_switched" in out, out)

        # the host killed: started again, 3 times; at the next crash plugins are off, until restarted
        kill = ["plugins:killhost", "pause:1800"]
        out = run(tmp, [good], kill + kill + kill + ["plugins:invoke:t.good.ping", "pause:400"] + kill
                  + ["plugins:dump", "plugins:restart", "pause:1200", "plugins:invoke:t.good.ping", "pause:400"])
        check("a crashed host starts again", out.count('invoke t.good.ping -> ok "pong"') == 2, out)
        check("three restarts, then plugins are off", "host stopped (disabled)" in out, out)

        # hot reload, with a broken version in between
        hot = plugin(base, "hot", 'odin.commands.register("t.hot.v", function() return 1 end)')

        def edit(line):
            if "invoke t.hot.v -> ok 1" in line:
                time.sleep(0.2)
                write(hot + "/main.lua", "this is not lua")
            elif "t.hot error: cannot load" in line:
                time.sleep(0.7)
                write(hot + "/main.lua", 'odin.commands.register("t.hot.v", function() return 22 end)')

        out = run(tmp, [hot], ["plugins:invoke:t.hot.v", "pause:7000", "plugins:invoke:t.hot.v", "pause:500"], during=edit)
        check("a change is loaded again", "invoke t.hot.v -> ok 1" in out and "invoke t.hot.v -> ok 22" in out and "cannot load: main.lua:1" in out, out)

        if SHOTS:
            os.makedirs(SHOTS, exist_ok=True)
            for theme in ("CupertinoLight", "MidnightCupertino"):
                run(tmp, samples + [good, loop], [
                    "theme:" + theme, "size:1280:800", "file:" + tmp + "/ws/notes.txt", "pause:500", "file.save", "plugins:invoke:t.loop.go", "pause:2500",
                    "plugins:log", "pause:500", "wait", f"shot:{SHOTS}/log-{theme}.ppm", "plugins:logclose",
                    "plugins:invoke:odin-samples.quick-search.todos", "pause:700", "wait", f"shot:{SHOTS}/pick-{theme}.ppm", "plugins:cancel", "wait"],
                    env={"ODIN_PLUGIN_TIME_MS": "500", "EDITOR_FRAMES": "300"})
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    print(f"{len(failures)} failures")
    return 1 if failures else 0


sys.exit(main())
