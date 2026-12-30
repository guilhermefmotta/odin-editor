#!/usr/bin/env python3
"""End to end: languages, native programs and remote workspaces of plugins (docs/plugins.md), in the real editor.

  python3 tests/e2e_native_plugins.py <build dir> [--shots <folder>]

Needs the targets odin-editor, odin-plugin-host, odin-server and odin-sample-native-hello. The "remote" is this
computer with another home (ODIN_REMOTE_TRANSPORT). A temporary home, no network, no real engine.
"""
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.abspath(sys.argv[1])
SHOTS = os.path.abspath(sys.argv[sys.argv.index("--shots") + 1]) if "--shots" in sys.argv else None
ARCH = {"aarch64": "arm64", "arm64": "arm64"}.get(platform.machine(), "x86_64")
NATIVE = ("macos-" if sys.platform == "darwin" else "linux-") + ARCH
SERVER = ("darwin-" if sys.platform == "darwin" else "linux-") + ARCH
N, D = "odin.native-hello", "odin.dockerfile"
failures = []


def check(name, ok, output=""):
    print(("ok      " if ok else "FAILED  ") + name)
    if not ok:
        failures.append(name)
        if output:
            print("\n".join("    " + l for l in output.splitlines() if l.startswith(("[plugin", "[remote")))[-3500:])


def write(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)


