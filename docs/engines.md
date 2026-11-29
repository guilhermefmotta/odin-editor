# AI engines

The editor runs its AI sessions through an **engine**: Claude Code (`src/engine/claude_engine.*`),
and any agent that speaks the Agent Client Protocol (`src/engine/acp_engine.*`): Kiro built in,
others from `[ai.engines.<id>]` in `editor.toml`. The UI (session tab, chat, AI CHANGES, Builds, the team,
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

## ACP engines (Kiro, Gemini CLI, OpenCode...)

`AcpEngine` runs an agent's command and speaks [ACP](https://agentclientprotocol.com) (JSON-RPC
2.0, one message per line on stdin / stdout). `engine/acp_protocol.*` is the pure client
(unit tested in `tests/unit_acp.cpp`, end to end with `tests/fakes/fake_acp_agent.py`):

| ACP | What the editor makes of it |
|---|---|
| `initialize` | protocol 1; `clientCapabilities.fs` only with `client_fs = true` (writes refused outside the session's folder); no terminals |
| `session/new` | `cwd`, `mcpServers` = the editor's own (`custom_editor --mcp` with the session's IPC env); Kiro: `_meta.kiro.modeId` (the published teammate) |
| `session/resume`, `session/load` | reopening a session (load's replay is not shown again: the transcript has it); neither: a new agent session, the editor keeps its id |
| `session/prompt` | a turn (text, images when `promptCapabilities.image`); its response ends the turn (a `result` line) |
| `agent_message_chunk`, `agent_thought_chunk` | stream-json deltas, then one `assistant` message |
| `tool_call`, `tool_call_update` | an `assistant` `tool_use` named Edit / Write / Read / Bash / Grep / WebFetch (else the call's name), its end a `user` `tool_result`; a diff becomes Claude's `toolUseResult` (`structuredPatch`, `originalFile` when it is the whole file) for AI CHANGES |
| `plan` | a `TodoWrite` call (the plan checklist) |
| `session/request_permission` | a `can_use_tool` request (the approval card, the inbox, the approval rules); the answer picks the agent's `allow_once` / `allow_always` / `reject_once` option |
| `session/cancel` | Stop / Esc; pending permissions answered `cancelled` |
| models, modes | the `model` config option (`session/set_config_option`) or `models` (`session/set_model`); `session/set_mode` only for the agent's own modes |

The session's lines (without the deltas) are its transcript, in Claude's `.jsonl` shape, at
`<config>/acp-sessions/<engine>/<cwd as a folder name>/<id>.jsonl` (`AcpHistory`): the history,
AI CHANGES and the chat when it is opened again read it like a Claude transcript. Tool call ids
are made unique per run (an agent numbers them again after a resume).

Not mapped (yet): ACP subagent sessions and terminals; the cost of a turn (ACP has none).

Kiro's own files (`engine/kiro_model.*`, read only): agents (`~/.kiro/agents`, `.kiro/agents`, as
the team's roster when Kiro is the default engine), MCP servers (`settings/mcp.json`, in
Connectors), steering, specs (the hub's Kiro tab). "Kiro: Publish the Team as Kiro Agents" writes
`~/.kiro/agents/custom-editor-<id>.json` (only those).
