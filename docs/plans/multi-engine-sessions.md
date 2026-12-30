# Multi-engine sessions

Owner requirement (2026-12-29): **a session does not belong to an engine.** There is no
"a Codex session" or "a Claude session". A session is Odin's: Odin keeps its context (the
conversation, pinned notes, files, decisions) and its bots. Engines only run it, and one session
can run on **several engines at once, in parallel**. Odin transcribes the session's context, and the
bot each engine plays, to every engine that runs it.

This replaces the current model, where a session record has one `engine` and
"Continue in <engine>…" moves the whole session from one engine to another
(`Sessions::continue_in`, `AgentView::continue_on`, `EngineSwitcher` note: "The open sessions keep
their own engine").

## Principles

1. **The session is the editor's.** Source of truth = Odin's history copy
   (`session/session_history`, already required by "editor owns session context"). Engine
   transcripts are caches. Nothing depends on an engine's own storage.
2. **The bots are the editor's.** `teammates/*.md` is the definition. Each engine gets the bot
   transcribed to its own form (`team/persona`: native agent, `--agent`, or carried definition).
   A bot never "lives" on an engine.
3. **Engines are lanes.** A session has 0..N engine lanes attached. Each lane is one engine
   process/session (its own engine session id, model, permission mode), fed from the editor's
   context.
4. **Transcription, not migration.** Adding an engine to a session never moves or ends the
   others. The new lane is seeded with the context so far; the existing lanes keep running.
5. **Parallel is a choice, not a default cost.** One lane (the primary) answers by default. The
   user (or Maestro) fans a message out to more lanes when wanted.

## Model

```
Session (Odin)                      record in sessions.tsv + history jsonl (editor-owned)
├─ context                          messages, tool results, pinned notes, summary, files, decisions
├─ bot                              the teammate it runs as (editor definition)
└─ lanes[]                          one per engine running it
   ├─ engine, model                 "claude", "codex", "agy", ...
   ├─ engine_session_id             resume optimisation only
   ├─ synced_upto                   index in the editor history this lane has seen
   └─ state                         idle / working / waiting / error
```

- Record migration: today's `engine` + engine session id become `lanes = [{engine, id}]`.
  Old records load unchanged (one lane). Rollback: a record with one lane writes the old fields too.
- Every block in the editor history gets an `origin` (user, lane engine+model, editor). The chat
  shows the engine badge on each reply.

## Transcription (keeping every lane in sync)

- **Seed:** a lane that starts on a session with history gets `seed_handoff` (exists today for
  "Continue in"). The bot persona goes first (`team/persona`), then the context.
- **Delta:** before each turn a lane runs, Odin sends what it has not seen since `synced_upto`:
  user messages, other lanes' replies (labelled "Codex (gpt-5) answered: …"), file changes made by
  other lanes (paths + short diff stat, the full diff on request via MCP), pinned-note edits.
  New: `session_history::delta_handoff(blocks, from, lane)`; pure, unit tested.
- **Resume:** a lane whose engine session can be resumed resumes and gets only the delta; else it
  is reseeded from the editor copy (same rule as today, per lane).
- **Edit Context / compact:** applies to the session; every lane is reseeded on its next turn.

## Sending

- Composer default: the primary lane.
- **Send to all lanes** (button / Mod+Shift+Enter): the same message to every lane in parallel.
- **Pick lanes:** `@codex`, `@claude`, `@agy` prefixes, or the lane chips above the composer.
  (Distinct from `@bot` direct routing in `session/direct_route`: engines vs bots; an engine
  mention never collides with a bot id; collision = bot wins, warn once.)
- Maestro can do the same through MCP: `session_fanout {lanes?, text}` and `session_lanes`.

## Showing parallel answers

- One conversation; replies of one fan-out are grouped: side by side columns (2–3 lanes) or
  stacked cards with engine badges, collapsible. Pick one as "the answer" (it becomes the context
  the next turn builds on) or keep all (every lane sees all, labelled).
- Status bar / sessions panel: one item per session with its lane badges (not one item per
  engine). "Codex idle" style labels move to the lane chips.

## Files and conflicts

- Parallel lanes writing the same folder reuse the multitasking ledger and auto-resolve
  (`workspace/conflict_resolver`, `[agents] conflicts = auto`): lanes are writers like bots.
- Option per fan-out: **worktree per lane** (each lane in its own worktree, compare then apply
  one), reusing the delegation worktree code. Default: same folder for questions/plans, worktree
  per lane when two or more lanes are told to edit.

## UI changes

- Engine pill becomes **lane chips**: `Claude ✓  Codex ✓  + Add engine`. "Continue in <engine>…"
  becomes "Add <engine> to this session" and "Make <engine> primary"; "Remove from session" stops
  a lane (its replies stay in the history).
- `EngineSwitcher` (Mod+Alt+E): "the engine new sessions start with" (its primary lane), no longer
  "the engine the session runs on". Copy fixed in PT-BR and EN.
- New session dialog: pick one or more engines.

### Worktree rules for M5 (learned from Orca, 2026-12-29)

- A lane or flow branch that is not chosen is retired with a kept ref (`retire_worktree`), never force-removed, and
  its worktree is in `runs.json` so it survives a restart. Flow fan-outs still force-remove theirs: fix this first.
- `.worktreeinclude` in the repository names ignored files (such as `.env`) to copy into a new worktree: only listed,
  ignored paths inside the repository, with a size cap. They never go into the patch or the kept ref.
- Worktree git commands retry briefly when git's lock is held (several lanes work on one repository).

## Bots on every engine (owner, 2026-12-29)

- **A switch in the session is a switch.** Choosing an engine in the switcher (Mod+Alt+E) or the lane
  chips applies to the session in front at once, and to every bot it starts. No "the open sessions
  keep their engine", no "open a new session for that", in UI text or in what bots are told.
- **Every bot works on every engine.** `engine:` in a bot's file is a preference, never a limit: if
  that engine is missing, signed out or not picked, the bot runs on the session's engine. No warning
  that a bot or skill "exists only on Claude Code": skills are published to every engine in use.
- **A model per bot per engine.** `models:` in the frontmatter (`claude: opus`, `codex: gpt-5`,
  `agy: gemini-pro`) beside the old `model:`, which keeps meaning the bot's own engine (old files load
  unchanged). Resolution: explicit choice, then `models[engine]`, then `model` when it belongs to that
  engine, then the engine's default. Never another engine's model id.
