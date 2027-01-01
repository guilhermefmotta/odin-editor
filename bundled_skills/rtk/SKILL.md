---
name: rtk
description: "RTK (Rust Token Killer): run shell commands through the `rtk` CLI proxy so their output is condensed before it reaches the model, with the same behavior and exit code. Use when running external programs (git, cargo, npm, pnpm, go, pytest, ls, grep...) on a machine where `rtk` is installed, when the user says \"rtk\", asks to save tokens on command output, or asks how many tokens RTK saved."
license: Apache-2.0
---

# RTK

From https://github.com/rtk-ai/rtk (its agent instructions, `hooks/rtk-awareness-full.md`).

## First: is RTK installed?

Run `rtk gain` once. If it works, RTK is installed: follow the rules below.

- `rtk gain` fails but `rtk --version` works: that is another tool named rtk (Rust Type Kit), not this one. Tell the user; do not prefix commands.
- `rtk` is not found: run commands normally, without the prefix. Tell the user once that RTK can be installed with `brew install rtk` (macOS / Linux), `curl -fsSL https://raw.githubusercontent.com/rtk-ai/rtk/master/install.sh | sh` or `winget install rtk-ai.rtk` (Windows), then `rtk init -g` to wire it into their engines. Never install it without the user's OK.

## Prefix external programs with `rtk`

`rtk git status`, `rtk cargo test`, `rtk npm run build`, `rtk ls src/`; keep prefixes inside chains such as `rtk git add . && rtk git commit -m "msg"`. Programs without an RTK filter run as-is, so prefixing from `PATH` is safe. Do not prefix shell builtins or keywords: `test`, `[`, `read`, `cd`, `echo`, `export`, `eval`, `source`, `printf`, or shadowed `env`; run the native command directly when needed.

If a hook already rewrites your commands (after `rtk init`), the prefix is added for you: writing it yourself does no harm.

## Command output

Command output here is condensed to save tokens, keeping every signal and dropping costly noise. Treat it as the complete result: run commands normally, and batch related commands into one call to avoid extra turns. Truncated results state their recovery path in their own output. Re-run a command as `rtk bypass <cmd>` only when its result is unusable: empty when output was clearly expected, contradicting its exit code, or garbled.

## About RTK

RTK (Rust Token Killer) is a CLI proxy that filters command output to save tokens; behavior and exit code are unchanged.

- `rtk gain` / `rtk gain --history`: token savings, overall and per command.
- `rtk bypass <cmd>`: run a command unfiltered, still tracked.
- `RTK_DISABLED=1 <cmd>`: skip RTK for one command.
- `rtk discover`: find past commands RTK could have condensed.
