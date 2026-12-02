# Features in depth

The long version of the [README](../README.md). `Mod` is **Cmd** on macOS and **Ctrl** on Windows and Linux.

## What it does

**Sessions first.** A workspace is a Claude Code session: "New Workspace" starts one (with
Maestro) or resumes one from any project (`Mod+Shift+R`). The sidebar shows the session's
TEAM, its PLACES (the repositories and worktrees it works in; picking one scopes the file
tree, the changes and search to it), the AI SESSIONS and the file tree.

**A chat that reads like a messenger.** Each teammate speaks with its mascot, name and its own
color. While one works, its live bubble says what it is doing ("🛠 running go test · 12s",
"📖 reading PlanService.java"), shows Maestro's plan as a checklist, and lists the
background tasks it waits on. When the turn ends, the steps fold into a footer under the
answer ("🛠 9 steps · 💭 thought 6s · 48 s · $0.41 ▸"). Questions and permission requests
are answered with buttons inside the chat. Images can be dropped or pasted into the
message box and are previewed.

**What changed, two ways.**
- **AI CHANGES:** everything Claude's tools edited in the session, from its transcript:
  commits, pushes, branch switches and rebases do not hide it. Each file shows who changed
  it; Claude's review requests are flagged on top with their notes.
- **GIT CHANGES:** what git sees in the session's places against the base it started from
  (or the branch's merge-base with `develop`, `main`, `release/*`…), with "Hide tests",
  review checkboxes and diffs.

**Builds, Run and logs.**
- **Builds** (`Mod+Shift+B`): every build and test Claude runs (`go test`, `mvn`, `gradle`,
  `javac`, `make`, `npm`, `cargo`…) with its state, output and clickable errors.
- **Run** (`Mod+Alt+R`, `Mod+F5`): Docker Compose services, Go `main` packages and Spring Boot
  apps found in the project, with live logs per service, stop / restart / rebuild, and stack
  traces that open the file at the line (container paths mapped through the compose volumes).
- **Containers** (`Mod+Alt+D`, the 🐳 status item): every Docker container of the machine,
  grouped by compose project with problems first (unhealthy, restarting, failed), a filter and
  a "Problems" toggle; the selected one's log followed live with clickable stack frames (mapped
  to the host through its mounts), CPU / memory while it shows, its ports as links, and stop /
  start / restart / remove / a shell tab / inspect. What a session starts (`docker compose up`,
  `docker run`, `docker start`) shows as started by its teammate, with one toast once it settles.
  Docker builds show in Builds with their step ("step 7/15 · cached 4"), the failing step, its
  error and the Dockerfile line. Claude reads them with `docker_containers` and `run_logs
  "container:<name>"`.
- **Pipelines & MRs** (`Mod+Alt+I`, the pipeline status item): GitLab (`glab`) and GitHub (`gh`)
  through the CLIs you are already logged in with, self-hosted GitLab included. The branch's
  pipelines, the selected one as a tree: stages, jobs, and the downstream / child pipelines of
  a monorepo nested under their trigger jobs (what failed or runs open, your folds kept). A
  job's log, live while it runs, with its `file:line` errors opened in the worktree. ▶ Run
  pipeline (ref, variables; GitHub: workflow and inputs), run again, retry failed / a job, play a
  manual job, cancel. What a session's agent starts (`git push`, `glab ci run`, `gh workflow run`)
  and what you run is watched, then a toast and a desktop notification with the teammate's
  face ("✕ pipeline #123 failed in unit · 12m"). Merge requests (the repository's, mine, to
  review) with draft / approvals / unresolved threads / conflicts / pipeline / behind badges;
  threads opened at the file:line, reply, mark ready, create a draft MR, resolve conflicts
  locally in the 3-way resolver. "To agent" drafts an MR's threads, a thread, a failing job or
  the conflicts into the Claude composer for the teammate you pick. Claude reads it with the
  read-only `pipeline_status`, `job_log`, `mr_list`, `mr_detail` and `mr_threads`.

