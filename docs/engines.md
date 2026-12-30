# AI engines

The editor runs its AI sessions through an **engine**: Claude Code (`src/engine/claude_engine.*`),
and any agent that speaks the Agent Client Protocol (`src/engine/acp_engine.*`): Codex, Antigravity (`agy`), Gemini CLI (legacy),
OpenCode and Kiro built in, others from `[ai.engines.<id>]` in `editor.toml`.

## Choosing the engine

| Where | What it does |
|---|---|
| Settings › AI | *Default engine* (`[ai] engine`): new sessions start on it. One card per engine: installed or not, where, its version, needs a login (with the install / login command and a Copy button), *Make Default*, *Configure* (command, arguments, environment, default model: `[ai.engines.<id>]`). *Check Again* looks again. |
| New session (the **+** of AI SESSIONS, "AI: New Session...", the start screen's New) | a sheet: *Runs on* the default engine (`[ai] engine`, never chosen here; *Change default…* opens Settings › AI) with its status (`—` not installed, `⚠` needs a login), then the folder. No command per engine. |
| A session's header | one pop-up button: "Claude", or "Claude + 1" when the session runs on several engines, with a dot while one of them works or waits. Its menu has each engine's model and permission mode, which one is the primary, which ones your messages go to, *Add Engine* and *Remove from Session*. A session is Odin's and runs on one engine or several at once |
| A bot | `engine: codex` in its frontmatter (the editor's own bots) or the bot form's *Engine* row (saved in `looks.json` for agents the editor did not write): the engine it **prefers**. Every bot works on every engine: where the one it prefers is missing, signed out or not one of those you picked, it runs on the session's engine (else the default one), and the status line says so. A bot Claude Code delegates to inside a session (the Agent tool) still runs in that session. |

The status bar and the composer name the engine: "✦ Codex idle", "Message Codex…" ("AI" when
sessions of several engines are open). Claude Code's own features keep their name: its plugin
(what feeds Live Bots with the Claude Code sessions of your terminals). "Continue in Terminal" runs the
engine's own CLI on the session (`Engine::resume_command`, from the profile's `resume_args` with `{id}`:
`claude --resume`, `codex resume`, `agy --conversation`, `kiro-cli chat --resume-id`, `opencode
--session`); an engine without one (Gemini CLI: its `--resume` takes no id) has no Terminal action.

What is installed is found once in the background (`engine/engine_detect`: `which`, the program's
`--version`, whether a credential file or variable exists) and kept; the UI only reads it. Settings
looks again each time it opens. Nothing is spawned per frame; `npx` is never asked for a version
(it would download the adapter).

A session's record keeps its engines (`sessions.tsv`: the primary in the `session` line, where no engine
written means Claude Code; a `lane` line per engine once there are several), so changing the default
never moves old sessions to another engine.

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
npx fallback. The header button's *Permissions* menu offers the modes a profile maps; the agent's current mode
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

**Node.js.** The adapter needs Node.js 22.15 or newer (it imports `node:zlib`'s zstd; an older
Node fails with `SyntaxError: The requested module 'node:zlib' does not provide an export named
'createZstdDecompress'`). When the PATH's `node` is older, Odin looks for a new enough one in the
version managers' folders (nvm, fnm, volta, asdf, mise, n, nvm-windows) and Homebrew's kegs and
puts it first on the adapter's PATH (`src/engine/node_runtime.*`, the profile's `min_node`; Gemini
CLI: 20). With none, the session says which version it needs instead of the stack trace.

Tested with a scripted adapter of the same shape (`tests/fakes/fake_codex_acp.py`, run by
`tests/unit_engines.cpp` with any python 3, Unix and Windows); not yet against the real adapter. The UI (session tab, chat, AI CHANGES, Builds, the team,
the explorer's places) talks to the interfaces in `src/engine/engine.hpp`, not to a CLI.

## Models (per bot, per step)

A bot has an `engine:` it prefers and a model on **each** engine:

```yaml
engine: codex        # preferred; elsewhere it runs just the same
models:
  claude: opus
  codex: gpt-5
  agy: gemini-pro
```

The old single `model:` still loads and speaks of the bot's own engine (for an agent of Claude Code it
is Claude's own field). One resolver decides every run (`team/bot_run`, `plan_run`: sessions, background
runs, delegations, flows, the queue, routines, the background service): the model asked for with the run,
else the workflow stage's, else `models[engine]`, else `model:` when it belongs to that engine, else the
engine's default. A model id of one engine is never sent to another. For an agent file Odin did not write
the models are kept in `looks.json`, its file untouched.

