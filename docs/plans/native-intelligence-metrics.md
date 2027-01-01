# Measuring native intelligence: the numbers

Status: proposal + first tool (2027-01-01). Companion to `docs/plans/native-intelligence.md` (N1–N6).
Owner's requirement: shipping the code graph, the condenser and the Lean / Terse modes is not enough;
we need numbers that say how much better the bots work, and what it costs the editor.

Two questions, measured separately:

1. **Benefit: do bots work better?** Fewer tokens, less money, less time, fewer searches and file
   reads per answer, and answers that are at least as correct.
2. **Cost: what does the editor pay?** Build time and memory of the graph, the release's size, the
   condenser's overhead per command, startup time.

Benefit is measured two ways: in the **lab** (a fixed suite, A/B, repeatable: the headline numbers)
and in the **field** (the user's real sessions, in Token Usage: the numbers the user sees).

## 1. Lab: `scripts/bench_intel.py` (exists now)

A fixed suite (`tests/fixtures/bench_intel/suite.json`) of questions about Odin's own code at a
pinned commit, checked out as a detached worktree so the working tree never matters. Each question
has the facts a correct answer must contain (`expect` regexes), so correctness is graded, not guessed.
Task kinds follow what each feature should help: `def`, `callers`, `tests`, `impact`, `explain`
(the graph) and `output` (the condenser: a command with a large output).

Each task runs once per **arm** and repetition, through Claude Code headless
(`claude -p --output-format stream-json`, user settings and plugins off, only the arm's MCP config,
edits disabled). Arms add one feature each, so the delta is that feature's:

| Arm | What it adds | Turned on by (file in `tests/fixtures/bench_intel/arms/`) |
|---|---|---|
| `baseline` | nothing | — |
| `graph` | the `graph_*` MCP tools + "ask the graph first" (N1/N2) | `graph-mcp.json`: an MCP config pointing at Odin's graph tools |
| `condense` | Bash commands go through `odin-editor --condense` (N5) | `condense-settings.json`: the PreToolUse hook |
| `modes` | Lean + Terse text (N6) | `modes.txt`: the mode text at the level under test |

An arm whose file is missing is skipped ("the feature is not ready yet"), so the baseline can be
measured today and each arm joins when its milestone lands. An `all` arm (every feature) is added
when they all exist.

Per run: fresh input, cache read, cache write, output tokens, cost, wall time, model calls, tool
calls by tool, search calls (Grep/Glob and `rg`/`grep`/`find`/`ls` through Bash), file reads,
tool-result tokens, graph tool calls, correctness (0–1). Stored in
`build-bench/intel/<date>/runs.jsonl` (resumable) with the raw streams.

The report (`report.md`, `report.html`, `summary.json`): per arm the median over tasks of the
per-task median over repetitions, Δ vs baseline, correctness, runs and errors, and a **noise** row
(the spread of tokens between repetitions of the same task). A Δ smaller than the noise is not a
result: add repetitions. `--compare OLD NEW` compares two dates of the same arm (a regression check
after a change to a feature).

```sh
scripts/bench_intel.py --dry-run                 # what would run
scripts/bench_intel.py --reps 3                  # every ready arm (model from the suite: sonnet)
scripts/bench_intel.py --arms baseline,graph --tasks callers-project-name,impact-usage-line
scripts/bench_intel.py --report-only --out build-bench/intel/2027-01-01
open build-bench/intel/<date>/report.html
```

Cost of a run: the suite is read-only questions; the first baseline (8 tasks × 3 reps, Sonnet)
cost $1.27 and took about 5 minutes. Reps are interleaved across arms so a slow
hour of the API does not land on one arm only.

### Targets (hypotheses the lab confirms or refutes)

| Feature | Metric | Target vs baseline |
|---|---|---|
| Graph | tokens per task on def / callers / tests / impact | −30% or better |
| Graph | search + read calls per task | −50% |
| Graph | correct answers | ≥ baseline (never worse) |
| Condenser | tool-result tokens on `output` tasks | −40% |
| Condenser | correct answers | = baseline (it must never drop the line that mattered) |
| Lean + Terse | output tokens | −30% |
| All | cost and wall time per task | −25% |

A feature that misses its target is tuned or stays off by default; one that lowers correctness is a
bug.

## 2. Field: the user's own sessions, in Token Usage (milestone N7, proposal)

The usage log (`<config>/usage/turns.jsonl`, `src/session/usage_log.hpp`) already records, per
turn and on every engine, tokens, cost, seconds and the tools object (calls by tool, result tokens,
re-reads, duplicate searches). What it lacks is which features were on, and the features' own
counters. N7 adds one optional object to the v1 line (old readers ignore it, old lines read as "off"):

```json
"intel": {"graph": true, "condense": true, "lean": "full", "terse": "lite",
          "graph_calls": 3, "graph_tokens": 410,
          "condensed": 2, "condense_raw_tokens": 18200, "condense_kept_tokens": 1900}
```

- `graph`: the workspace had a built graph and the session had the tools; `graph_calls` /
  `graph_tokens`: the graph tools' calls and the tokens of their answers.
- `condense_*`: the commands that went through the condenser and their output before / after
  (the condenser writes them; the turn sums them). Saved tokens = raw − kept: a **direct** number,
  not an estimate from comparisons.
- `lean` / `terse`: the level the session ran with.

Token Usage gets a **Native intelligence** card (a modal, like the rest of the window's details):

- *Saved by the condenser*: raw − kept tokens in the range, and the cost they stand for at the
  session's model price. Direct, exact.
- *With vs without*: per-turn medians (tokens, tool calls, search + read calls, tool-result tokens,
  seconds, cost) of turns with a feature on vs off, same engine and project, with n per side. Field
  data mixes different tasks, so the card says it is an observation and shows the lab's number beside
  it when there is one (`summary.json` of the last lab run).
- *Graph use*: share of turns that asked the graph, and of those, how many still grepped after.

Ownership: `src/session/usage_log.*` (the field), the writers of the counters (graph MCP tools,
condenser), `src/analytics/usage_model.*` (aggregation, unit-tested in `tests/unit_usage_model.cpp`
with `demo_turns` extended), `src/analytics/usage_window.cpp` (the card).

## 3. Cost: what the editor pays (with N1 / N5)

| What | How | Budget |
|---|---|---|
| Graph build, full | `bench_graph` on a 100k-file synthetic tree and on Odin's repo (time, files/s) | < 30 s on 100k files, never on the UI thread |
| Graph update per saved file | `bench_graph` incremental | < 50 ms |
| Graph memory | `footprint <pid>` / `heap -s <pid>` before / after building on a 170k-file repo | < 300 MB for 170k files |
| Graph on disk | size of `<config>/graph/<id>/` | reported, no budget |
| Query latency | `bench_graph` p50 / p95 per tool (`def`, `callers` depth 2, `query`) | p95 < 20 ms |
| Release size | zip before / after tree-sitter + grammars (CI artifact) | reported per grammar; +15 MB max |
| Condenser overhead | `bench_condense`: ms per MB of output per filter, and the process start | < 20 ms per command |
| Editor startup | time to first frame with a graph present vs absent | no regression |

These follow the existing benches (`tests/bench_fuzzy.cpp`, `bench_switch.cpp`,
`bench_git_status.cpp`): printed numbers and a `--strict` mode with budgets CI can meet.

## 4. Order

1. Now: the baseline (this file's §5), before any feature lands, so every later number has a fixed
   point.
2. With N1/N2: the `graph` arm file, `bench_graph`, a lab run; the card's graph half.
3. With N5: the `condense` arm file, `bench_condense`, the `intel.condense_*` counters.
4. With N6: `modes.txt` per level.
5. N7: the `intel` field and the Token Usage card.

## 5. First baseline

`docs/bench/intel-baseline-2027-01-01.md` (Sonnet, commit `693f279`, 8 tasks × 3 reps, 0 errors):
the whole suite takes **748k tokens, $0.40, 98 s, 20 tool calls, 31 searches, 23 file reads, 28k
tool-result tokens**, all answers correct; noise between reps 19% (so a Δ under ~20% needs more
reps). Each task starts from a ~41k-token floor (the engine's own prompt), so the multi-hop tasks
(`trace-usage` 238k, `explain-mcp-tool` 155k) are where the graph can win most.