- **The workflow setup asks.** First which engines the user wants to use (installed ones offered),
  then one grid: a row per bot, a column per picked engine, a model picker in each cell, prefilled.
  The same through MCP (`workflow_get`, `workflow_set`, `teammate_set`) and in the Team window.

## Phases

| # | What | Files (main) | Est. |
|---|------|--------------|------|
| M1 | Record: `lanes[]`, migration both ways, `origin` on history blocks | `session/sessions.*`, `session/session_history.*`, `session/agent_session.*` | 2–3 d |
| M2 | Lane runtime: N engine sessions per AgentView, `delta_handoff`, per-lane resume/reseed | `session/agent_view*.cpp`, `session/session_history.cpp` | 4–6 d |
| M3 | Send: primary / all / picked lanes; engine mentions; MCP `session_fanout`, `session_lanes` | `session/agent_view.cpp`, `session/direct_route.*`, `mcp/mcp_server.cpp` | 2–3 d |
| M4 | UI: lane chips, grouped parallel replies, pick-the-answer, sessions panel badges, switcher copy | `session/chat_view.*`, `session/agent_view_engine.cpp`, `engine/engine_switcher.*`, `panels/` | 4–5 d |
| M5 | Files: lanes as ledger writers, worktree-per-lane option | `workspace/`, `flow/` | 2–3 d |
| M7 | Bots on every engine: `models:` per engine, fallback to the session's engine, workflow setup grid, skills everywhere | `team/`, `assistant/team_*`, `engine/bot_skills.*`, `session/sessions.cpp` (`engine_for`) | 3–4 d |
| M6 | Tests: contract tests with fake engines (2 lanes, delta correctness, reseed, migration) | `tests/` | in each phase |

Tests use fake engines only (no real CLIs), temp HOME, `ODIN_NO_CRASH_UPLOAD=1`.

## Out of scope / open

- Cost: every extra lane costs tokens on its engine; the lane chip shows the cost per lane.
- Engines that cannot take a system/persona prompt get the carried definition (persona rule).
- Deleting a lane's engine transcript is never done by Odin (only its own copy).
