#!/usr/bin/env python3
"""bench_intel: measures what Odin's native intelligence (code graph, output condenser, Lean/Terse
modes) changes in a bot's work, with numbers. See docs/plans/native-intelligence-metrics.md.

It runs a fixed suite of questions about a pinned commit of a repository (by default Odin itself,
checked out as a detached worktree so the working tree never matters) through Claude Code headless,
once per arm (baseline, +graph, +condense, +modes) and repetition, and records for every run what the
engine reported: tokens (fresh, cache read, cache write, output), cost, wall time, API turns, tool calls
by tool, search and read calls, tool-result tokens, and whether the answer holds the expected facts.

Outputs (in --out): runs.jsonl (one line per run, resumable: finished runs are skipped), raw/<run>.jsonl
(the engine's stream), report.md and report.html (medians per arm, delta vs baseline, a chart per
metric, the table). Standard library only.

  scripts/bench_intel.py                      # every arm whose files exist, 3 reps, model from the suite
  scripts/bench_intel.py --arms baseline --reps 1 --tasks def-usage-line
  scripts/bench_intel.py --report-only --out build-bench/intel/2027-01-01
  scripts/bench_intel.py --reparse --out build-bench/intel/2027-01-01   # after a metric's definition changes
  scripts/bench_intel.py --compare old/runs.jsonl new/runs.jsonl   # same arm, two dates (e.g. before / after a change)
"""
from __future__ import annotations

import argparse
import datetime as dt
import html
import json
import os
import re
import statistics
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_SUITE = ROOT / "tests/fixtures/bench_intel/suite.json"
DEFAULT_ARMS_DIR = ROOT / "tests/fixtures/bench_intel/arms"

SEARCH_TOOLS = {"Grep", "Glob", "LS"}
READ_TOOLS = {"Read", "NotebookRead"}
SEARCH_CMD = re.compile(r"^(?:rg|grep|egrep|find|fd|ls|tree|git\s+grep|git\s+ls-files)\b")
READ_CMD = re.compile(r"^(?:cat|head|tail|sed\s+-n|less|bat|nl|awk)\b")
SPLIT_CMD = re.compile(r"\s*(?:;|&&|\|\||\||\n)\s*")


def bash_counts(cmd: str):
    """search and read commands in one Bash call (a compound line counts each part; a part after a pipe
    filters the previous one and is not counted)"""
    search = read = 0
    prev_pipe = False
    for part, sep in zip(re.split(SPLIT_CMD, cmd), re.findall(SPLIT_CMD, cmd) + [""]):
        part = part.strip()
        if part and not prev_pipe:
            if SEARCH_CMD.match(part):
                search += 1
            elif READ_CMD.match(part):
                read += 1
        prev_pipe = sep.strip() == "|"
    return search, read
GRAPH_TOOL = re.compile(r"graph_")

SUITE_KEYS = ("tokens", "cost", "seconds", "tool_calls", "search_calls", "read_calls", "result_tokens")

# the metrics of a run, in report order: key, label, unit, "lower is better"
METRICS = [
    ("tokens", "Tokens per task (all input + output)", "tok", True),
    ("fresh_in", "Fresh input tokens (not from cache)", "tok", True),
    ("out", "Output tokens", "tok", True),
    ("cost", "Cost per task", "usd", True),
    ("seconds", "Wall time per task", "s", True),
    ("api_calls", "Model calls per task", "", True),
    ("tool_calls", "Tool calls per task", "", True),
    ("search_calls", "Search calls (grep/find/Glob...)", "", True),
    ("read_calls", "File reads", "", True),
    ("result_tokens", "Tool-result tokens sent to the model", "tok", True),
    ("graph_calls", "Graph tool calls", "", False),
]


def sh(cmd, **kw):
    return subprocess.run(cmd, check=True, text=True, capture_output=True, **kw).stdout.strip()


def expand(value, env):
    if isinstance(value, list):
        return [expand(v, env) for v in value]
    if isinstance(value, str):
        for k, v in env.items():
            value = value.replace("{" + k + "}", str(v))
    return value


def prepare_repo(repo: Path, commit: str, work: Path) -> Path:
    """a detached worktree of `commit` under `work` (reused when there)"""
    target = work / f"repo-{commit[:10]}"
    if (target / ".git").exists():
        return target
    work.mkdir(parents=True, exist_ok=True)
    sh(["git", "-C", str(repo), "worktree", "add", "--detach", str(target), commit])
    return target