**Git.** Git Studio (`Mod+Shift+G`), and merge / rebase / cherry-pick conflicts resolved in
an IntelliJ-style 3-way merge (yours · result · theirs, with per-change apply / ignore and
"resolve simple conflicts"). A conflict in progress shows in the status bar, Git Studio and
the session's changes. `scripts/make_conflict_demo.sh` (`.ps1` on Windows) builds a demo
repository to try it. A folder of many repositories (`~/dev` with 80 microservices) gets every
repository's status in the explorer: found 1-2 levels down and cached per folder
(`<config>/repo-index/`), read in process with libgit2 (no `git` process; `git status` only
for what libgit2 cannot read: sparse checkout, split index, fsmonitor, partial clones), and
computed again only when its git files or top-level entries moved (`tests/bench_git_status`).

**A real editor underneath.** Tabs in up to two panes, quick open (`Mod+P`), command palette
(`Mod+Shift+P`), find / replace, search in files, outline, LSP (`gopls`, `clangd`,
`rust-analyzer`… found on PATH or configured), debugger (DAP), embedded terminal, Vim and Emacs
keymaps, Fira Code with ligatures, color emoji, image files opened as pictures, and a Settings
window (`Mod+,`).

## Teammates and Maestro

A **teammate** is a Claude Code agent with a face: the same Markdown file Claude Code uses
(`name`, `description`, `tools`, `model`, instructions), plus a mascot, a color and a tone
the editor keeps.

**Your agents are the team.** The editor reads, without changing them:

| Source | Where |
|---|---|
| Yours | `~/.claude/agents/*.md` (or `$CLAUDE_CONFIG_DIR/agents`) |
| The project's | `<repository>/.claude/agents/*.md` |
| Your plugins' | the enabled Claude Code plugins, as `plugin:agent` |
| The editor's | personal teammates in `<config>/teammates/*.md` |

When names collide, the project wins over yours, which wins over a plugin's (Claude Code's
own order). Each one gets a mascot and a color you can change in the Team window
(`Mod+Shift+T`); editing one of your own agents writes its `.md` back only after you confirm,
and plugin agents are read-only (Duplicate makes an editable copy).

**Maestro is generated, not hand-maintained.** At every session start the editor writes its
instructions from what your Claude Code has right now: every enabled agent with its
description, your skills and your MCP servers. Maestro plans, gives each step to the ONE agent
whose description fits (yours first), runs independent steps in parallel, checks results,
records decisions and asks you only what is yours to decide. Add an agent or a skill and the
next session uses it, without touching Maestro. A good `description` is what makes an agent
get picked: the New Teammate form lints it (one responsibility, a clear description, few tools).

**A starter pack** (Revi reviews, Fixo fixes builds, Nó resolves conflicts, Bugsy reproduces
bugs, Testa writes tests, Lancha prepares releases) can be turned on in the Team window; it is
off by default. A personal teammate looks like this:

```markdown
---
name: gito
description: "Commits and pushes the work that is done: reads the git context, stages only
  what belongs to the change, writes the commit message in the repository's style and pushes.
  Use it whenever changes must be committed or pushed. It never edits code, never tags."
tools: Bash, Read, Grep, Glob
display-name: "Gito"
emoji: "🐸"
mascot: frog
color: "#f05033"
tone: animated
---

You are Gito. Your only job is to commit and push finished work...
```

Teammates remember: each has a notes file it updates with the `remember` tool, read back in
its next session.

## Agents Board