**Team: Engines and Models…** (also *Engines & models…* in the Team window) sets it all up: first the
engines you want to use, several if you like, then a grid with a row per bot, a column per engine and a
model in each cell, filled in with what they use now. The Odin Assistant does the same in chat
(`workflow_get`, then `workflow_set {engines, models}`; one bot: `teammate_set {id, models}`).

**Skills** belong to Odin, never to an engine: there is one list, and every bot and every session has all of
it on every engine, wherever the file lives (`~/.claude/skills`, `~/.codex/skills`,
`~/.gemini/config/skills`, `~/.agents/skills`, a project's `.claude/skills` or `.agents/skills`, a plugin,
Odin's own `<config>/skills`). How each engine gets the ones it does not find itself:

- **Claude Code:** a folder of Odin's per set of project folders, `<config>/claude-skills/…`, given with
  `--add-dir` (Claude Code loads an added folder's skills and watches it). Nothing is written into
  `~/.claude` or your repository.
- **Codex, Antigravity:** yours and Odin's are copied into their skills folder (a copy is stamped, one you
  edited or a skill of your own of that name is never overwritten). A project's or a plugin's are not
  copied, they would show up in your other projects: the session is told of them, with the file to read.
- **Kiro, OpenCode, an ACP agent of yours:** the session is told of all of them. A bot is given the ones it
  uses whole.

A skill made, edited or deleted while sessions are open reaches each one with its next message: the copies
are brought up to date and the engine is told what changed, with the file. Nothing to publish.

The bot form asks for the **Engine** first, then **Models ▾** lists the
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
  mode. Kiro — `~/.kiro/agents`, `<repo>/.kiro/agents`, as the mode. Claude Code — `~/.claude/agents`,
  `<repo>/.claude/agents` (`--agent`). The folders are each engine's `Setup::agent_dirs`; whether an
  engine can run one of its agents is its profile's (`agent_args`, `agent_as_mode`, Claude Code).
  Codex and the Gemini CLI have no agents of their own: their bots always carry.
- **Published bots**: Odin's own bots can be written into Kiro (`~/.kiro/agents/odin-<id>.json`),
  Antigravity (`~/.gemini/config/agents/odin-<id>.md`: `name`, `description`, the prompt) and OpenCode
  (`~/.config/opencode/agent/odin-<id>.md`: `description`, the prompt) when the user asks
  (`Setup::publish_agents`; publishing again removes the `odin-*` files of bots no longer there). Auto then
  runs the bot as its published `odin-<id>` agent; the user's agent lists leave those files out.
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
| `ConfigProvider` | the user's agents, skills, MCP servers and setup text (the team and the workflow review read it); every engine's answers come from its `engine::Setup` (`discover`, `setup_text`: the one place that knows its folders) | `ClaudeConfig`: `~/.claude`, `.claude/agents`, plugins, `CLAUDE.md` |
| `Integration` | what the editor installs into the engine (plugin, hooks, its MCP server) and the events log its hooks write | `ClaudeIntegration`: `claude plugin …` |
| `Engine` | id, display name, `available()`, `new_session()` and the three providers | `ClaudeEngine` (`"claude"`) |

### What the team reads of an engine

The team, Maestro's roster and the workflow review read **the engine in use**'s setup through
`engine::setup_of(id)`; nothing team-side names an engine's folders. Each `Setup` answers:

| Call | What | Claude Code | Codex | Antigravity | OpenCode | Kiro | Gemini CLI |
|---|---|---|---|---|---|---|---|
| `discover` | its agents as bots (`Teammate::origin` = its id), skills, MCP servers' names (no CLI run) | `~/.claude`, plugins, `.claude/agents` | skills, `config.toml`'s servers | its agents, skills, servers | its agents, servers | its agents, servers | servers |
| `setup_text` | the workflow review's text | `CLAUDE.md` (+ imports), agents, skills, hooks, scripts | `$CODEX_HOME/AGENTS.md`, `AGENTS.md` | `~/.gemini/GEMINI.md`, `GEMINI.md`, `AGENTS.md` | `~/.config/opencode/AGENTS.md`, `AGENTS.md` | steering | `~/.gemini/GEMINI.md`, `GEMINI.md` |
| `project_bots_dir` | where a project's bot made in Odin goes | `.claude/agents` | `.odin/agents` | `.odin/agents` | `.odin/agents` | `.kiro/agents` | `.odin/agents` |

The profile (`engine_catalog`) says the rest, the same way for every engine: `instructions_files` (the
files it reads itself: the flows carry the others' to it), `native_subagents` (Maestro on it hands work
to its own agents with its own subagent tool: Claude Code, Antigravity, OpenCode, Kiro), `lists_skills`
(it lists its skills to the model: a bot is told only the ones it relies on: Claude Code, Codex,
Antigravity) and `model_aliases` (models that work whether listed or not, with their names: Claude
Code's fable, opus, sonnet, haiku).

## Engines window

Each tool's own setup (MCP servers, skills, native agents, Odin's integration, the permission mode)
is behind one class, `engine::Setup` (`src/engine/engine_setup.hpp`), with an implementation per
engine (`engine::setup_of(id)`; a user's ACP agent gets the generic one: status, models,
permissions). The Engines window ("AI: Engines…", `src/engine/engines_window.cpp`,
`ui/panels/engines.xml`) shows a tab per engine with the same sections; the assistant's
`engine_setup_get`, `engine_mcp_add`, `engine_mcp_remove` call the same class.

| Engine | MCP servers listed from | Added / removed with | Agents | Skills | Integration |
|---|---|---|---|---|---|
| Claude Code | `~/.claude.json`, `.mcp.json`, plugins (the hub's reader) + the status sessions reported | `claude mcp add -s user\|project\|local -t … <name> [-e K=V…] -- <cmd> <args>` / `claude mcp remove -s <scope> <name>` | `.claude/agents` | the hub's list (user, project, plugins, Odin's) | the `odin` plugin |
| Codex | `codex mcp list --json` | `codex mcp add <name> [--env K=V] -- <cmd> …` / `--url`; `codex mcp remove` | — | `$CODEX_HOME/skills` | Odin's MCP server via `codex mcp add odin -- <exe> --mcp` |
| Antigravity | `~/.gemini/config/mcp_config.json` | `agy mcp add [--env K=V] [--type http] <name> -- <cmd> …`; `agy mcp remove` | `.agents/agents`, `~/.gemini/config/agents` | `~/.gemini/config/skills` | same, `agy mcp add` |
| Kiro | `~/.kiro/settings/mcp.json`, `<project>/.kiro/settings/mcp.json` | `kiro-cli mcp add --name … --scope global\|workspace --command … --args=[…] [--env K=V]` / `--url`; `kiro-cli mcp remove` | `.kiro/agents` | — | same, `kiro-cli mcp add` |
| OpenCode | `~/.config/opencode/opencode.json`, `<project>/opencode.json` (read only) | — (its `mcp add` is interactive) | `.opencode/agent(s)` | — | shown, not changed |
| Gemini CLI (legacy) | `~/.gemini/settings.json`, `<project>/.gemini/settings.json` (read only) | — | — | — | shown, not changed |

Rules: another tool's files are only READ (listing them needs no process and no health check of
every server); a change goes through the tool's own CLI or is reported unsupported (the window
hides the buttons, the tool says why). Environment values never leave the tool's file: only
their names are listed. The permission mode is the editor's: `[ai.engines.<id>] permission_mode`
in `editor.toml` (the editor's modes that map onto the engine's own; `bypassPermissions` is
never offered as a default), applied to new sessions of that engine. The one way to bypass on
every engine is Settings › AI's *Bypass permissions* switch (`[ai] bypass_permissions`): open and
new sessions, background runs included, go to the engine's bypass mode (plan mode and a routine's
draft keep theirs), also after an engine switch, and Odin's approver answers what an engine still
asks (Kiro has no modes at all): no card, only questions reach the user. A Deny rule still wins, and
a command that wipes the machine is denied. Until the switch is set, it follows the user's own
Claude Code `permissions.defaultMode`. Everything that reads or
runs is on a worker (`run_async_slow`), when the window opens on a tab or on ↻ Refresh; nothing
runs while it is closed. Tests: `tests/unit_engine_setup.cpp` with `tests/fakes/fake_mcp_cli.py`.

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
/login → the sign-in, /permissions → Settings › Sessions (approval rules), /agents → Team,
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