def tokens_of(text) -> int:
    if isinstance(text, list):
        text = "".join(b.get("text", "") if isinstance(b, dict) else str(b) for b in text)
    return len(str(text or "")) // 4


def parse_stream(lines):
    """the numbers of one run from Claude Code's stream-json lines"""
    usage_by_msg = {}
    tools = {}
    results = 0
    final = {}
    for line in lines:
        line = line.strip()
        if not line.startswith("{"):
            continue
        try:
            ev = json.loads(line)
        except json.JSONDecodeError:
            continue
        kind = ev.get("type")
        if kind == "assistant":
            msg = ev.get("message", {})
            if msg.get("usage"):
                usage_by_msg[msg.get("id")] = msg["usage"]  # the last copy of a message has its final usage
            for block in msg.get("content", []):
                if block.get("type") == "tool_use":
                    tools[block["id"]] = (block.get("name", ""), block.get("input", {}))
        elif kind == "user" and ev.get("parent_tool_use_id") is None:
            for block in ev.get("message", {}).get("content", []) or []:
                if isinstance(block, dict) and block.get("type") == "tool_result":
                    results += tokens_of(block.get("content"))
        elif kind == "result" or "total_cost_usd" in ev:
            final = ev
    m = {"fresh_in": 0, "cache_read": 0, "cache_write": 0, "out": 0}
    for u in usage_by_msg.values():
        m["fresh_in"] += u.get("input_tokens", 0)
        m["cache_read"] += u.get("cache_read_input_tokens", 0)
        m["cache_write"] += u.get("cache_creation_input_tokens", 0)
        m["out"] += u.get("output_tokens", 0)
    fu = final.get("usage") or {}
    if fu:  # the result's totals include sub-agents; prefer them when larger
        total = fu.get("input_tokens", 0) + fu.get("cache_read_input_tokens", 0) + fu.get("cache_creation_input_tokens", 0) + fu.get("output_tokens", 0)
        if total > sum(m.values()):
            m = {"fresh_in": fu.get("input_tokens", 0), "cache_read": fu.get("cache_read_input_tokens", 0),
                 "cache_write": fu.get("cache_creation_input_tokens", 0), "out": fu.get("output_tokens", 0)}
    by_tool = {}
    search = read = graph = 0
    for name, inp in tools.values():
        by_tool[name] = by_tool.get(name, 0) + 1
        cmd = inp.get("command", "") if isinstance(inp, dict) else ""
        if name == "Bash":
            s_n, r_n = bash_counts(cmd)
            search += s_n
            read += r_n
        search += name in SEARCH_TOOLS
        read += name in READ_TOOLS
        if GRAPH_TOOL.search(name):
            graph += 1
    m.update({
        "tokens": m["fresh_in"] + m["cache_read"] + m["cache_write"] + m["out"],
        "cost": float(final.get("total_cost_usd") or 0.0),
        "seconds": (final.get("duration_ms") or 0) / 1000.0,
        "api_calls": len(usage_by_msg),
        "turns": final.get("num_turns", 0),
        "tool_calls": len(tools),
        "search_calls": search,
        "read_calls": read,
        "graph_calls": graph,
        "result_tokens": results,
        "by_tool": by_tool,
        "answer": final.get("result", "") or "",
        "error": bool(final.get("is_error")) or not final,
    })
    return m


def grade(answer: str, expect) -> float:
    if not expect:
        return 1.0
    hits = sum(1 for rx in expect if re.search(rx, answer, re.I))
    return hits / len(expect)


def run_one(arm, task, rep, cfg, repo_dir, out: Path, env):
    model = cfg["model"]
    cmd = ["claude", "-p", task["prompt"], "--output-format", "stream-json", "--verbose",
           "--no-session-persistence", "--setting-sources", "project", "--strict-mcp-config",
           "--permission-mode", "bypassPermissions", "--disallowedTools", "Edit", "Write", "NotebookEdit",
           "--model", model]
    cmd += expand(arm.get("args", []), env)
    prompt_add = expand(arm.get("append_system_prompt", ""), env)
    if arm.get("append_system_prompt_file"):
        prompt_add += "\n" + Path(expand(arm["append_system_prompt_file"], env)).read_text()
    if prompt_add.strip():
        cmd += ["--append-system-prompt", prompt_add.strip()]
    run_id = f"{arm['id']}__{task['id']}__{rep}"
    raw = out / "raw" / f"{run_id}.jsonl"
    raw.parent.mkdir(parents=True, exist_ok=True)
    started = time.time()
    try:
        proc = subprocess.run(cmd, cwd=repo_dir, text=True, capture_output=True, timeout=cfg["timeout_s"],
                              env={**os.environ, "ODIN_BENCH": "1"})
        stream = proc.stdout
    except subprocess.TimeoutExpired as e:
        stream = e.stdout.decode() if isinstance(e.stdout, bytes) else (e.stdout or "")
    raw.write_text(stream)
    m = parse_stream(stream.splitlines())
    if not m["seconds"]:
        m["seconds"] = time.time() - started
    m.update({"run": run_id, "arm": arm["id"], "task": task["id"], "kind": task.get("kind", ""), "rep": rep,
              "model": model, "commit": cfg["repo"]["commit"], "t": int(started),
              "correct": grade(m["answer"], task.get("expect"))})
    return m