`Mod+Alt+B` (the toolbar's ▦, or ▦ beside TEAM & AGENTS in the sidebar) opens a large sheet with
every agent at work and every task they did.

![Agents Board, light](images/board-light.png)
![Agents Board, dark](images/board-dark.png)

**Live.** Every open session of every workspace and engine: its main agent, the subagents and
background commands it started, routine runs (a `routine` badge), remote sessions (a host badge).
Each card says who (the teammate), what it does now (the current step from the session's activity),
for how long, the tokens its task used so far, and its state: working, waiting for you (each
permission prompt is its own card, with **Allow / Deny** on it), paused until HH:MM (a usage limit,
**Resume**), stalled (**Resume / Stop**). **Open** shows the session, **Stop** interrupts it (or stops
that one subagent / command).

**Board / Timeline.** Board: four columns, Running · Waiting for you · Done · Failed / Stopped.
Timeline: what runs now on top, then every task grouped by day. Filters: when (today, 7 days,
30 days, all time), project, agent / teammate, engine, outcome and a search over titles, summaries,
files, branches and commit hashes.

**History.** A task is one prompt and what the main agent did for it, a subagent's job, or a
background command. It is read from Claude Code's transcripts (`~/.claude/projects`, subagents'
own transcripts included): its title (the prompt / the agent's description), the agent, the
project, branch and session, start / end / duration, the outcome (✓ done, ✕ failed, ■ stopped by
you, ⏸ usage limit, ● running), the files it changed (+/−), commits (`git commit` output, marked
*pushed* after a successful `git push`), builds and tests and their result (the `[builds]`
patterns), pipelines it started or watched, merge requests it opened (`gh pr create` /
`glab mr create`), tokens (input + cache writes / output, each message once). A cost is shown only
where the editor saw it (the results of its own sessions, kept in `<config>/board/costs.json`):
transcripts carry no cost, and nothing is estimated.

**The selected task.** Summary (its final words, then files, commits, builds, pipelines, MRs, the
prompt), **Files** (each with its review box, the same state as the session's GIT CHANGES, a
⚑ when the agent asked for a review, and **Diff**: the session's own diff when its tab is open,
else Claude's steps on that file from the transcript), **Steps** (every tool call, condensed, read
on demand). **Open session** opens it at that task, **Continue…** opens it with "continue this
task" drafted in the composer, **Re-run…** drafts its prompt in a session in the same folder
(nothing is sent), **Copy as Markdown**. **Export CSV…** writes the tasks shown.

![Timeline](images/board-timeline-light.png)
![Files of a task](images/board-files-dark.png)

**Stats.** Tasks today and this week, the success rate of the tasks shown (done vs failed, stopped
or limit), tokens, the cost where known, lines added / removed, commits, and tasks per agent.

**Performance.** The history is an index in `<config>/board/index.json`, keyed by each
transcript's size and write time: it shows at once, and a worker reads only new or changed
transcripts, a grown one from where it was left (only its appended lines are parsed). The live
part follows the sessions' activity signal (coalesced); the elapsed times tick once a second only
while the sheet is open and something runs; nothing polls when it is closed. The lists are
virtualized. Remote hosts' and ACP engines' sessions show live; their history is not indexed.

## Routines in the background

Routines (`Routines...` in the command palette) are teammates that run by themselves: on a
schedule, a failed pipeline, a merge request comment, a container that stopped. They run in a
background service, `custom_editor --daemon`, so they **keep working after the editor is closed**.

- When the editor starts, or a routine is turned on, and no service runs, the editor starts one as
  a detached process: it is not the editor's child, not in its process group or job, and does not
  inherit its handles or its IPC variables. Closing (or crashing) the editor never stops it.
- One service per user (a lock file): two editors never start two.
- With no routine on for 10 minutes (and nothing running or waiting for an approval), the service
  stops by itself; turning a routine on starts it again.
- Results, drafts and approval requests go to the inbox, with a desktop notification whose click
  opens the editor on them.
- `<config>/logs/daemon.log` is its log; `custom_editor --daemon-status` / `--daemon-stop` from a
  terminal.

| Command | What it does |
|---|---|
| Routines: Keep Running After the Editor Closes | the default (`[routines] background = true`) |
| Routines: Start at Login | also starts the service with your session, with no editor (it then never stops by itself) |
| Routines: Stop Running in the Background | stops the service; the editor runs routines only while it is open, until turned on again |
| Routines: Background Service Status | which mode, whether it runs, runs today |

| Platform | Detached service | Start at Login |
|---|---|---|
| macOS | double fork + `setsid` (re-parented to launchd, SIGHUP ignored) | a LaunchAgent in `~/Library/LaunchAgents` |
| Linux | double fork + `setsid` (re-parented to init / the user's subreaper) | a systemd user unit (`systemctl --user`) |
| Windows | `DETACHED_PROCESS`, new process group, no window, out of the editor's job | a logon task of the Task Scheduler |

The computer must be on: nothing runs while it sleeps or is off. When it wakes, a schedule
missed today runs once (`catch_up = true`, the default); runs are never repeated for every missed
slot. On Linux, where logind kills a user's processes at logout (`KillUserProcesses=yes`), a service
started by the editor ends with the session; "Start at Login" brings it back at the next one.

## Claude Code integration

**Sessions.** The editor runs `claude -p` in stream-json mode for each session tab (the
`claude` on your PATH; `CUSTOM_EDITOR_CLAUDE_CMD` overrides it), with your own settings,
`CLAUDE.md`, permissions and plugins. Sessions started elsewhere can be resumed in the editor
and the other way round.

**Skills in the chat.** A skill Claude loads (the `Skill` tool, a subagent's too, or your own
`/name`) is a compact card in the speaker's flow, not a tool row nor the injected text: 🧩
"Using skill *name*", its source as a badge (user, project, plugin *x*, editor, built-in), its
description, its arguments, loading → loaded / failed, a subagent's in its teammate's color. The
skill's body stays in the session (Mod+F finds it and opens it under the card); a click opens
its sheet: folder, SKILL.md rendered, the files beside it, allowed tools, Open SKILL.md, Copy
name, Open in Skills browser. A skill not on this machine shows what the stream said. The turn's
footer counts them ("🧩 2 skills").

![A skill's card](images/skill-bubble-light.png) ![Its sheet](images/skill-sheet-dark.png)

**The editor's plugin.** "Claude: Install Integration" (offered once when `claude` is on
PATH) writes a local marketplace in `<config>/claude-plugin/` and runs
`claude plugin marketplace add` / `claude plugin install custom-editor-events@custom-editor`;
"Uninstall Integration" removes both. **The editor never edits `~/.claude/settings.json`.**
The plugin brings:

- **An MCP server** (`custom_editor --mcp`, the same executable without a window) that gives
  Claude the editor:

  | Tool | What it does |
  |---|---|
  | `editor_state` | open files, the active one, cursor and selection, places |
  | `open_file` | opens a file at a line range |
  | `show_diff` | the diff of a file, a place or everything |
  | `mark_for_review` | flags files on top of AI CHANGES with a note |
  | `set_status` | a few words shown in the session header and AI SESSIONS |
  | `ask_user` | a question in a dialog; waits for the answer |
  | `add_place` | adds a repository / worktree to the session |
  | `run_targets`, `run_logs`, `run_start`, `run_stop`, `run_restart` | the Run targets and their logs |
  | `remember` | a line in the calling teammate's notes |

- **Hooks** (Stop, SubagentStop, Notification, SessionStart) that feed the "Claude" panel
  with sessions that ended or wait for you, and tell Claude at session start that the editor
  is attached.
- **Maestro and the editor's teammates as agents**, so they also exist in a terminal `claude`
  (as `custom-editor-events:maestro`…).

Desktop notifications say which teammate finished or needs you (with its mascot on Windows
and Linux).

**Auto-resume after a usage limit.** When a session hits a limit (the 5-hour or weekly window,
the Opus limit, out of usage credits, an API rate limit or an overloaded API that Claude Code
gave up retrying), the editor pauses it and goes on by itself once the limit resets:

- **What it reads.** Claude Code's `rate_limit_event` (`status: "rejected"`, `resetsAt` as a Unix
  time) when it sends one; else the words of its error ("You've hit your 5-hour limit · resets
  8:40pm (America/Sao_Paulo)", "resets Dec 3, 9am", "try again in 2h 15m", "retry after 30
  seconds", the older "usage limit reached|<epoch>"), with the time zone they name. Context and
  output-length limits are not usage limits. A limit without a known reset waits a backoff
  (5 min, then 10, 20... up to an hour; an overloaded API a minute, doubling up to 15).
- **The card.** In the chat: "⏸ Usage limit reached — resumes automatically at 20:40 (in 1h
  12m)" with **Resume now**, **Don't resume** and **Edit message**. The tab, AI SESSIONS, the TEAM
  row and the status bar say "paused until 20:40"; "Waiting for you" has it too.
- **What it remembers.** The session, the background agents and commands that were running, the
  last request. At the reset (plus 75 s and a little jitter) it sends "The usage limit has
  reset. Continue exactly where you stopped; check the state of any background work first.",
  followed by what was in progress. A process still running gets it on stdin; one that ended is
  started again with `--resume <session>`. Teammates and background agents belong to the same
  session: the message covers them.
- **The user decides.** One resume per limit; a resume that hits the limit again is rescheduled
  (at most 8 times in a row). A session the user stopped (Stop, Esc, Stop on a stall), or one
  they wrote to meanwhile, is never resumed by itself. `[ai] auto_resume = false` turns it off;
  `[ai] resume_message` changes the words (Settings › Claude).
- **Sleep.** One timer per paused session on the wall clock, no polling. A computer asleep at the
  reset resumes when it wakes (macOS tells the editor; elsewhere the timer looks at the clock at
  least every 15 minutes). Waiting for a reset does not keep the computer awake.
- **Routines** run by the background service are resumed the same way (their session, after the
  reset; "paused until 20:40" as the routine's last result). Kiro and ACP agents are read from
  the words of their errors.
- Tests: `CUSTOM_EDITOR_LIMIT_RESUME_SECONDS=N` resumes N seconds after the limit;
  `tests/fakes/fake_claude_limit.py` is a `claude` that hits one.

## Kiro and other ACP agents

A session can also run on **Kiro** (`kiro-cli acp`) or on any agent that speaks the
[Agent Client Protocol](https://agentclientprotocol.com) (Gemini CLI, OpenCode...). The chat,
the plan, the steps, AI CHANGES (from the diffs the agent reports), permissions with the
approval rules and the inbox, stall detection, keep-awake and notifications work the same.

- **Start one:** "AI: New Session with Another Engine..." (or "Kiro: New Session..."), then the
  folder. `[ai] engine = "kiro"` makes Kiro the default for new sessions.
- **Sign in once** with `kiro-cli login` (or set `KIRO_API_KEY`). The editor stores nothing.
- **The editor's MCP server** goes into every session (`session/new` `mcpServers`), so the agent
  has `open_file`, `mark_for_review`, `pipeline_status`, `docker_containers`...
- **History:** the editor keeps each session's transcript in
  `<config>/acp-sessions/<engine>/`; reopening one resumes it with `session/resume` or
  `session/load` when the agent offers them (else it goes on in a new agent session).
- **Kiro's files** (read only): the Kiro tab of the hub ("Kiro: Specs, Steering & Agents...")
  lists the specs of your projects (`.kiro/specs/<name>/`: requirements, design, tasks with
  their progress; "Run with agent" drafts a task into the composer), the steering files and
  the Kiro agents; Kiro's MCP servers (`~/.kiro/settings/mcp.json`, `.kiro/settings/mcp.json`)
  show in Connectors.
- **The team in Kiro:** "Kiro: Publish the Team as Kiro Agents" writes Maestro and your enabled
  teammates as `~/.kiro/agents/custom-editor-<id>.json` (those files only; "Remove the Team's
  Kiro Agents" deletes them). A Kiro session started as Maestro then asks for that agent.

Another ACP agent, in `editor.toml`:

```toml
[ai.engines.gemini]
name = "Gemini CLI"
command = "gemini"
args = ["--experimental-acp"]
# env = ["NAME=value"]
# client_fs = true    # let the agent read / write files through the editor (inside the session's folder only)

[ai.engines.kiro]     # optional: Kiro's command when it is not on the PATH
command = "C:/Users/me/AppData/Local/Kiro/kiro-cli.exe"
args = ["acp"]
```

