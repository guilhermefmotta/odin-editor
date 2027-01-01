# Ideas from other projects

Some of Odin's features re-implement ideas first published by other open-source projects. No code is
copied from them; each is credited here (and, for the Apache-2.0 ones, in the manner of a NOTICE). The
libraries and assets Odin ships are listed in `THIRD_PARTY_NOTICES.md`.

| Project | License | Odin's feature |
|---|---|---|
| [RTK (Rust Token Killer)](https://github.com/rtk-ai/rtk), rtk-ai | Apache License 2.0 | The output condenser (`src/condense/`, `odin-editor --condense`, docs/features.md "Condensed command output"): per-tool filters that keep errors, failures and summaries of a command's output and drop its noise before it reaches the model, and the Claude Code hook that routes Bash commands through it. |

NOTICE: Odin's output condenser is inspired by RTK (https://github.com/rtk-ai/rtk), licensed under the
Apache License, Version 2.0. Odin's implementation is its own and contains no RTK source code.

## Lean mode: ponytail

The Lean mode (`src/modes/`, [features.md](features.md#lean-and-terse-modes)) follows the idea of the
**ponytail** skill: the smallest change that fully solves the task, reuse before writing, no speculative
code, a closing line with what was skipped and the risks, and the lite / full / ultra levels.

ponytail, MIT License, Copyright (c) 2026 DietrichGebert.

## Terse mode: caveman

The Terse mode (`src/modes/`, [features.md](features.md#lean-and-terse-modes)) follows the idea of the
**caveman** skill: short replies that keep the technical substance, code and errors exact, negations kept,
the user's language kept, persisted text left in normal prose, and its lite / full / ultra levels.

caveman's skills, MIT License, Copyright (c) 2026 Julius Brussee. Only the ideas of its MIT-licensed
skills are used; nothing of its Business Source License parts (its engine, proxy, rewriter, MCP server and
the other directories its LICENSING.md names) is used or referenced.
