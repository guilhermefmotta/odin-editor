# AI engines

The editor runs its AI sessions through an **engine**. Claude Code is the only one today
(`src/engine/claude_engine.*`); the UI (session tab, chat, AI CHANGES, Builds, the team,
the explorer's places) talks to the interfaces in `src/engine/engine.hpp`, not to a CLI.

## The interfaces

| Interface | What it does | Claude Code |
|---|---|---|
| `EngineSession` | one live session: `start` (new or resumed), `send` a turn (text + images), `interrupt`, `set_model`, `set_permission_mode`, `answer_permission`, `answer_questions`; hands the UI `engine::Event`s on the UI thread | `ClaudeEngineSession`: `claude -p` in stream-json, the reader thread, the handshake, control requests |
| `HistoryProvider` | where the past sessions' transcripts are (per folder, all of them, a session's subagents) | `ClaudeHistory`: `~/.claude/projects` |
| `ConfigProvider` | the user's agents, skills, MCP servers and setup text (the team and the workflow review read it) | `ClaudeConfig`: `~/.claude`, `.claude/agents`, plugins, `CLAUDE.md` |
| `Integration` | what the editor installs into the engine (plugin, hooks, its MCP server) and the events log its hooks write | `ClaudeIntegration`: `claude plugin …` |
| `Engine` | id, display name, `available()`, `new_session()` and the three providers | `ClaudeEngine` (`"claude"`) |

## Events

`engine::Event` is what a session tells the UI. Two ways to produce them:

- **`Line`**: one line of stream-json, as is. The conversation model (`claude::Conversation`)
  reads that format natively; Claude Code uses this path, so nothing is translated.
- **Typed events**: `Init`, `Text`, `Thinking`, `ToolStarted` / `ToolFinished` (with `parent`
  for a subagent's steps), `TaskStarted` / `TaskProgress` / `TaskEnded` (background agents and
  commands), `TurnResult` (cost, duration, tokens), `Notice`. `Conversation::apply(const
  engine::Event&)` maps them onto the same model, so the chat, the teammates' bubbles, AI
  CHANGES, Builds and the activity work unchanged.

Session-level events: `Ready` (models and the permission mode after the handshake),
`ApprovalRequest` (a tool to allow or a question to answer, in the can_use_tool shape) and
`Exited` (exit code and the tail of stderr).

## Adding an engine

1. `src/engine/<name>_engine.{hpp,cpp}`: a `…Session : EngineSession` that runs the CLI and
   turns its output into typed events (or `Line`s if it speaks stream-json), a
   `…History : HistoryProvider`, a `…Config : ConfigProvider`, a `…Integration : Integration`
   (they may return empty values at first) and a `…Engine : Engine` that owns them.
2. Register it in `engine::register_builtin()` (`src/engine/claude_engine.cpp`):
   `r.add(std::make_unique<MyEngine>());`
3. Choose it with `[ai] engine = "<id>"` in `editor.toml`. A session remembers its engine (the
   `engine` column of `sessions.tsv`), so old sessions keep resuming on theirs.

`tests/fake_engine.hpp` is a scripted `EngineSession` (no process): a test gives it events and
checks what the model makes of them (`test_engine_events` in `tests/unit_core.cpp`).

## What stays Claude-specific on purpose

- The conversation model's native format is stream-json (other engines map onto it).
- Reading a transcript file (`ai_changes`, `load_transcript`, the subagent viewer) parses
  Claude Code's `.jsonl` format; another engine's history would need its own reader.
- The workflow review prompt and Maestro's instructions talk about Claude Code features
  (agents, `CLAUDE.md`, the Agent tool).
- The editor's plugin, its hooks and the "Claude" panel.