- **`Line`**: one line of stream-json, as is. The conversation model (`session::Conversation`)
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
- The editor's plugin and its hooks (Live Bots shows the editor's own sessions on every engine,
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

An engine's own history, kept by its CLI outside the editor, is listed too where the editor can
read it (`HistoryProvider::native()`: a root and a format): Codex's rollouts
(`$CODEX_HOME/sessions/<y>/<m>/<d>/rollout-*.jsonl`, read only; `session/session_index`'s
`codex_rollout_meta` / `scan_native`, indexed like the others). Opening one writes a copy in the
transcript shape above (prompts, answers, shell commands and their output) to `AcpHistory`'s path,
then the session resumes there with `session/load` (codex-acp's session id is Codex's thread id); a
session the editor already has a transcript of is listed once. Kiro and Antigravity keep theirs in
databases: only the sessions run in Odin are listed for them.

Not mapped (yet): ACP subagent sessions and terminals.

Kiro's own files (`engine/kiro_model.*`, read only): agents (`~/.kiro/agents`, `.kiro/agents`, as
the team's roster when Kiro is the default engine; with Codex, Gemini or OpenCode as the default the team stays Claude Code's agents), MCP servers (`settings/mcp.json`, in
Connectors), steering, specs (the hub's Kiro tab). "Kiro: Publish the Team as Kiro Agents" writes
`~/.kiro/agents/odin-<id>.json` (only those; the `custom-editor-<id>.json` files of before the rename are removed when the team is published again).

## The search scope on every engine

A workspace's search scope bounds its sessions whatever the engine: the folder they run in and
their extra folders (Claude Code `--add-dir`, ACP `additionalDirectories` or a first-turn note),
a `## Workspace` map in the first-turn instructions (`--append-system-prompt` / `<instructions>`),
Odin's approver denying file tools outside the scope (ACP tool calls are mapped onto Claude Code's
names first), and Odin's `search` / `find_files` MCP tools. See docs/features.md, "Search scope".
An ACP session that the editor starts before the first message (its `session/new` answered
already) still gets the carried persona and instructions with that first message.