def load_runs(path: Path):
    if not path.exists():
        return []
    return [json.loads(l) for l in path.read_text().splitlines() if l.strip()]


# ---------- the numbers ----------

def med(values):
    values = [v for v in values if v is not None]
    return statistics.median(values) if values else 0.0


def summarize(runs, arms_order):
    """arm -> metric -> median over tasks of the per-task median; plus correctness and n"""
    by = {}
    for r in runs:
        by.setdefault(r["arm"], {}).setdefault(r["task"], []).append(r)
    summary = {}
    for arm in [a for a in arms_order if a in by] + [a for a in by if a not in arms_order]:
        tasks = by[arm]
        s = {"n": sum(len(v) for v in tasks.values()), "tasks": len(tasks)}
        for key, *_ in METRICS:
            s[key] = med([med([r.get(key, 0) for r in rs]) for rs in tasks.values()])
            s[key + "_sum"] = sum(med([r.get(key, 0) for r in rs]) for rs in tasks.values())
        s["correct"] = statistics.mean(r["correct"] for rs in tasks.values() for r in rs)
        s["errors"] = sum(1 for rs in tasks.values() for r in rs if r.get("error"))
        # spread: the runs' relative spread per task (max-min)/median, averaged, tells how noisy this arm is
        spreads = []
        for rs in tasks.values():
            vals = [r["tokens"] for r in rs]
            if len(vals) > 1 and med(vals):
                spreads.append((max(vals) - min(vals)) / med(vals))
        s["noise"] = statistics.mean(spreads) if spreads else None
        summary[arm] = s
    return summary, by


def pct(new, old):
    if not old:
        return None
    return (new - old) / old


def fmt(v, unit):
    if unit == "usd":
        return f"${v:.3f}"
    if unit == "s":
        return f"{v:.1f}s"
    if unit == "tok":
        return f"{v/1000:.1f}k" if v >= 1000 else f"{v:.0f}"
    return f"{v:.1f}" if v and v != int(v) else f"{v:.0f}"


def fmt_pct(p):
    return "—" if p is None else f"{p*100:+.0f}%"