def main():
    tmp = os.path.realpath(tempfile.mkdtemp(prefix="odin-e2e-native-"))
    try:
        for cli in ("claude", "codex", "gemini", "agy", "codex-acp", "npx", "kiro-cli", "opencode"):
            write(f"{tmp}/bin/{cli}", "#!/bin/sh\nexit 1\n")
            os.chmod(f"{tmp}/bin/{cli}", 0o755)
        write(tmp + "/ws/Dockerfile", 'FROM alpine AS build\n# comment\nRUN echo "hi"\nCOPY . /src\n')
        write(tmp + "/ws/README.md", "# local\nabc\n")
        shutil.copytree(ROOT + "/sdk/samples/native-hello", tmp + "/hello")
        exe = f"{tmp}/hello/bin/{NATIVE}/native-hello"
        os.makedirs(os.path.dirname(exe), exist_ok=True)
        shutil.copy2(next(p for p in (BUILD + "/tests/odin-sample-native-hello", BUILD + "/odin-sample-native-hello") if os.path.exists(p)), exe)
        # the same without fs:workspace: the editor refuses its reads
        shutil.copytree(tmp + "/hello", tmp + "/poor")
        manifest = open(tmp + "/poor/odin-plugin.toml").read()
        write(tmp + "/poor/odin-plugin.toml", manifest.replace('permissions = ["native", "fs:workspace"]', 'permissions = ["native"]'))
        shots = [0]

        def run(steps, ws="/ws", env=None, args=()):
            shots[0] += 1
            home = f"{tmp}/home{shots[0]}"
            # bypass on: the engines' tool prompts; native code is asked for all the same
            write(home + "/.config/odin/editor.toml", "[ai]\nbypass_permissions = true\n")
            e = {k: v for k, v in os.environ.items() if not k.startswith(("CLAUDE", "CODEX", "ODIN_", "EDITOR_", "OPENAI", "ANTHROPIC"))}
            e.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", APPDATA=home, ODIN_NO_CRASH_UPLOAD="1", ODIN_NO_NOTIFY="1",
                     PATH=tmp + "/bin" + os.pathsep + os.environ["PATH"], ODIN_CLAUDE_CMD=ROOT + "/tests/fakes/fake_claude.py",
                     EDITOR_FRAMES="1500", EDITOR_RUN=",".join(steps))
            e.update(env or {})
            r = subprocess.run([BUILD + "/odin-editor", *args, tmp + ws], env=e, cwd=tmp + ws, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=170)
            out = r.stdout.decode(errors="replace")
            write(f"{tmp}/run{shots[0]}.log", out)
            check(f"the editor ends well (code {r.returncode})", r.returncode == 0, out)
            return out

        def shot(name):
            if not SHOTS:
                return []
            os.makedirs(SHOTS, exist_ok=True)
            return ["theme:CupertinoLight", "wait", "wait", f"shot:{SHOTS}/{name}-light.ppm", "theme:MidnightCupertino", "wait", "wait", f"shot:{SHOTS}/{name}-dark.ppm"]

        # a language, on an open document, and gone with its plugin
        out = run(["file:" + tmp + "/ws/Dockerfile", "wait", "plugins:langdump", f"plugins:install:{ROOT}/sdk/samples/language-dockerfile", "wait", "plugins:langdump"]
                  + shot("dockerfile") + [f"plugins:disable:{D}", "wait", "plugins:langdump", f"plugins:enable:{D}", "wait", "plugins:langdump",
                  f"plugins:uninstall:{D}", "wait", "plugins:langdump"])
        langs = re.findall(r"\[plugins\] language Dockerfile: (.*)", out)
        tokens = re.findall(r"\[plugins\] tokens:(.*)", out)
        check("the Dockerfile's language comes and goes with the plugin", langs == ["(none)", "Dockerfile", "(none)", "Dockerfile", "(none)"], str(langs) + out)
        check("its words are colored", len(tokens) == 5 and "keyword=FROM" in tokens[1] and "keyword" not in tokens[2], str(tokens))

        invoke = lambda c: f"plugins:invoke:{N}.{c}"
        # native code: asked although bypass is on and the caller did not ask; no: nothing installed
        out = run([f"plugins:install:{tmp}/hello", "wait", "plugins:consent"] + shot("native-consent") + ["plugins:cancel", "pause:300", "plugins:list", "plugins:nativedump",
                  f"plugins:install:{tmp}/hello", "wait", "plugins:approve", "pause:1500", "plugins:nativedump", "plugins:dump",
                  invoke("greet"), invoke("count"), invoke("write"), "pause:700", invoke("crash"), "pause:1500", invoke("greet"), "pause:300", "plugins:nativedump",
                  invoke("crash"), "pause:1800", invoke("crash"), "pause:2500", invoke("greet"), "pause:300", invoke("crash"), "pause:1500", "plugins:nativedump", "plugins:dump"]
                  + ["plugins:open", "wait"] + shot("native-stopped") + ["plugins:close",
                  f"plugins:restart:{N}", "pause:1500", invoke("greet"), "pause:300", f"plugins:disable:{N}", "pause:1500", "plugins:nativedump", "plugins:dump"])
        first = out.split("install failed: cancelled")[0]
        check("native code is asked for, bypass or not", "consent: Install Native Hello?" in first and "Runs native code" in first and "not sandboxed" in first, out)
        check("refused: nothing runs", "install failed: cancelled" in out and "list: 0 installed" in out and "native: none" in out, out)
        check("allowed: it runs, its commands in the palette", re.search(rf"native {N}: running pid=\d+ restarts=0", out) is not None and f"command {N}.greet" in out, out)
        check("commands, a read and a write through the editor", "Hello from native code" in out and '"bytes":12' in out and os.path.exists(tmp + "/ws/native-hello.txt"), out)
        check("a crash starts it again", f"native {N}: running" in out and "restarts=1" in out, out)
        check("3 restarts, off at the next crash", f"plugin {N} stopped: " in out and out.count("invoke " + N + ".greet -> ok") == 4, out)
        check("disabled: its program and commands gone", "native: none" in out.split("invoke " + N + ".greet -> ok")[-1]
              and f"command {N}" not in out.split("invoke " + N + ".greet -> ok")[-1], out)

        out = run([f"plugins:install:{tmp}/poor", "wait", "plugins:approve", "pause:1500", invoke("greet"), invoke("count"), "pause:700"])
        check("a read without the permission is refused", re.search(rf"invoke {N}.count -> error .*fs:workspace", out) is not None and f"{N}.greet -> ok" in out, out)

        out = run(["wait", "plugins:consent", "plugins:nativedump", "plugins:approve", "pause:1500", invoke("greet"), "pause:300", "plugins:nativedump"], args=("--plugin-dev", tmp + "/hello"))
        check("--plugin-dev asks for native code too", "consent: Run the native code of Native Hello?" in out and "native: none" in out and f"{N}.greet -> ok" in out, out)

        # the remote: Lua and native plugins run beside odin-server and see the remote's files
        remote = tmp + "/remote-home"
        write(remote + "/acme/README.md", "# the remote readme, longer\nabcdef\n")
        write(remote + "/secret.txt", "secret")
        os.symlink(remote, remote + "/acme/out")
        os.makedirs(f"{tmp}/binaries/{SERVER}")
        for program in ("odin-server", "odin-plugin-host"):
            shutil.copy2(f"{BUILD}/{program}", f"{tmp}/binaries/{SERVER}/{program}")
        write(tmp + "/lua/odin-plugin.toml", 'id = "t.there"\nname = "There"\nversion = "1.0.0"\nmain = "main.lua"\npermissions = ["fs:workspace", "process:spawn"]\nactivation = ["onStartup"]\n'
              '[contributes]\ncommands = [{ id = "t.there.look", title = "There: Look" }]\n')
        write(tmp + "/lua/main.lua", '''local lib = require("lib.name")
odin.commands.register("t.there.look", function()
  local function try(p) local ok, v = pcall(odin.workspace.read, p) return ok and #v or false end
  odin.workspace.write("made/by-lua.txt", "hello")
  return { name = lib, folders = odin.workspace.folders(), readme = try("README.md"), abs = try(odin.workspace.folders()[1] .. "/README.md"),
    out = try("out/secret.txt"), up = try("../secret.txt"), etc = try("/etc/hosts"), own = try(odin.plugin.dir .. "/lib/name.lua") ~= false,
    find = odin.workspace.find("*.md"), hits = #odin.workspace.search("abcdef"), home = odin.process.spawn({ command = { "sh", "-c", "echo $HOME" } }).stdout }
end)
odin.ui.status.set({ id = "x", text = "there" })
''')
        write(tmp + "/lua/lib/name.lua", 'return "lua there"\n')
        env = {"ODIN_REMOTE_TRANSPORT": f"env HOME={remote} sh -c", "ODIN_REMOTE_BINARIES": tmp + "/binaries"}
        look = "plugins:invoke:t.there.look"
        out = run([f"plugins:install:{tmp}/lua", "pause:1200", look, "pause:500", f"plugins:install:{tmp}/hello", "wait", "plugins:approve", "pause:1000",
                   f"remote:open:ssh://acme-dev{remote}/acme", "pause:12000", "plugins:dump", "plugins:nativedump", look, invoke("count"), invoke("write"), "pause:3000",
                   "plugins:killhost", "pause:4000", look, "pause:1500", "open:" + tmp + "/ws", "pause:3000", look, "pause:800", "plugins:dump"], env=env)
        looks = re.findall(r"invoke t.there.look -> ok (\{.*)", out)
        check("the Lua plugin answers here, there, after a crash there, and here again", len(looks) == 4, out)
        if len(looks) == 4:
            check("here: this computer's files", tmp + "/ws" in looks[0] and '"readme":12' in looks[0], looks[0])
            check("there: the remote's files, paths and programs", f'"folders":["{remote}/acme"]' in looks[1] and '"readme":35' in looks[1] and '"abs":35' in looks[1]
                  and '"README.md"' in looks[1] and '"hits":1' in looks[1] and remote + "\\n" in looks[1] and "lua there" in looks[1], looks[1])
            check("nothing outside the remote's workspace, its own folder yes", '"out":false' in looks[1] and '"up":false' in looks[1] and '"etc":false' in looks[1]
                  and '"own":true' in looks[1], looks[1])
            check("it wrote there", os.path.exists(remote + "/acme/made/by-lua.txt"))
            check("the same after the restart", json.loads(looks[2]) == json.loads(looks[1]), looks[2])
            check("back here", tmp + "/ws" in looks[3], looks[3])
        check("both run beside odin-server", len([1 for d, _, fs in os.walk(remote + "/.odin-server") for f in fs if f in ("odin-plugin-host", "native-hello")]) == 2)
        check("the native plugin reads and writes there", '"bytes":35' in out and os.path.exists(remote + "/acme/native-hello.txt"), out)
    finally:
        if "--keep" in sys.argv:
            print(tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"{len(failures)} failures")
    return 1 if failures else 0


sys.exit(main())
