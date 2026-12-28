#!/usr/bin/env python3
"""A fake `codex` CLI (not the ACP adapter) for the editor's tests: nothing here talks to a network or
to the real Codex.

- `codex --version`: a version line.
- `codex exec ... [-m <model>] --output-last-message <file> -`: the one-shot mode (a bot's test run,
  quick prompts). Reads the prompt on stdin and writes a short review to <file>: the model it ran with,
  the skills the prompt loaded ("## Skill: <name>" lines), the sample's first line, a STATUS line.
- `codex mcp list --json`: no servers.
FAKE_CODEX_LOG (a file) gets every start's argv, one JSON line each."""
import json, os, sys

args = sys.argv[1:]
if os.environ.get("FAKE_CODEX_LOG"):
    with open(os.environ["FAKE_CODEX_LOG"], "a") as f:
        f.write(json.dumps({"cwd": os.getcwd(), "argv": args}) + "\n")

if "--version" in args:
    print("codex-cli 0.99.0 (fake)")
    sys.exit(0)

if args[:2] == ["mcp", "list"]:
    print("[]")
    sys.exit(0)

if args and args[0] == "exec":
    prompt = sys.stdin.read()
    model = args[args.index("-m") + 1] if "-m" in args else "default"
    skills = [line[len("## Skill: "):].strip() for line in prompt.splitlines() if line.startswith("## Skill: ")]
    sample = prompt.split("# The sample\n", 1)[1] if "# The sample\n" in prompt else ""
    first = next((l for l in sample.splitlines() if l.strip()), "(no sample)")
    answer = ("Codex review (fake, model %s).\nSkills loaded: %s.\nSample: %s\nFindings: one nil check missing.\nSTATUS: CHANGES_REQUESTED\n"
              % (model, ", ".join(skills) if skills else "none", first))
    out = args[args.index("--output-last-message") + 1] if "--output-last-message" in args else None
    if out:
        with open(out, "w") as f:
            f.write(answer)
    else:
        sys.stdout.write(answer)
    sys.exit(0)

sys.stderr.write("fake codex: unsupported arguments %s\n" % args)
sys.exit(2)