def report_md(summary, by, labels, meta):
    arms = list(summary)
    base = summary.get("baseline")
    lines = [f"# Native intelligence benchmark — {meta['date']}", "",
             f"Model `{meta['model']}` · repo commit `{meta['commit'][:10]}` · {meta['tasks']} tasks · "
             f"{meta['reps']} reps · generated by `scripts/bench_intel.py`.", "",
             "Each number is the median over tasks of the per-task median over repetitions. "
             "Δ is against the baseline arm; lower is better except *correct*.", ""]
    head = "| Metric | " + " | ".join(labels.get(a, a) for a in arms) + " |"
    lines += [head, "|" + "---|" * (len(arms) + 1)]
    for key, label, unit, _ in METRICS:
        cells = []
        for a in arms:
            v = summary[a][key]
            d = pct(v, base[key]) if base and a != "baseline" else None
            cells.append(fmt(v, unit) + (f" ({fmt_pct(d)})" if d is not None else ""))
        lines.append(f"| {label} | " + " | ".join(cells) + " |")
    lines.append("| Correct answers | " + " | ".join(f"{summary[a]['correct']*100:.0f}%" for a in arms) + " |")
    lines.append("| Runs (errors) | " + " | ".join(f"{summary[a]['n']} ({summary[a]['errors']})" for a in arms) + " |")
    lines.append("| Noise (token spread between reps) | " + " | ".join(
        "—" if summary[a]["noise"] is None else f"{summary[a]['noise']*100:.0f}%" for a in arms) + " |")
    lines += ["", "## Whole suite (sum over tasks of the per-task medians)", "",
              "| Metric | " + " | ".join(labels.get(a, a) for a in arms) + " |", "|" + "---|" * (len(arms) + 1)]
    for key, label, unit, _ in [m for m in METRICS if m[0] in SUITE_KEYS]:
        cells = []
        for a in arms:
            v = summary[a][key + "_sum"]
            d = pct(v, base[key + "_sum"]) if base and a != "baseline" else None
            cells.append(fmt(v, unit) + (f" ({fmt_pct(d)})" if d is not None else ""))
        lines.append(f"| {label.replace(' per task', '')} | " + " | ".join(cells) + " |")
    lines += ["", "## Per task (median tokens · tool calls · search · read · seconds · correct)", "",
              "| Task | " + " | ".join(labels.get(a, a) for a in arms) + " |", "|" + "---|" * (len(arms) + 1)]
    tasks = sorted({t for a in by for t in by[a]})
    for t in tasks:
        cells = []
        for a in arms:
            rs = by[a].get(t, [])
            if not rs:
                cells.append("—")
                continue
            cells.append(f"{fmt(med([r['tokens'] for r in rs]), 'tok')} · {fmt(med([r['tool_calls'] for r in rs]), '')} · "
                         f"{fmt(med([r['search_calls'] for r in rs]), '')} · {fmt(med([r['read_calls'] for r in rs]), '')} · "
                         f"{med([r['seconds'] for r in rs]):.0f}s · {statistics.mean(r['correct'] for r in rs)*100:.0f}%")
        lines.append(f"| `{t}` | " + " | ".join(cells) + " |")
    lines += ["", "A difference smaller than the noise row is not a result: add reps (`--reps`)."]
    return "\n".join(lines) + "\n"


# categorical slots (dataviz reference palette), fixed order by arm position; light / dark
SERIES = [("#257de0", "#338ced"), ("#f47230", "#e76624"), ("#00b894", "#00a888"), ("#6a4ce2", "#9887ef"),
          ("#ee7fac", "#e24d8b"), ("#008a17", "#0aac23")]


