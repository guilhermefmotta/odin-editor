#!/usr/bin/env python3
"""End to end: one plugin's whole life in the real editor (docs/plugins.md, docs/plans/plugins.md).

  python3 tests/e2e_plugins.py <build dir> [--shots <folder>]

A marketplace index over file:// (packages packed and signed here with scripts/plugin_pack.sh), then in
one run of the editor: browse, install after the permissions sheet, a Lua command, a status item, settings,
a skill, a bot whose tool a fake Claude calls, disable, enable, an update that asks for more, the kill switch,
uninstall. A second run, with the plugin still installed, calls the tool from a fake Codex (ACP) session.
A temporary home, no network, no real engine. Needs OpenSSL 3 and zip.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.abspath(sys.argv[1])
SHOTS = os.path.abspath(sys.argv[sys.argv.index("--shots") + 1]) if "--shots" in sys.argv else None
ID = "acme.shop"
failures = []


def check(name, ok, output=""):
    print(("ok      " if ok else "FAILED  ") + name)
    if not ok:
        failures.append(name)
        if output:
            print("\n".join("    " + l for l in output.splitlines() if re.match(r"\[plugin|market:|pluginai", l))[-4000:])


def write(path, text, executable=False):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    if executable:
        os.chmod(path, 0o755)


def package(folder, version, permissions):
    write(folder + "/odin-plugin.toml", f'''id = "{ID}"
name = "Shop"
version = "{version}"
description = "Orders of the shop, for you and your bots."
publisher = "acme"
license = "MIT"
odin = "^1"
main = "main.lua"
permissions = [{", ".join(json.dumps(p) for p in permissions)}]
activation = ["onStartup"]
[contributes]
bots = ["bots/*.md"]
skills = ["skills/*"]
commands = [{{ id = "{ID}.orders", title = "Shop: Orders" }}]
[settings]
"region" = {{ type = "string", default = "north", description = "Whose orders" }}
''')
    write(folder + "/main.lua", f'''
odin.commands.register("{ID}.orders", function(args)
  local ran = pcall(odin.commands.execute, "view.outline")
  return {{ version = "{version}", region = odin.config.get("region"), n = 3, editor_command = ran }}
end)
odin.ui.status.set({{ id = "orders", text = "3 orders", tooltip = "Shop {version}", command = "{ID}.orders" }})
odin.ai.tools.register({{
  name = "order_status", description = "An order's state by its number.", read_only = true,
  input_schema = {{ type = "object", properties = {{ order = {{ type = "string" }} }} }},
  handler = function(args) return {{ text = "order " .. tostring(args.order) .. " shipped ({version})" }} end,
}})
''')
    write(folder + "/bots/shopkeeper.md", "---\nname: shopkeeper\ndisplay-name: Shopkeeper\ndescription: Answers about orders.\n"
          "tools: Read, mcp__odin__acme_shop_order_status, mcp__plugin_odin_odin__acme_shop_order_status\n---\nYou answer about orders.\n")
    write(folder + "/skills/shop-orders/SKILL.md", "---\nname: shop-orders\ndescription: How orders work.\n---\nUse the order_status tool.\n")


def main():
    tmp = os.path.realpath(tempfile.mkdtemp(prefix="odin-e2e-shop-"))
    home, config = tmp + "/home", tmp + "/home/.config/odin"
    try:
        for cli in ("claude", "codex", "gemini", "agy", "codex-acp", "npx", "kiro-cli", "opencode"):
            fake = {"claude": "fake_claude.py", "codex-acp": "fake_codex_acp.py"}.get(cli)
            write(f"{tmp}/bin/{cli}", f'#!/bin/sh\nexec "{sys.executable}" "{ROOT}/tests/fakes/{fake}" "$@"\n' if fake else "#!/bin/sh\nexit 1\n", True)
        write(tmp + "/ws/README.md", "# shop\n")
        write(home + "/.codex/auth.json", "{}")
        entries = {}
        for version, permissions in (("1.0.0", ["ai:sessions"]), ("1.1.0", ["ai:sessions", "commands"])):
            package(f"{tmp}/src-{version}", version, permissions)
            r = subprocess.run([ROOT + "/scripts/plugin_pack.sh", f"{tmp}/src-{version}", "--key", tmp + "/keys/acme.pem", "--gen-key", "--out", tmp + "/index",
                                "--version-only", "--url", f"{ID}-{version}.odinplugin"], capture_output=True, text=True)
            if r.returncode:
                sys.exit("plugin_pack.sh: " + r.stderr)
            entries[version] = json.loads(r.stdout)

        def index(name, versions, revoked=()):
            write(f"{tmp}/index/{name}.json", json.dumps({"version": 1, "plugins": [{"id": ID, "name": "Shop", "description": "Orders of the shop.",
                  "publisher": "acme", "tags": ["shop"], "versions": [entries[v] for v in versions]}], "revoked": list(revoked)}))
            return f"file://{tmp}/index/{name}.json"

        one, two = index("one", ["1.0.0"]), index("two", ["1.0.0", "1.1.0"])
        three = index("three", ["1.0.0", "1.1.0"], [{"id": ID, "versions": ["1.1.0"], "reason": "Leaks orders"}])
        # the editor's bypass switch is on: plugins are asked for all the same; the project's index is not read
        write(config + "/editor.toml", f'[plugins]\nindex = "{one}"\n[ai]\nengine = "claude"\nbypass_permissions = true\n')
        write(tmp + "/ws/.odin/editor.toml", f'[plugins]\nindex = "{three}"\n')
        write(tmp + "/ws/editor.toml", f'[plugins]\nindex = "{three}"\n')

        env = {k: v for k, v in os.environ.items() if not k.startswith(("CLAUDE", "CODEX", "ODIN_", "EDITOR_", "OPENAI", "ANTHROPIC"))}
        env.update(HOME=home, XDG_CONFIG_HOME=home + "/.config", APPDATA=home, ODIN_NO_CRASH_UPLOAD="1", ODIN_NO_NOTIFY="1",
                   PATH=tmp + "/bin" + os.pathsep + os.environ["PATH"], ODIN_CLAUDE_CMD=tmp + "/bin/claude", FAKE_CLAUDE_MCP_LOG=tmp + "/mcp.log",
                   FAKE_CLAUDE_ARGV_LOG=tmp + "/argv.log", FAKE_ACP_LOG=tmp + "/acp.log",
                   # (Claude Code has it from Odin's plugin for Claude Code, which a fake does not load)
                   FAKE_CLAUDE_MCP_CONFIG=json.dumps({"mcpServers": {"odin": {"command": BUILD + "/odin-editor", "args": ["--mcp"]}}}))

        def run(steps, frames=300):
            r = subprocess.run([BUILD + "/odin-editor", tmp + "/ws"], env=dict(env, EDITOR_FRAMES=str(frames), EDITOR_RUN=",".join(steps)), cwd=tmp + "/ws",
                               stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=280)
            out = r.stdout.decode(errors="replace")
            check(f"the editor ends well (code {r.returncode})", r.returncode == 0, out)
            return out

        def mcp():
            try:
                with open(tmp + "/mcp.log") as f:
                    return f.read()
            except FileNotFoundError:
                return ""

        state = ["plugins:list", "plugins:dump", "pluginai:dump"]
        orders = f"plugins:invoke:{ID}.orders"

        def shot(name):
            return ["theme:CupertinoLight", "wait", "wait", f"shot:{SHOTS}/{name}-light.ppm", "theme:MidnightCupertino", "wait", "wait",
                    f"shot:{SHOTS}/{name}-dark.ppm"] if SHOTS else []

        if SHOTS:
            os.makedirs(SHOTS, exist_ok=True)
        mark = lambda n: ["plugins:install:/mark-" + n]  # a line in the output ("install failed: ... /mark-n")
        out = run(["market:open", "pause:1200", f"market:select:{ID}", "pause:1200", "market:dump", f"market:install:{ID}", "pause:1200", "plugins:consent"]
                  + shot("consent") + mark("asked") + state + ["plugins:approve", "pause:2000"] + mark("installed") + state + [orders, "pause:600"]
                  + ["market:open", "pause:300"] + shot("installed") + ["market:close", "plugins:close", "wait"] + shot("status")
                  + ["ai.new_plain", "pause:1500", "sess:say:mcp:acme_shop_order_status:order=7 mcplist", "pause:3500"]
                  + [f"plugins:disable:{ID}", "pause:1200"] + mark("disabled") + state + [orders, "sess:say:mcp:acme_shop_order_status:order=8 mcplist", "pause:3000"]
                  + [f"plugins:enable:{ID}", "pause:2000"] + mark("enabled") + state + [orders, "pause:600"]
                  + [f"market:index:{two}", "pause:1500", "market:open", "pause:500", "market:dump", "market:updateall", "pause:1500"]
                  + mark("update") + ["market:dump", f"market:update:{ID}", "pause:1200", "plugins:consent", "plugins:approve", "pause:2000"]
                  + mark("updated") + state + [orders, "pause:600"]
                  + [f"market:index:{three}", "pause:1800"] + mark("revoked") + ["market:dump"] + state
                  + [f"plugins:enable:{ID}", f"market:enable:{ID}", f"plugins:install:{tmp}/index/{ID}-1.1.0.odinplugin", "pause:1200", orders]
                  + mark("tried") + state + shot("revoked") + [f"plugins:uninstall:{ID}", "pause:1200"] + mark("uninstalled") + state + ["pause:300"], 1500)
        parts = dict(re.findall(r"install failed: [^\n]*?mark-(\w+)[^\n]*\n(.*?)(?=\n\[plugins\] install failed: [^\n]*?mark-|\Z)", out, re.S))
        need = ("asked", "installed", "disabled", "enabled", "update", "updated", "revoked", "tried", "uninstalled")
        check("every step ran", all(n in parts for n in need), out)
        part = lambda n: parts.get(n, "")
        on = lambda text: (f"command:{ID}.orders=palette" in text and "bot:shopkeeper=listed" in text and "skill:shop-orders=copied" in text
                           and f"settings {ID}: region" in text and f"status {ID}/orders=3 orders" in text and "pluginai:tool acme_shop_order_status" in text)
        off = lambda text: not any(w in text for w in (f"command:{ID}", "bot:shopkeeper", "skill:shop-orders=", f"settings {ID}", f"status {ID}", "pluginai:tool", f"<{ID}"))
        before = out.split("mark-asked")[0]
        check("the user's own index, not the project's", f"url={one}" in before, out)
        check("the sheet says what it asks, bypass or not", "consent: Install Shop?" in before and "(ai:sessions)" in before, out)
        check("nothing is there before the answer", "list: 0 installed" in part("asked") and off(part("asked")), out)
        check("installed: command, status item, settings, skill, bot, tool", on(part("installed")) and f"{ID} 1.0.0 enabled=1 source=index" in part("installed"), out)
        check("its Lua command answers", re.search(r'invoke acme.shop.orders -> ok \{.*"region":"north".*\}', part("installed")) is not None
              and '"version":"1.0.0"' in part("installed"), out)
        check("no editor command without the permission", '"editor_command":false' in part("installed"), out)
        calls = [json.loads(l) for l in mcp().splitlines()]
        check("a Claude session calls its tool", any("order 7 shipped (1.0.0)" in json.dumps(c) for c in calls), mcp())
        lists = [json.dumps(c["answer"]) for c in calls if c["tool"] == "tools/list"]
        check("the tool is listed, and no more once disabled", len(lists) == 2 and "acme_shop_order_status" in lists[0] and "acme_shop_order_status" not in lists[1], mcp())
        check("a disabled plugin's tool answers nothing", not any("order 8 shipped" in json.dumps(c) for c in calls), mcp())
        check("disabled: all of it gone", off(part("disabled")) and "enabled=0" in part("disabled"), out)
        check("a disabled plugin's command does not run", "orders: no plugin has it" in part("disabled"), out)
        check("enabled again: all of it back", on(part("enabled")) and '"version":"1.0.0"' in part("enabled"), out)
        check("Update All leaves the one that wants more", "update all: done=0 ask=1 failed=0" in part("enabled"), out)
        check("the update asks for the new permission only", re.search(r"consent: Update Shop\?.*\n(.*\n)*?.*IT ASKS FOR MORE: .*\(commands\)", part("update")) is not None
              and "YOU APPROVED BEFORE: " in part("update"), out)
        check("updated: the new version runs", on(part("updated")) and f"{ID} 1.1.0 enabled=1" in part("updated") and '"version":"1.1.0"' in part("updated"), out)
        check("the granted permission counts", '"editor_command":true' in part("updated"), out)
        check("revoked: off, all of it gone, said once", off(part("revoked")) and "enabled=0" in part("revoked")
              and out.count("kill switch: Disabled by the index") == 1, out)
        check("no way back on", f"enable {ID}: failed" in part("revoked") and "revoked" in part("revoked").split(f"enable {ID}: failed")[1]
              and off(part("tried")) and "enabled=0" in part("tried"), out)
        check("uninstalled: no trace", "list: 0 installed" in part("uninstalled") and off(part("uninstalled"))
              and not os.path.exists(f"{config}/plugins/{ID}") and not os.path.exists(config + "/skills/shop-orders"), out)

        # a Codex (ACP) session; the plugin survives a restart
        write(config + "/editor.toml", f'[plugins]\nindex = "{one}"\n[ai]\nengine = "codex"\n')
        run(["market:open", "pause:1200", f"market:install:{ID}", "pause:1200", f"market:install:{ID}", "pause:1200", "plugins:approve", "pause:1500"])
        open(tmp + "/mcp.log", "w").close()
        out = run(["pause:1500", "plugins:list", "ai.new_plain", "pause:2500", "sess:say:mcp:acme_shop_order_status:order=9", "pause:4500"])
        check("still installed after a restart", f"{ID} 1.0.0 enabled=1 source=index" in out, out)
        check("a Codex session calls its tool", "order 9 shipped (1.0.0)" in mcp(), out + mcp())
        carried = [os.path.join(d, f) for d, _, fs in os.walk(home) for f in fs if "shop" in os.path.join(d, f).lower() and "/plugins/" not in d]
        check("the skill reaches Codex", any("codex" in p.lower() and "shop-orders" in p for p in carried), "\n".join(carried))
    finally:
        if "--keep" in sys.argv:
            print(tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
    print(f"{len(failures)} failures")
    return 1 if failures else 0


sys.exit(main())
