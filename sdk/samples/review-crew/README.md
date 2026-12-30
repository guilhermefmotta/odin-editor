# Review Crew (sample plugin)

Bots and skills as a plugin: everything here is data Odin applies at once (and takes out when the
plugin is disabled), on every engine.

- `bots/*.md`: two bots (Scribe, Docsy), the teammate format of `<config>/teammates`.
- `skills/release-notes`: a skill (SKILL.md), copied into Odin's own skills, which every engine gets.
- `flows/crew-review.yml`, `routines.toml`: a flow and a routine (off until you turn it on).
- `[contributes]` lsp / dap / engines / run / mcp: a language server, a debug adapter, an ACP engine, a
  run target and an MCP server for the bots (the commands are examples: install the programs to use them).
- `main.lua`: the one command, run by the plugin host.
