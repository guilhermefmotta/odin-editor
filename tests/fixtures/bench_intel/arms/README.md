# bench_intel arms

`scripts/bench_intel.py` runs an arm only when its file here exists (see
`docs/plans/native-intelligence-metrics.md`):

- `graph-mcp.json`: an MCP config (`{"mcpServers": {...}}`) that gives the engine Odin's `graph_*`
  tools for the benchmark worktree (N1/N2).
- `condense-settings.json`: Claude Code settings with the PreToolUse hook that routes Bash through
  `odin-editor --condense` (N5).
- `modes.txt`: the Lean + Terse mode text at the level under test (N6).