## Switching engine (Mod+Alt+E)

"AI: Default Engine…" (`Mod+Alt+E`, or a click on the engine in the status bar) changes the engine
**new sessions start on** (`[ai] engine`) and moves the session in front to it, with its conversation,
bots and skills.

*Use* adds that engine to the session in focus, when it does not run on it yet, and makes it the one
that answers, at once: see below.

## One session, several engines

A session is the editor's: its conversation, notes and bot are Odin's, and each engine that runs it is a
**lane** (`session/lanes`, `session/agent_view_lanes.cpp`): an engine session of its own with its own
model, permission mode and engine session id. One lane is the **primary**: it answers what you type.

- **Adding** an engine stops nothing. Its first message carries the bot it plays and the whole
  conversation (`session/handoff`: inline up to ~400 KB, a longer one referenced in
  `<config>/handoffs/<time>-<key>.md`); you see your own words only.
- **Before each turn** a lane is told what it missed since its last one (`session_history`
  `delta_handoff`): your messages to the others, their answers labelled with engine and model, the files
  they changed, pinned notes you edited. Never its own words back.
- **Another primary** takes effect at once, also in the middle of a turn: the engine at work finishes on
  its own, your next message goes to the new one.
- **Sending to several**: `Mod+Shift+Enter` (or *Send to All Engines* in the send button's **▾**) sends the
  message to every engine of the session; `@codex @claude which one is faster?` to those named (`@all`:
  every one; an engine that is not in the session yet joins it); a chip's *Send My Messages to It* or a
  `Mod+click` on it changes where every message goes from now on. A bot with an engine's name wins: `@name`
  goes to the bot. One at work gets the message when its turn ends.
- **The answers** to one message are a group: side by side (two or three engines, a wide pane), else one
  above the other, each streaming on its own under its engine's name; a click on the name folds it. *Use This
  Answer* chooses one: every engine is told so with its next message and goes on from it. *Keep All* takes the
  choice back. The choice is a line of the session's history (`session_history`, `"k":"pick"`), so it survives
  a restart; an older Odin skips it.
- **Bots ask too**: `session_fanout` {text, lanes?} and `session_lanes` (MCP, `session/lanes_mcp`) let the bot
  ask the session's other engines. It is refused in a turn that a message to several engines started, so
  engines cannot call each other in circles, and after 5 in one turn.
- **After a restart** each lane resumes its engine session and gets the delta; one that cannot be resumed
  gets the conversation again. Edit Context and a compaction reseed every lane at its next turn.
- **Bypass permissions** holds for every lane; Stop, Force Stop and closing the tab reach all of them.
- **Two lanes on the same file** are two writers, as two bots are: each edit is recorded as its engine's
  ("Maestro on Codex") and what both wrote is merged automatically; lines both changed go to a resolver bot
  (`[agents] conflicts = "auto"`). An edit only waits for the other one's write under way, a few seconds
  at most. Where nothing would merge them (`conflicts = "ask"`, a session in no workspace, a big or binary
  file) the second one waits until the first one's turn is over. A shell command, and an engine that writes without
  asking, wait for nothing.

### A worktree per engine

One message to several engines (`AgentView::fan_out`, `session/agent_view_folders.cpp`) runs them in the
session's folder, or each in a **git worktree of its own** made from that folder as it is, uncommitted and
untracked files included. By default two engines or more that are told to change something ("fix…",
"corrija…") get one each; a question, a plan and engines in plan mode stay in the folder. `[agents] worktree` =
`"always"` / `"never"` decides it for every message, and each message can choose. A folder that is no git
repository has no such option: the engines work in it together, and the chat says so.

- Your folder does not change while they work. A lane in a worktree is refused an edit of your folder's
  files and told which copy to edit (a shell command writing there by its full path is not seen).
- **The conversation follows.** An engine session belongs to its folder (Claude Code finds its transcripts by
  it), so a lane that goes to a worktree, and one that comes back, starts a new engine session given the whole
  conversation, on every engine. It is in the worktree for that one message.
- When an engine is done, a card says what it changed: **Apply changes**, **Show diff**, **Discard**,
  **Compare** (the answers and diffs side by side). Apply is all or nothing and never over your own edits; changes
  that overlap are merged as above, or nothing is written. After one is applied you can apply another on top, or
  **Discard the rest**. **Undo** takes an applied one out again (what you changed since stays; the same
  lines changed since: it refuses). A discarded one has **Restore**. An engine that changed nothing leaves nothing.
- Stop, Force Stop, Stop Workspace, removing the engine and closing the session end it there too: what it
  did until then waits on its card. If Odin closes in the middle, the cards are there when the chat opens
  again, and in **Bots: Worktrees…**.
- The copies kept for Undo and Restore are git refs (`refs/odin/worktrees/<name>`), deleted after
  `[agents] worktree_keep_days` or past the newest `worktree_keep_max`.

## Usage in the status bar

The engine in the status bar (`✦ Claude`) is followed by the share of its plan's limit used
(`· 50%`): amber from 80 %, red from 95 %, the window and its reset in the tooltip
(`src/engine/engine_usage.*`). It is the **default engine's**, so switching the default
(`Mod+Alt+E`) switches the number.

| Engine | Where it comes from |
|---|---|
| Claude Code | `rate_limit_event` lines of its sessions' stream-json (`utilization` of the five-hour / seven-day windows, the warning threshold passed, 100 % when rejected) |
| Codex | the last `rate_limits` (`used_percent` of the primary / secondary windows) of the newest rollout in `$CODEX_HOME/sessions`, read on a worker at most once a minute |
| Others | nothing reported: no percentage |

No credential is read and nothing is asked over the network; a window past its reset time shows
nothing until the engine reports again.

