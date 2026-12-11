# AI engines

The editor runs its AI sessions through an **engine**: Claude Code (`src/engine/claude_engine.*`),
and any agent that speaks the Agent Client Protocol (`src/engine/acp_engine.*`): Codex, Antigravity (`agy`), Gemini CLI (legacy),
OpenCode and Kiro built in, others from `[ai.engines.<id>]` in `editor.toml`.

## Choosing the engine

| Where | What it does |
|---|---|
| Settings › AI | *Default engine* (`[ai] engine`): new sessions start on it. One card per engine: installed or not, where, its version, needs a login (with the install / login command and a Copy button), *Make Default*, *Configure* (command, arguments, environment, default model: `[ai.engines.<id>]`). *Check Again* looks again. |
| New session (the **+** of AI SESSIONS, "AI: New Session...", the start screen's New) | a sheet: the engines as a segmented control (the default one picked; Tab / Shift+Tab cycle; `—` not installed, `⚠` needs a login), the status of the picked one, then the folder. "Codex: New Session..." and the like open it with that engine picked. |
| A session's header | the engine pill (`Codex ▾`) next to the model and the permission mode. A session keeps its engine; the pill's menu has *Continue in <engine>…* for the others (also "AI: Continue This Session in Another Engine..."): a new session in the same folder, as the same bot, with a handoff of the conversation (`claude/handoff`: the first request, the latest exchanges, the files changed) drafted in its composer. It is never sent by itself. |
| A bot | `engine: codex` in its frontmatter (the editor's own bots) or the bot form's *Engine* row (saved in `looks.json` for agents the editor did not write): a session started as that bot runs on it. A bot Claude Code delegates to inside a session (the Agent tool) still runs in that session. |

The status bar and the composer name the engine: "✦ Codex idle", "Message Codex…" ("AI" when
sessions of several engines are open). Claude Code's own features keep their name: the "Claude"
panel and its plugin, `claude --resume` in a terminal (hidden for other engines), the resume
picker of Claude Code's history.

What is installed is found once in the background (`engine/engine_detect`: `which`, the program's
`--version`, whether a credential file or variable exists) and kept; the UI only reads it. Settings
looks again each time it opens. Nothing is spawned per frame; `npx` is never asked for a version
(it would download the adapter).

A session's record keeps its engine (`sessions.tsv`; no engine written means Claude Code), so
changing the default never moves old sessions to another engine.

## Built-in profiles (`src/engine/engine_catalog.cpp`)

| id | Runs | Modes (editor → agent) | Logged in when |
|---|---|---|---|
| `claude` | `claude -p` (stream-json) | its own | (not checked) |
| `codex` | `codex-acp`, else `npx -y @agentclientprotocol/codex-acp` | manual, plan → `read-only`; acceptEdits, auto → `auto` (or `agent`, `workspace-write`); bypass → `full-access` (or `agent-full-access`) | `~/.codex/auth.json`, `CODEX_API_KEY`, `OPENAI_API_KEY` |
| `agy` | `agy acp` (Antigravity, Google's agent) | manual → `default`; plan → `plan`; acceptEdits → `accept-edits`; auto, bypass → `auto` | not checked (sign in once with `agy`) |
| `gemini` (legacy: listed only when installed; individual Google accounts get "client no longer supported" on session/new — use `agy`) | `gemini --acp` | manual → `default`; plan → `plan`; acceptEdits, auto → `auto_edit`; bypass → `yolo` | `~/.gemini/oauth_creds.json`, `GEMINI_API_KEY`, `GOOGLE_API_KEY`, `GOOGLE_GENAI_USE_VERTEXAI` |
| `opencode` | `opencode acp` | plan → `plan`; the others → `build` | `~/.local/share/opencode/auth.json` |
| `kiro` | `kiro-cli acp` | its agents are its modes (the bot) | (not checked) |

`[ai.engines.<id>]` changes one (`name`, `command`, `args`, `env`, `model`, `client_fs`; for
`claude` only `name` and `model`) or adds an agent of yours. A `command` of your own replaces the
npx fallback. The header's mode popup offers the modes a profile maps; the agent's current mode
is shown as the editor's. An engine whose profile maps no modes keeps its own.

### Codex

Codex runs through its ACP adapter, [agentclientprotocol/codex-acp](https://github.com/agentclientprotocol/codex-acp)
(the successor of `@zed-industries/codex-acp`, archived in July 2026), chosen over a native client
of `codex app-server` because the adapter is maintained and gives the editor everything through the
ACP client it already has: messages and reasoning, commands and edits with their diffs, approvals
(the editor's permission cards, approval rules and inbox), the plan, models (the adapter's
`model` config option), modes, images, resuming (`session/load`), and the session's cost
(`usage_update`). The editor's MCP server goes in `session/new` as for every ACP agent: the
editor never writes `~/.codex/config.toml` and sets no `CODEX_HOME`; the adapter reads the user's
Codex configuration and login itself. Models are not hard-coded: the adapter lists them.

Install: `npm install -g @agentclientprotocol/codex-acp` (or nothing: npx fetches it at the first
session), and log in once with `codex login` or set `OPENAI_API_KEY` / `CODEX_API_KEY`.

Tested with a scripted adapter of the same shape (`tests/fakes/fake_codex_acp.py`, run by
`tests/unit_engines.cpp` with any python 3, Unix and Windows); not yet against the real adapter. The UI (session tab, chat, AI CHANGES, Builds, the team,
the explorer's places) talks to the interfaces in `src/engine/engine.hpp`, not to a CLI.

## Models (per bot, per step)

A bot has an `engine:` and a `model:` (its frontmatter; for an agent of Claude Code `model:` is
Claude's own field). The bot form asks for the **Engine** first, then **Models ▾** lists the
models that engine advertises — Claude Code's handshake (`claude-opus-5-5`, `claude-fable-5-2`…),
an ACP agent's `model` config option or `models` (Codex: `gpt-5`, `astra`…) — read from its sessions
and cached in `<config>/models.json`; **↻** asks the engine again (a session started for its
handshake only, no prompt). A model can be typed too. Flow steps and `delegate` take `engine:` /
`model:` the same way (docs/flows.md). A model is matched to the engine's list in any case, by
value, label or a word of it (`astra`, `fable`); one the engine does not offer to your account is
an error that lists what it offers. Nothing is hard-coded: an engine's own list is the truth.

## Persona: who a bot is on another engine

Claude Code runs a bot as itself (`claude --agent <id>`). On any other engine the bot's **Persona**
(the bot form, under Model; frontmatter `persona:`, or Odin's override in `looks.json` for an agent
file Odin did not make) says who it is there:

| Persona | What the session gets |
|---|---|
| **Auto** (default) | the engine's own agent of the bot's name when it has one, else the bot's definition carried |
| **Carry its definition** | always the bot's definition, carried |
| **`<engine>` agent: `<name>`** | that agent of the engine's own (carried instead, with a note, when it is gone) |

- **Native agents**, found in the engine's own files: Antigravity — `<repo>/.agents/agents/<name>.md`
  (or `<name>/agent.md|agent.json`, also `.agent`, `_agents`), `~/.gemini/config/agents`; launched as
  `agy acp --agent <name>` (its `session/new` lists no agents among its modes or config options).
  OpenCode — `~/.config/opencode/agent/*.md`, `<repo>/.opencode/agent/*.md`, as the session's ACP
  mode. Kiro — `~/.kiro/agents`, `<repo>/.kiro/agents`, as the mode (Auto also uses the `odin-<id>`
  agent Odin publishes). Claude Code — `~/.claude/agents`, `<repo>/.claude/agents` (`--agent`).
  Codex and the Gemini CLI have no agents of their own: their bots always carry.
- **Carried**: the first prompt of a new session starts with a `<bot name="…" from="…">` block —
  who it is, what it is for, its instructions (an Odin bot's whole prompt: tone, notes; a Claude
  agent file's body) and its tools in the engine's words ("You may only read files, search files.
  Never edit or create files, run shell commands or use the web"). A resumed session is not sent it
  again. The chat shows only what was typed.
- Where it shows: the bot form ("→ persona: agy/revisor", "→ carried from Claude impl.md"), the
  bot's card in the Team window, and the Flow node's **Context sent**.
- Maestro, the face of every session, carries nothing to another engine unless its Persona is set.

Code: `src/team/persona.cpp` (pure: discovery, the plan, the carried text; tests in
`tests/unit_engines.cpp`), `apply_native_agent` in `engine_catalog.cpp`, `AgentSession::set_persona`.

## Adding a custom ACP engine

Any agent that speaks the Agent Client Protocol is an engine with a few lines of `editor.toml`
(Settings › AI › *Configure* writes the same):

```toml
[ai.engines.myagent]
name = "My Agent"                       # how the UI names it
command = "my-agent"                    # its program (on the PATH, or a full path)
args = ["--acp"]                        # what makes it speak ACP on stdin / stdout
env = ["MY_AGENT_TOKEN=..."]            # extra environment (optional)
model = "my-model"                      # the model its sessions start with (optional)
client_fs = false                       # let it read / write files through the editor (optional)
```

Its id (`myagent`) is then usable everywhere: the new-session sheet, a bot's `engine:`, a flow
step's `engine:`, `delegate`'s `engine`. An id nobody configured is reported with this snippet
(flow validation, `delegate`), never a crash. A *model* of an existing engine is not an engine:
`engine: codex` + `model: astra`, not `engine: astra`.

## The interfaces

| Interface | What it does | Claude Code |
|---|---|---|
| `EngineSession` | one live session: `start` (new or resumed), `send` a turn (text + images), `interrupt`, `set_model`, `set_permission_mode`, `answer_permission`, `answer_questions`; hands the UI `engine::Event`s on the UI thread | `ClaudeEngineSession`: `claude -p` in stream-json, the reader thread, the handshake, control requests |
| `HistoryProvider` | where the past sessions' transcripts are (per folder, all of them, a session's subagents) | `ClaudeHistory`: `~/.claude/projects` |
| `ConfigProvider` | the user's agents, skills, MCP servers and setup text (the team and the workflow review read it) | `ClaudeConfig`: `~/.claude`, `.claude/agents`, plugins, `CLAUDE.md` |
| `Integration` | what the editor installs into the engine (plugin, hooks, its MCP server) and the events log its hooks write | `ClaudeIntegration`: `claude plugin …` |
| `Engine` | id, display name, `available()`, `new_session()` and the three providers | `ClaudeEngine` (`"claude"`) |

## Slash commands, MCP servers, sign-in, status (what an engine offers beyond turns)

Each engine has its own commands and its own way to sign in; the composer's `/` list, the
Connectors tab, the chat's "needs sign-in" notice and the status sheet are generic UI driven by
`engine.hpp`, and hide what an engine cannot do:

| Interface | What it is | Claude Code | ACP engines |
|---|---|---|---|
| `Command` {name, description, args_hint, kind, ui, source, aliases} | one slash command. `Passthrough`: sent as typed; `UiAction`: the editor does it (`ui`: `connectors`, `login`, `permissions`, `team`, `plugins`, `settings`, `model`, `resume`, `status`, `clear`); `Unsupported`: needs the engine's own terminal UI (a terminal opens) | the initialize answer's `commands` and the `commands_changed` message, merged with `slash::claude_builtin()` | `available_commands_update`, merged with `slash::editor_common()` |
| `Event::Commands` | the whole list now (`AgentSession::commands()`; before the engine says it: `Engine::builtin_commands()`) | | |
| `Capabilities` | `mcp_status`, `mcp_auth`, `mcp_reconnect`, `mcp_toggle`, `login`, `status` | all | `login` when `initialize` gave `authMethods` |
| `mcp_refresh()` → `Event::McpStatus` | every server: `McpServerState` {name, status `connected` / `failed` / `needs-auth` / `pending` / `disabled`, error, transport, scope, tools} | control request `mcp_status`; each turn's init line too | — |
| `mcp_authenticate(server)` → `Event::AuthUrl` | a page to open in the browser; the engine finishes the sign-in and reconnects | `mcp_authenticate` {serverName} → {authUrl, requiresUserAction, callbackExpected, redirectScheme: "localhost", callbackPort, state}: the CLI listens on localhost for the redirect, stores the token, reconnects the server | — |
| `mcp_reconnect(server)`, `mcp_toggle(server, on)` → `Event::OpResult` | | `mcp_reconnect` {serverName}, `mcp_toggle` {serverName, enabled} (Claude Code keeps the choice per project in its own config) | — |
| `login()` → `AuthUrl`, then `OpResult "login"` | the engine's own sign-in from a session | `claude_authenticate` {loginWithClaudeAi} → {manualUrl, automaticUrl}, then `claude_oauth_wait_for_completion` → {account: {email}} | ACP `authenticate` {methodId: the first of `authMethods`} |
| `request_status()` → `Event::Status` | {model, context: {totalTokens, maxTokens, percentage, categories}, cost_text} | `get_context_usage` {detail: "summary"} and `get_session_cost` | — |
| `Engine::login_command()`, `mcp_login_command(server)` | the terminal fallbacks | `claude auth login`, `claude mcp login <server>` | the profile's `login` (`codex login`, `opencode auth login`…) |

`engine/slash_commands.*` is the pure part (parsing "/name args", the merge, the routing, the
composer's filter, MCP status mapping; tests in `tests/unit_engines.cpp`). Claude Code headless
(`claude -p`, checked against 2.1.337) runs `/compact`, `/context`, `/usage` (`/cost`), `/model x`,
`/config key=value`, `/rename`, `/init`, skills and custom / plugin commands itself, answers
`/mcp` with a one-line summary, and refuses `/login`, `/permissions`, `/status`, `/resume`,
`/plugin` ("isn't available in this environment"); `/agents` is removed. The editor maps those:
/mcp → Connectors (`/mcp reconnect|enable|disable|auth <server>` through the control requests),
/login → the sign-in, /permissions → Settings › Claude Code (approval rules), /agents → Team,
/plugin → Packs & templates, /config (no arguments) → Settings › AI, /model (no arguments) → the
model popup, /resume → the session switcher, /status /cost /context /usage → the status sheet,
/clear → a new session in the same folder (the CLI's own /clear swaps the session id). Anything
else is sent as typed. MCP sign-in: *Authenticate* (Connectors, the chat's 🔑 notice) asks the
session; the server's status is asked again every few seconds until it connects. When that
cannot start, *Sign in in a terminal* runs the engine's `mcp_login_command`; the token is the
engine's (shared by every session), and the session reconnects the server every few seconds for
up to ten minutes until it connects. Tested with `tests/fakes/fake_claude_mcp.py`.

## Events

`engine::Event` is what a session tells the UI. Two ways to produce them:

- **`Line`**: one line of stream-json, as is. The conversation model (`claude::Conversation`)
  reads that format natively; Claude Code uses this path, so nothing is translated.
- **Typed events**: `Init`, `Text`, `Thinking`, `ToolStarted` / `ToolFinished` (with `parent`
  for a subagent's steps), `TaskStarted` / `TaskProgress` / `TaskEnded` (background bots and
  commands), `TurnResult` (cost, duration, tokens), `Notice`. `Conversation::apply(const
  engine::Event&)` maps them onto the same model, so the chat, the bots' bubbles, AI
  CHANGES, Builds and the activity work unchanged.

Session-level events: `Ready` (models and the permission mode after the handshake),
`Commands`, `McpStatus`, `AuthUrl`, `Status`, `OpResult` (above),
`ApprovalRequest` (a tool to allow or a question to answer, in the can_use_tool shape) and
`Exited` (exit code and the tail of stderr).

## Adding an engine

1. `src/engine/<name>_engine.{hpp,cpp}`: a `…Session : EngineSession` that runs the CLI and
   turns its output into typed events (or `Line`s if it speaks stream-json), a
   `…History : HistoryProvider`, a `…Config : ConfigProvider`, a `…Integration : Integration`
   (they may return empty values at first) and a `…Engine : Engine` that owns them.
2. Register it in `engine::register_builtin()` (`src/engine/claude_engine.cpp`):
   `r.add(std::make_unique<MyEngine>());`, and give it a profile (`profile_of()`).
3. Choose it in Settings › AI or with `[ai] engine = "<id>"` in `editor.toml`. A session remembers
   its engine (the `engine` column of `sessions.tsv`), so old sessions keep resuming on theirs.

A built-in profile goes in `builtin_profiles()` (`src/engine/engine_catalog.cpp`); an ACP agent
needs nothing else.

`tests/fake_engine.hpp` is a scripted `EngineSession` (no process): a test gives it events and
checks what the model makes of them (`test_engine_events` in `tests/unit_core.cpp`).

## What stays Claude-specific on purpose

- The conversation model's native format is stream-json (other engines map onto it).
- Reading a transcript file (`ai_changes`, `load_transcript`, the subagent viewer) parses
  Claude Code's `.jsonl` format; another engine's history would need its own reader.
- The workflow review prompt and Maestro's instructions talk about Claude Code features
  (agents, `CLAUDE.md`, the Agent tool).
- The editor's plugin and its hooks (LIVE BOTS shows the editor's own sessions on every engine,
  but a session started by hand in a terminal only for Claude Code).

## ACP engines (Codex, Antigravity, OpenCode, Kiro...)

The model pickers (bot form, Team card) ask an engine for its models with a throwaway
session: `initialize` + `session/new` in a temp folder, no prompt; `models.availableModels` and the `model`
config option are read and cached in `<config>/models.json`. When it cannot list them (30 s), the form shows
why (its session/new error, else its stderr's last error line) with Retry and Open login. Antigravity keeps
every session/new as a conversation: the probe deletes its own (`agy conversations clean -y <id>`).

`AcpEngine` runs an agent's command and speaks [ACP](https://agentclientprotocol.com) (JSON-RPC
2.0, one message per line on stdin / stdout). `engine/acp_protocol.*` is the pure client
(unit tested in `tests/unit_acp.cpp`, end to end with `tests/fakes/fake_acp_agent.py`):

| ACP | What the editor makes of it |
|---|---|
| `initialize` | protocol 1; `clientCapabilities.fs` only with `client_fs = true` (writes refused outside the session's folder); no terminals |
| `session/new` | `cwd`, `mcpServers` = the editor's own (`odin-editor --mcp` with the session's IPC env); Kiro: `_meta.kiro.modeId` (the published bot) |
| `session/resume`, `session/load` | reopening a session (load's replay is not shown again: the transcript has it); neither: a new agent session, the editor keeps its id |
| `session/prompt` | a turn (text, images when `promptCapabilities.image`); its response ends the turn (a `result` line) |
| `agent_message_chunk`, `agent_thought_chunk` | stream-json deltas, then one `assistant` message |
| `tool_call`, `tool_call_update` | an `assistant` `tool_use` named Edit / Write / Read / Bash / Grep / WebFetch (else the call's name), its end a `user` `tool_result`; a diff becomes Claude's `toolUseResult` (`structuredPatch`, `originalFile` when it is the whole file) for AI CHANGES |
| `plan` | a `TodoWrite` call (the plan checklist) |
| `session/request_permission` | a `can_use_tool` request (the approval card, the inbox, the approval rules); the answer picks the agent's `allow_once` / `allow_always` / `reject_once` option |
| `session/cancel` | Stop / Esc; pending permissions answered `cancelled` |
| models, modes | the `model` config option (`session/set_config_option`) or `models` (`session/set_model`); `session/set_mode` with the agent's own modes, or the editor's permission mode mapped by the profile |
| `usage_update` | the session's cost so far (USD) goes into the turn's `result` line |

The session's lines (without the deltas) are its transcript, in Claude's `.jsonl` shape, at
`<config>/acp-sessions/<engine>/<cwd as a folder name>/<id>.jsonl` (`AcpHistory`): the history,
AI CHANGES and the chat when it is opened again read it like a Claude transcript. Tool call ids
are made unique per run (an agent numbers them again after a resume).

Not mapped (yet): ACP subagent sessions and terminals.

Kiro's own files (`engine/kiro_model.*`, read only): agents (`~/.kiro/agents`, `.kiro/agents`, as
the team's roster when Kiro is the default engine; with Codex, Gemini or OpenCode as the default the team stays Claude Code's agents), MCP servers (`settings/mcp.json`, in
Connectors), steering, specs (the hub's Kiro tab). "Kiro: Publish the Team as Kiro Agents" writes
`~/.kiro/agents/odin-<id>.json` (only those; the `custom-editor-<id>.json` files of before the rename are removed when the team is published again).