def report_html(summary, by, labels, meta):
    arms = list(summary)
    base = summary.get("baseline")
    css_vars_l = "".join(f"--s{i}:{c[0]};" for i, c in enumerate(SERIES))
    css_vars_d = "".join(f"--s{i}:{c[1]};" for i, c in enumerate(SERIES))
    tiles = []
    for key, label, unit, lower in [m for m in METRICS if m[0] in ("tokens", "cost", "seconds", "tool_calls")]:
        best = None
        if base:
            for a in arms:
                if a == "baseline":
                    continue
                d = pct(summary[a][key + "_sum"], base[key + "_sum"])
                if d is not None and (best is None or d < best[1]):
                    best = (a, d)
        sub = (f"best: {html.escape(labels.get(best[0], best[0]))} {fmt_pct(best[1])} vs baseline" if best
               else "only the baseline measured so far")
        val = fmt(base[key + "_sum"], unit) if base else "—"
        tiles.append(f'<div class="tile"><div class="tl">{html.escape(label.replace(" per task", ""))} · whole suite</div><div class="tv">{val}</div>'
                     f'<div class="ts">baseline · {sub}</div></div>')
    charts = []
    for key, label, unit, lower in METRICS + [("correct", "Correct answers", "%", False)]:
        vals = [(a, summary[a][key] * (100 if key == "correct" else 1)) for a in arms]
        top = max([v for _, v in vals] + [1e-9])
        rows = []
        for i, (a, v) in enumerate(vals):
            w = max(0.5, 100 * v / top)
            d = pct(summary[a][key], base[key]) if base and a != "baseline" else None
            shown = f"{v:.0f}%" if key == "correct" else fmt(v, unit)
            tip = html.escape(f"{labels.get(a, a)}: {shown}" + (f" ({fmt_pct(d)} vs baseline)" if d is not None else ""))
            rows.append(f'<div class="row" title="{tip}"><div class="rl">{html.escape(labels.get(a, a))}</div>'
                        f'<div class="track"><div class="bar" style="width:{w:.1f}%;background:var(--s{i % len(SERIES)})"></div></div>'
                        f'<div class="rv">{shown}{"" if d is None else f" <span class=d>{fmt_pct(d)}</span>"}</div></div>')
        hint = "lower is better" if lower else "higher is better"
        charts.append(f'<section class="chart"><h3>{html.escape(label)} <small>{hint}</small></h3>{"".join(rows)}</section>')
    md = report_md(summary, by, labels, meta)
    table_rows = []
    for line in md.splitlines():
        if line.startswith("|") and not line.startswith("|---"):
            cells = [c.strip() for c in line.strip("|").split("|")]
            tag = "th" if not table_rows else "td"
            table_rows.append("<tr>" + "".join(f"<{tag}>{html.escape(c)}</{tag}>" for c in cells) + "</tr>")
        elif table_rows and not line.startswith("|"):
            break
    return f"""<!doctype html><html><head><meta charset="utf-8"><title>Odin native intelligence benchmark</title>
<style>
.viz-root{{color-scheme:light;--bg:#fff;--t1:#191919;--t2:#666;--grid:#e6e6e6;{css_vars_l}
font:14px -apple-system,BlinkMacSystemFont,"Segoe UI",sans-serif;background:var(--bg);color:var(--t1);margin:0;padding:24px 32px}}
@media (prefers-color-scheme:dark){{.viz-root{{color-scheme:dark;--bg:#191919;--t1:#efefef;--t2:#9c9c9c;--grid:#333;{css_vars_d}}}}}
h1{{font-size:20px;margin:0 0 4px}} .meta{{color:var(--t2);margin-bottom:20px}}
.tiles{{display:grid;grid-template-columns:repeat(4,1fr);gap:12px;margin-bottom:24px}}
.tile{{border:1px solid var(--grid);border-radius:10px;padding:12px}} .tl{{color:var(--t2);font-size:12px}}
.tv{{font-size:26px;font-weight:600;margin:4px 0}} .ts{{color:var(--t2);font-size:12px}}
.grid{{display:grid;grid-template-columns:repeat(auto-fill,minmax(420px,1fr));gap:16px 28px}}
.chart h3{{font-size:13px;margin:0 0 8px}} .chart small{{color:var(--t2);font-weight:400}}
.row{{display:grid;grid-template-columns:190px 1fr 110px;align-items:center;gap:8px;padding:3px 0}}
.row:hover{{background:color-mix(in srgb,var(--grid) 50%,transparent)}}
.rl{{color:var(--t2);font-size:12px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}}
.track{{height:14px}} .bar{{height:14px;border-radius:0 4px 4px 0}}
.rv{{font-size:12px;font-variant-numeric:tabular-nums}} .d{{color:var(--t2)}}
table{{border-collapse:collapse;margin-top:28px;font-size:12px}} td,th{{border-bottom:1px solid var(--grid);padding:4px 10px;text-align:left}}
</style></head><body class="viz-root">
<h1>Native intelligence — what it changes</h1>
<div class="meta">{html.escape(meta['date'])} · model {html.escape(meta['model'])} · commit {html.escape(meta['commit'][:10])} ·
{meta['tasks']} tasks × {meta['reps']} reps per arm · medians over tasks · Δ vs baseline</div>
<div class="tiles">{"".join(tiles)}</div>
<div class="grid">{"".join(charts)}</div>
<h3>Table</h3><table>{"".join(table_rows)}</table>
</body></html>
"""


def write_reports(out: Path, runs, suite):
    arms_order = [a["id"] for a in suite["arms"]]
    labels = {a["id"]: a.get("label", a["id"]) for a in suite["arms"]}
    summary, by = summarize(runs, arms_order)
    meta = {"date": dt.date.today().isoformat(), "model": runs[0]["model"] if runs else suite["model"],
            "commit": runs[0]["commit"] if runs else suite["repo"]["commit"],
            "tasks": len({r["task"] for r in runs}), "reps": max([r["rep"] for r in runs], default=0) + 1}
    (out / "report.md").write_text(report_md(summary, by, labels, meta))
    (out / "report.html").write_text(report_html(summary, by, labels, meta))
    (out / "summary.json").write_text(json.dumps({"meta": meta, "arms": summary}, indent=2))
    return summary


def compare(old_path: Path, new_path: Path):
    old, new = load_runs(old_path), load_runs(new_path)
    so, _ = summarize(old, [])
    sn, _ = summarize(new, [])
    for arm in sn:
        if arm not in so:
            continue
        print(f"== {arm}")
        for key, label, unit, _ in METRICS:
            print(f"  {label:45s} {fmt(so[arm][key], unit):>9s} -> {fmt(sn[arm][key], unit):>9s}  {fmt_pct(pct(sn[arm][key], so[arm][key]))}")
        print(f"  {'Correct answers':45s} {so[arm]['correct']*100:8.0f}% -> {sn[arm]['correct']*100:8.0f}%")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--suite", type=Path, default=DEFAULT_SUITE)
    ap.add_argument("--arms-dir", type=Path, default=DEFAULT_ARMS_DIR)
    ap.add_argument("--repo", type=Path, default=ROOT, help="the repository the suite's commit is in")
    ap.add_argument("--work", type=Path, default=Path(os.environ.get("TMPDIR", "/tmp")) / "odin-bench")
    ap.add_argument("--out", type=Path, default=None, help="default build-bench/intel/<date>")
    ap.add_argument("--arms", default="", help="comma list (default: every arm whose files exist)")
    ap.add_argument("--tasks", default="", help="comma list of task ids")
    ap.add_argument("--reps", type=int, default=3)
    ap.add_argument("--model", default="")
    ap.add_argument("--report-only", action="store_true")
    ap.add_argument("--reparse", action="store_true", help="recompute runs.jsonl from raw/ (after a metric changes), then report")
    ap.add_argument("--dry-run", action="store_true", help="print the plan, run nothing")
    ap.add_argument("--compare", nargs=2, type=Path, metavar=("OLD_RUNS", "NEW_RUNS"))
    a = ap.parse_args()

    if a.compare:
        compare(*a.compare)
        return 0
    suite = json.loads(a.suite.read_text())
    if a.model:
        suite["model"] = a.model
    out = a.out or ROOT / "build-bench/intel" / dt.date.today().isoformat()
    out.mkdir(parents=True, exist_ok=True)
    runs_file = out / "runs.jsonl"
    if a.reparse:
        expect = {t["id"]: t.get("expect") for t in suite["tasks"]}
        fixed = []
        for r in load_runs(runs_file):
            m = parse_stream((out / "raw" / f"{r['run']}.jsonl").read_text().splitlines())
            for k in ("run", "arm", "task", "kind", "rep", "model", "commit", "t"):
                m[k] = r[k]
            m["seconds"] = m["seconds"] or r["seconds"]
            m["correct"] = grade(m["answer"], expect.get(r["task"]))
            fixed.append(json.dumps(m))
        runs_file.write_text("\n".join(fixed) + "\n")
    if a.report_only or a.reparse:
        write_reports(out, load_runs(runs_file), suite)
        print(out / "report.html")
        return 0

    env = {"arms_dir": a.arms_dir.resolve(), "repo": a.repo.resolve(), "out": out.resolve()}
    wanted = set(filter(None, a.arms.split(",")))
    arms = []
    for arm in suite["arms"]:
        if wanted and arm["id"] not in wanted:
            continue
        req = arm.get("requires")
        if req and not Path(expand(req, env)).exists():
            print(f"skip arm {arm['id']}: {expand(req, env)} missing (the feature is not ready yet)", file=sys.stderr)
            continue
        arms.append(arm)
    tasks = [t for t in suite["tasks"] if not a.tasks or t["id"] in a.tasks.split(",")]
    plan = [(arm, t, r) for r in range(a.reps) for arm in arms for t in tasks]  # reps outermost: arms interleave in time
    done = {r["run"] for r in load_runs(runs_file)}
    todo = [p for p in plan if f"{p[0]['id']}__{p[1]['id']}__{p[2]}" not in done]
    print(f"{len(plan)} runs planned, {len(plan) - len(todo)} already done, model {suite['model']}", file=sys.stderr)
    if a.dry_run:
        for arm, t, r in todo:
            print(f"  {arm['id']:10s} {t['id']:24s} rep {r}")
        return 0
    repo_dir = prepare_repo(a.repo, suite["repo"]["commit"], a.work)
    for i, (arm, t, r) in enumerate(todo, 1):
        m = run_one(arm, t, r, suite, repo_dir, out, env)
        with runs_file.open("a") as f:
            f.write(json.dumps(m) + "\n")
        print(f"[{i}/{len(todo)}] {arm['id']:10s} {t['id']:24s} rep {r}: {m['tokens']:>8d} tok  {m['tool_calls']:>3d} tools  "
              f"{m['seconds']:6.1f}s  ${m['cost']:.3f}  correct {m['correct']*100:.0f}%", file=sys.stderr)
    write_reports(out, load_runs(runs_file), suite)
    print(out / "report.md")
    print(out / "report.html")
    return 0


if __name__ == "__main__":
    sys.exit(main())
