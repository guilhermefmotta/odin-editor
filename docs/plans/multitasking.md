# Odin multitasking audit and design proposal

- **Target:** branch `feat/engine-setup` @ `fc71265` (v0.9.0). Binary `build/odin-editor`, already up to date.
- **Method:** I read the code, then ran the editor headless in a sandbox: HOME `/tmp/odin-mt/home`, XDG config `/tmp/odin-mt/xdg`, `ODIN_NO_CRASH_UPLOAD=1`, and only the fake engine (`tests/fakes/fake_claude.py` behind a PATH shim at `/tmp/odin-mt/bin`).
  - Two git workspaces: `/tmp/odin-mt/wsA` and `/tmp/odin-mt/wsB`.
  - Two long sessions generated as transcripts: 1,500 turns / 6,000 blocks / 3.9 MB each (`/tmp/odin-mt/mklong.py`).
  - Runner script: `/tmp/odin-mt/run.sh`.
- **Screenshots:** `/tmp/odin-mt/shots/*.png`, each referenced below.
- No source was edited and nothing was committed.

---

## A. Current state

### Pain 1: hard to see what's running

**What exists.** There are many surfaces, and each one shows a different slice:

| Surface | States it shows | Scope | Jump / act |
|---|---|---|---|
| Status bar `status.claude`: "✦ Claude needs you (N)" / working / idle (`sessions.cpp:1426-1475`) | waiting, working, paused | all | Click opens the **engine picker** (`ui/workspace.xml:346`, `OnClicked="ai.engine"`), not the session that needs you |
| Status bar `status.background`: "⚙ N bots working" | counts only | all | Opens the drawer |
| Background drawer (Mod+Alt+G, `board/background*.cpp`) | working / waiting for you / stalled / done for 10 min | all workspaces; shows the **folder** (wsA), not the workspace name | Enter opens; ✕ stops |
| Bots Board (Mod+Alt+B, `board/board.cpp`) | Running / Waiting for you (Allow/Deny) / Done / Failed | all; cards show **no workspace** | Enter opens; Allow/Deny/Stop on cards |
| Waiting for You inbox (Mod+Alt+W, `inbox/inbox.cpp`) | permission, question, review, stalled, draft, pipeline… | all, labeled "Workspace 2 · wsB" | Allow / Deny / Always allow / Open session |
| WORKSPACES rows (`workspaces_panel.cpp:663-673`) | per-workspace counts: "3 sessions · needs you · 1 change" plus a dot | all | Click switches workspace only, not to the session that needs you |
| AI SESSIONS rows (`explorer.cpp:1280-1310`) | open / working / needs you / saved | current workspace | Click opens |
| Tab marks (`agent_view.cpp:2934-2941`) | ◆ permission, ● working, ✦ idle, ⏸ paused | that tab | — |
| TEAM & BOTS strip (`team.cpp:690-890`) | per bot: "working… 3s", queue count, ✕ | **only the focus session** (`agent_view.cpp:4648-4659`) | Click opens the Team window |
| Toasts (`sessions.cpp:1061-1112`) | "X asks for your permission…", "X finished in …" (8 s, not kept) | all | "Open" button, mouse only |

**Repro 1** (`shots/10-in-B.png`, `11-back-in-A.png`, `12-background.png`, `13-board.png`, `14-inbox.png`). Five fake sessions across two workspaces: A1 working 90 s, A2 waiting for a permission, A3 done, B1 waiting for a permission, B2 working. What the user sees:

- The status bar says **"4 bots working"** and **"Claude needs you (2)"** at the same time. The two waiting sessions are counted as working too, so the two counters overlap.
- **Three global overlays with three models.** The drawer, the Board and the Inbox all list the same four sessions with different wording. The drawer says "Maestro · working on this session · waiting for you". The Board says "Maestro · wants to r…". The Inbox says "Maestro wants to run make test".
- **Every card says "Maestro".** All main sessions are Maestro, so only the session title tells them apart. The Board does not show which workspace a card belongs to.
- **Finished work disappears.** A3 finished, but it appears in none of the Board's columns: Done is empty ("No task done in this range") although `board:dump` lists it as "running". It is not in the drawer and not in the inbox. Once the 8 s toast is gone, nothing says "A3 finished and you haven't looked". There is no unread state anywhere in `session/`, `board/`, `inbox/` or `workspace/`.
- **The "Background bots" drawer lists the current workspace's own visible tabs** (A1, A2) as "background".
- **Creating a workspace also creates an empty "New session".** `workspaces:new` → `new_workspace(..., with_session=true)` (`workspaces_panel.cpp:603`), so Workspace 2 counted "3 sessions" for 2 real ones. This inflates counts.
- **The TEAM & BOTS presence goes stale.** After switching to an idle session it still says "Maestro working… 3s" (`11-back-in-A.png`, `44-closed-working.png`). Cause: presence is only pushed by the focused view from its own refresh (`agent_view.cpp:4648-4659`). Nothing clears it when focus moves or the view closes.

**Code defects** (verified, plus findings from a parallel code read):

1. **P1 defect: a permission from a session in another workspace pulls its tab into the current workspace and steals focus.**
   - On a workspace switch, the old workspace's views are only `detach()`ed (`sessions.cpp:401-411`); `background_` stays false.
   - `on_approval` then calls `if (!background_) show();` (`agent_view.cpp:319-322`).
   - `show()` adds the tab to the active pane when it isn't in one (`agent_view.cpp:941-956`).
   - Within the same workspace, the same path steals focus from whatever you are typing.
2. **"Waiting" means something different on each surface:**
   - status bar: `State::Waiting` or pending > 0;
   - drawer: `phase()==Permission`;
   - WORKSPACES rows: also `r->status`;
   - Board: also `set_status waiting`;
   - MCP `ask_user` and `request_approval` are not counted by the status bar, the drawer or WORKSPACES.
3. **Two stall detectors.** `stuck_` (`stuck.cpp`) and `stall_notice()`. WORKSPACES uses only `stuck()`; the drawer, Board and Inbox use `stalled()`. Stuck never raises a toast. The WORKSPACES row shows "stuck?" *instead of* "needs you" (`workspace_list.cpp:298-299`), and its dot can't tell stuck from waiting (both amber, `workspaces_panel.cpp:670`).
4. **No error or failed state for a session.** `AgentSession::State` is {Idle, Starting, Working, Waiting, Exited} and `Status` is {Stopped, Working, Waiting} (`session_model.hpp:38`).
5. **Transcripts are scanned in full several times.** `waiting_items`, `Background::collect` and `attention` each walk every block of every open view on each activity signal (debounced 0.25–0.4 s). `Inbox::refresh` repeats it once per MCP approval. `Background::collect` also reads an 8 KB file tail on the UI thread for each running shell, even when the drawer is closed (`background_model.cpp:150`).

### Pain 2: switching is slow or loses your place

**Measured** (`EDITOR_PROFILE=1`):

- Opening a 6,000-block session: transcript parse 35 ms on a worker, shown ~94 ms after the request, first paint 2.5 ms.
- Re-opening it: ~25 ms.
- Workspace switch: 1.5–5 ms.
- Frames: layout+paint 0.63 ms average, 2.66 ms max.
- `ChatView` already lays out only the blocks near the viewport (`chat_view.hpp:6-11`).

**Raw speed is not the problem.** Losing your place, and the number of steps needed to get there, is.

**What is kept and what is lost:**

| Action | Scroll | Draft | Selection, folded/expanded cards | Queue | Process |
|---|---|---|---|---|---|
| Switch tab within a workspace | kept (widget lives) | kept | kept | kept | — |
| Switch workspace and back (`21-L1-top-draft.png` → `23-back-L1.png`) | **kept** (`detach()` only removes the widget) | **kept** | kept | kept | keeps running |
| Close the tab, then reopen from AI SESSIONS (`30`/`31`/`32-*.png`) | **lost**: reopens at the bottom | **lost** ("my unfinished draft…" gone) | **lost** | **lost** (in memory only) | **killed**, see below |
| Restart Odin | lost | lost (except `pending_drafts_`, only used by `draft_prompt`, `sessions.cpp:771`) | lost | lost | — |

**Defects:**

1. **Closing a working session's tab silently kills the bot.** No confirmation; reproduced in `44-closed-working.png`, where the process went away and the row now reads "saved".
   - The chain: `DocumentManager::on_tab_close` returns true for any non-document tab (`document_manager.cpp:473-476`) → `AgentView::on_root_destroyed` → `host.closed` (`agent_view.cpp:1886-1895`) → `Sessions::close_view` (`sessions.cpp:705, 780-785`) → `~AgentView` → `session_.reset(); // ends the process` (`agent_view.cpp:491`).
   - Users close tabs to tidy up, and that destroys running work. This is the worst "lose your place" item.
2. **The "N new" badge is wrong after opening a saved session.** With 6,000 history blocks, scrolling up shows **"⌄ 6001 new"** (`21-L1-top-draft.png`) although nothing is new.
   - `blocks_seen_` starts at 0 (`agent_view.hpp:596`) and only updates while following (`agent_view.cpp:5517`). The history load never seeds it.
3. **The draft is lost when the view is destroyed.** The composer text lives only in the widget. `pending_drafts_` is never filled from it (`sessions.cpp:771`).
4. **Mod+W (`file.close`) does nothing on an agent tab.** It calls `close(current())`, which only handles `Document`s (`document_manager.cpp:783-786`); observed in run 2, where the tab stayed open.
5. **Switching needs too many steps:**
   - `Ctrl+Tab` (`tab.recent`) walks the MRU of tabs **in the panes of the current workspace only** (`document_manager.cpp:510-537`).
   - "AI: Switch Session…" (`claude.switch`, `sessions.cpp:251`) has **no shortcut**.
   - `Mod+Shift+R` is "resume any", a history picker. It is not a list of live sessions sorted by recent use.
   - `Mod+[` / `Mod+]` are code-navigation back/forward only (`outline.cpp:1081`); sessions and workspaces are not in that history.
   - `workspace.next` / `workspace.previous` have no default keys.
   - Clicking a WORKSPACES row that says "needs you" lands on that workspace's front tab, not on the waiting session.

### Pain 3: bots step on each other

**Repro** (`40-two-bots-same-file.png`, `41-review.png`): two sessions in wsA, each told `multiedit:shared.txt` with a 3 s delay so their edits overlap.

- Both edits landed: `shared.txt` = "shared / added by the bot // changed by the bot / added by the bot".
- There was no warning, toast, inbox item or note to either bot.
- The workspace review attributes **both files to the first session only**: `review: shared.txt … session=1798466844-1`, header "shared.txt +2 −0 · Maestro". The second bot's work is invisible.

**What exists:**

- **Change ledger** (`workspace/change_ledger.*`). Recorded live, at tool start, one ledger per **workspace**. `record()` keeps only the **first** writer's session; later writes only advance `last` (`change_ledger.cpp:43-56`).
- **Claims.** A manual "Add to This Workspace" that copies another workspace's ledger entry (`workspace_changes.cpp:1017-1040`). Advisory UI bookkeeping only: never set by bots and never seen by them.
- **Concurrency caps:**
  - `[flows] max_parallel` = 3 for delegations, flow steps and direct @bot runs (`orchestrator.cpp:159-215`). Read once at startup; no Settings UI.
  - `[agents] queue_concurrency` = 1 **per bot**, not per folder.
  - Routines: 2 running / 10 queued, hard-coded (`routine_center.cpp:36-37`), outside the orchestrator cap.
  - The user's own sessions: **no cap**.
- **Worktree isolation.** Only for flow `parallel:` steps with `worktrees: true`; default **off** (`flow_model.cpp:273`).
- **Direct @bot.** Only a prompt note telling each bot what the others were asked (`direct_route.cpp:257-268`).
- **Permissions.** The approval check (`approvals.cpp:45-94`) never looks at the ledger or at other sessions.
- **Code-read risks (not reproduced):**
  - A parent bot waiting on its delegate keeps its slot. With `max_parallel=3` and nesting up to 3 levels, this can deadlock until timeouts (`orchestrator.cpp:179`).
  - `agentmsg_center.cpp:190` passes `worktree = cwd`, so queued tasks are labeled as having their own worktree when they don't.

### Owner input 3: the message queue today

- When the session is Working or Waiting, `AgentView::send` pushes onto `queue_` (`agent_view.cpp:1498-1511`). `say()` and `deliver()` do the same (`:1532`, `:5462`).
- **UI:** one chip "Queued (2) · <last message>" with **Send Now (interrupt)** and **Cancel** (`50-queued.png`). Queued messages are not shown in the chat.
- **Flush.** At turn end `flush_queue()` **joins all queued messages into one turn** with "\n\n" (`agent_view.cpp:5431-5470`).
- **Send Now** interrupts the running turn, waits for it to stop and restarts the session if it hasn't stopped after 10 s (`:5476-5493`). It throws away the turn in progress.
- **The queue is in memory only.** It is lost when the tab closes (Pain 2) or Odin quits.
- **Rationale for queueing** (comment at `:1499`): "never written into an engine that may not read it (a stuck one)". Claude Code's stream-json input does accept a user message mid-turn; Odin chooses not to send one.
- **Building blocks for a parallel alternative already exist:**
  - the editor-kept history (`session_history.hpp`, `<config>/session-history/<key>.jsonl`);
  - seeding a fresh engine session from it (`AgentSession::seed_next_fresh` / `seed_` / `handoff_`, `agent_session.cpp:406-414`, used by `continue_in`);
  - direct @bot runs that report back as cards (`agent_view_direct.cpp`).

---

## B. Design proposal

Principles: transient things are modals; the sidebar stays light; macOS look; "bots" everywhere. **One activity model feeds every surface**, so counts can't disagree.

### B0. Foundation: one activity model (prerequisite for everything else)

New `src/session/activity_hub.{hpp,cpp}` (pure model plus a thin `Sessions` adapter, unit-tested like `background_model`).

```
struct ActivityItem {
  std::string id;            // session key | delegation id | routine run | flow node
  Kind kind;                 // Session, Delegation, DirectRun, FlowStep, Routine, QueuedTask
  std::string workspace_id, workspace_name, folder;
  std::string bot_id, bot_name, mascot, engine, model, title, snippet;
  State state;               // NeedsYou, Stuck, Error, Working, Queued, DoneUnread, Idle
  NeedKind need;             // Permission, Question, McpAsk, Review, Limit (when NeedsYou)
  int64_t since, last_event, finished_at, seen_at;
  std::vector<std::string> files_touched;  // from the ledger (B3)
};
```

- **States are exclusive, by priority:** NeedsYou > Error > Stuck > Working > Queued > DoneUnread > Idle.
- **"Needs you"** is the union of what the surfaces use today: pending approvals, AskUserQuestion, MCP `ask_user`/`request_approval`, deferred bridge asks, `set_status waiting`, usage-limit pause.
- **Stuck** = `stalled()` (the union of both detectors).
- **Error** = a new `Status::Failed`, for a turn that ended with an error result or a process that died mid-turn.
- **DoneUnread:**
  - a turn ended while the session was not visible to the user (not in front, or the window inactive);
  - `seen_at` is set when its chat is shown for ≥ 1 s or scrolled to the bottom;
  - persisted in `SessionRecord` (`seen_at`, `finished_at`) so it survives restarts.
- **Updates are incremental.** Sessions push state changes (they already fire `host.changed` and `attention`). The hub keeps per-session counters (pending approvals, last event) instead of rescanning every block, which removes defect P1-5.
- **Consumers to rewire:** status bar, WORKSPACES rows, AI SESSIONS rows, tab marks, drawer, Board live columns, Inbox counts, toasts, TEAM presence.
- **Fixes folded into B0:**
  - set `background_ = true` on `detach()` for another workspace's views, and never `show()` a view from another workspace on an approval; send a toast plus the Activity item instead (P1-1);
  - clear presence on focus change or close;
  - make stuck and waiting distinct (different dot shape or color);
  - stop creating the empty "New session" in `workspaces:new` unless the user asked for one.
- **Files:** new `session/activity_hub.*`; `sessions.cpp` (`activities`, `update_status_bar`, `attention`, `waiting_items`); `agent_view.cpp` (state pushes, `on_approval`); `background.cpp`; `board.cpp`; `inbox.cpp`; `workspaces_panel.cpp`; `explorer.cpp`; `session_model.hpp` (Failed, `seen_at`); tests in `tests/unit_board.cpp` or a new `unit_activity.cpp`.
- **Effort:** 4–6 days.

### B1. Pain 1: the Activity overview

**1a. Title-bar indicator** (always visible; replaces the two status-bar counters).

- A compact pill in the title bar right of the search field: `◆ 2  ● 3  ✓ 1`, meaning needs you (amber), working (green), done-unread (cyan). Stuck and error show as red `! 1`.
- When nothing runs, it collapses to a dim ✦.
- Click, or **Mod+Alt+A**, opens the Activity modal.
- When something needs you, the pill pulses once (no bounce loop). When the window is inactive, the dock badge shows the needs-you count (macOS `NSApp.dockTile.badgeLabel` through Raven's platform layer; no badge today).

**1b. Activity modal** (keyboard-first; replaces opening three different overlays).

- One row per item across **all workspaces**, grouped by state, needs-you first:

```
NEEDS YOU (2)
  ◆ 🦉 Maestro · Permission B1        Workspace 2 · wsB   Bash: make test     12s   [Allow] [Deny] [Open]
  ◆ 🦊 Revi    · review PR 41         Workspace 1 · wsA   asks: which base?    1m   [Answer…] [Open]
WORKING (3)
  ● 🦉 Maestro · long job A1          Workspace 1          Edit src/x.cpp      2m   [Stop] [Open]
  ● 🐙 Fixo    · @fixo fix lint (direct, from A3)  Workspace 1   Bash: cargo…   40s
STUCK / ERROR (1)
  ! 🦉 Maestro · build bot            Workspace 2          silent 6m           [Diagnose] [Restart]
QUEUED (1)   ☰ Revi · task q14 (2nd in Revi's queue)
DONE — UNREAD (1)
  ✓ 🦉 Maestro · A3                   Workspace 1          "Done: README updated · 1 file"  3m   [Open] [Mark read]
```

- **Columns:** mascot, bot name, session title, workspace (name plus folder), what it does now (tool and argument, or last message snippet), elapsed time, inline actions.
- **Keys:**
  - ↑↓ move; Enter jumps (switches workspace, fronts the tab, scrolls to the pending card);
  - A allow, D deny, S stop, R mark read, Space expands a preview of the last ~10 lines;
  - type to filter by bot, workspace or title;
  - Tab cycles the groups; Esc closes.
- **The modal pins like the Board does** (pin icon). Pinned, it becomes the "control tower" for multi-bot work.
- **The existing overlays get narrower jobs** instead of being removed:
  - Inbox = the history of needs-you items, reviews, drafts and pipelines;
  - Background drawer = jobs, shells and builds only;
  - Board = analytics, history and the kanban (B1c).
  - Their counts come from the hub.
- **Toasts** get a keyboard path: **Mod+Alt+.** opens the newest toast's item.
- **The status bar item** "needs you (N)" opens Activity filtered to needs-you instead of the engine picker. The engine picker keeps Mod+Alt+E.

**1c. Owner input 1(a): the Workspace board** (kanban modal, adapted from the inspiration).

- **Entry:** a new view "Workspaces" in the Bots Board's segmented control (Board / Timeline / Flow / Queue / **Workspaces**), plus the command "Workspaces: Board…" (Mod+Alt+K).
- **Columns:** `Pinned` strip on top, then **Todo · In progress · In review · Done**.
- **Each workspace is one card:**
  - name; primary repo and branch (`wslist::Entry.roots[0]` plus git branch); last active (`Entry.used`); ledger change count (`+N files`);
  - a collapsible **"N bots"** list: one row per `ActivityItem` in that workspace, with the engine icon (Claude / Codex / Gemini / ACP glyph from `engine_catalog`), title or last-message snippet, model, elapsed time, and a status dot (✓ done, ● working, ◆ needs you, ! stuck/interrupted, ⏸ paused).
  - Clicking a row jumps (like Activity); clicking the card switches workspace.
- **Columns are derived, and the user may override them:**

  | Column | Automatic rule |
  |---|---|
  | **In progress** | any item Working, Queued or NeedsYou |
  | **In review** | no bot working, and the ledger has unreviewed entries (`viewed.empty()`, `review_model`) or a Review inbox item / MR in review |
  | **Done** | no bots, ledger empty or fully viewed, last active within the date range; older ones are hidden behind "Show older" |
  | **Todo** | user-set only (a workspace created as a plan, or one with only queued tasks), or a workspace with no sessions yet |

  - Dragging a card to another column sets `Entry.stage` (new field in `workspace_list.hpp`, saved in `workspaces.json`) and shows a small "set by you" mark.
  - "Reset to automatic" in the card menu clears it.
  - When the derived state *advances* past the user's choice (for example, set to Todo and a bot starts), the derived state wins and the override clears. The user's column is never kept stale.
- **Pinned:** `Entry.pinned` (new); pinned cards sit in the strip above the columns.
- **Search box:** `wslist::matches` (fzf syntax already) across the name, folders and the bots' titles.
- **Files:** `board/board.cpp`, `board.hpp`; new `board/workspace_board_model.{hpp,cpp}` (pure derivation, tested); `workspace_list.hpp/.cpp` (`stage`, `pinned`); `ui/panels/board.xml`.
- **Effort:** 4–5 days on top of B0.

**1d. Owner input 1(b): the Workspaces table** (management modal).

- **Entry:** extend the existing Workspaces sheet (`wsstart:`, `workspace_start.cpp`) with a "Manage…" table mode, or add the command "Workspaces: Manage…".
- **Columns:**
  - Name plus branch;
  - Repository (`roots[0]`, plus "+N folders");
  - Last active (`used`);
  - Sessions (count; working/waiting dots from the hub);
  - Changes (ledger count, reviewed/unreviewed);
  - Disk size;
  - State (the derived stage from 1c);
  - Missing roots (`missing_roots`).
- **Disk sizes are computed on a worker**, cached in `<config>/workspace-sizes.json`:
  - scanned size of the roots;
  - linked worktrees (`git worktree list` per root, plus Odin's flow worktrees under its own folder);
  - engine transcripts and `session-history` for that workspace's sessions.
- **Header stats:** total scanned size, linked worktrees size, workspace count, "Updated 2 min ago", **Refresh**.
- **A treemap of sizes** (worktrees and transcripts are what grow) as an optional strip. It is a nice-to-have, so it goes into a later milestone.
- **Actions:** filter, multi-select (⌘-click / Shift-click) with bulk **Close**, **Archive** (hide from WORKSPACES, keep data), **Remove worktrees…**, **Forget sessions…**, each behind a confirmation sheet.
- **Effort:** 3–4 days (treemap +2).

### B2. Pain 2: instant switching without losing your place

**2a. Keep per-session view state** (`SessionViewState`, stored in `SessionRecord` or a sidecar `<config>/session-view/<key>.json`):

- scroll anchor: block index plus pixel offset, and `following`;
- composer draft: text, attachments' paths, caret position;
- expanded or folded cards (the indices of `Block::expanded` / thinking / tool cards that differ from the default);
- chat selection (block plus range, best effort);
- `blocks_seen_` (fixes the "6001 new" badge; also seed it to `n` after `load_saved` / `replace_conversation`);
- the queued messages (see B4).

It is written on detach/close/quit (debounced while typing) and restored in `open_view` → `load_saved` (`sessions.cpp:747-775`).

**2b. Closing a tab no longer kills a working bot.**

- Closing a working or waiting session's tab keeps it **running out of the panes**, as a workspace switch already does: `detach()` plus `set_background(true)` instead of `Rwidget_destroy`. It stays in AI SESSIONS and Activity.
- The row's ✕ (`explorer.cpp`) and "Stop" are the explicit ways to end it.
- The first time, a one-line toast explains: "Fixo keeps working in the background · Stop".
- Make `file.close` / Mod+W close agent tabs through the same path.
- **Files:** `document_manager.cpp:473-476, 554-559, 783-786`; `agent_view.cpp:1886-1895`; `sessions.cpp:705`.
- **Effort:** 1–2 days (the riskiest part is making sure the widget is reused, not rebuilt).

**2c. MRU session switcher across workspaces** (Ctrl+Tab-like, modal).

- **Ctrl+\`** (or Ctrl+Tab while the focus is in a chat; configurable) opens a compact HUD over the window.
- It lists sessions in most-recently-used order **across all workspaces**: mascot, title, workspace, activity-state dot, and a mini "needs you" mark.
- Hold Ctrl and press the key again to step; release to go. Esc cancels.
- The MRU list lives in `Sessions` (keys plus timestamps, persisted), touched by `open_view` / `show` / tab changes.
- Bind the existing `claude.switch` to **Mod+Alt+S** (the full picker with filter).

**2d. Back/forward across sessions and workspaces.**

- Extend the navigation history (`outline.cpp jump_back/forward`, Mod+[ / Mod+]) with entries `{kind: session, key, scroll anchor}` and `{kind: workspace, id}`, pushed on switches. "Where was I?" then works across code, chats and workspaces.

> **As built (M6, `src/nav/`):** the keys above were taken (`Ctrl+\`` toggles the terminal, `Ctrl+Tab` is the recent
> tab, `Mod+Alt+S` Save All), so the switcher is **Ctrl+R** (⌃R on macOS: VS Code's Open Recent, with its
> hold-Ctrl quick navigation; a focused terminal / vim / emacs keeps its own Ctrl+R) and Back / Forward over
> sessions and workspaces is **⌃- / ⌃⇧-** on macOS, **Alt+Left / Alt+Right** elsewhere (VS Code's and the
> browsers'), caught before text fields (a terminal keeps them). `Mod+[` / `Mod+]` stay the code jumps (a
> separate history). The MRU list is `<config>/places-mru.json`; the chat's place joins M1's
> `<config>/session-view/<key>.json`. Benchmark: `bench_switch` (ctest).

**2e. Jump to what needs you.**

- A WORKSPACES row that says "needs you" fronts the waiting session, not the last front tab.
- "Go to next needs-you" is **Mod+Alt+N**, cycling across workspaces.

**Performance.** No virtualization work is needed; it already exists and the measurements are good. Add a regression benchmark to CI from `/tmp/odin-mt/mklong.py`: open a 6,000-block session in under 150 ms; workspace switch with 6 live sessions in under 10 ms.

### B3. Pain 3: coordination between bots in the same folder

**3a. Track every writer.** In the ledger `Entry`, add `writers: [{session, bot, first, last, tool}]`, keeping `session` as the first writer for compatibility. `record()` appends or updates instead of dropping (`change_ledger.cpp:43-56`). The review shows "shared.txt · Maestro (A1), Fixo (A2)".

**3b. Live file claims** (soft locks, per folder, across workspaces and windows).

- **Store:** `<config>/claims/<folder-hash>.json` with `{path, session, bot, workspace, since, heartbeat}`.
  - Written under the same file lock the ledger already uses (`workspace_changes.cpp:523-526`), so two windows and the background service see each other.
  - A claim expires after 2 min without a heartbeat or at turn end.
- **Set automatically** at tool start for Edit/Write/MultiEdit/NotebookEdit; the hook already exists at `workspace_changes.cpp:643-656`. Bash writes detected after the fact are recorded as claims too.
- **On overlap**, before the tool runs, in the permission path (`approvals.cpp:45-94`; Claude Code `can_use_tool`, ACP `request_permission`). The setting `[agents] overlap = warn | ask | serialize | off` decides; the default is **warn** for user sessions and **serialize** for delegations and parallel forks:
  - **warn:** the edit goes through. Both bots get a system note at their next turn ("⚠ shared.txt is also being edited by Fixo (session A2) since 11:04"). The user gets a "Files in conflict" Activity item.
  - **ask:** the permission card says "Fixo is editing shared.txt right now", with Allow anyway / Wait for Fixo / Deny.
  - **serialize:** the tool call is held (the permission answer is deferred) until the claim is released or 2 min pass, then it is allowed with a note. The bot shows as "waiting for Fixo" (a new `Queued` substate) in Activity.
- **Bots are told:** a new MCP tool `claims_list` / `claim_files(paths)` lets a bot check or reserve before a long edit. The system prompt for delegations and forks mentions it.

**3c. Conflict detection and resolution.**

- When a file gets a second writer whose write happened after another session's write and before that session's turn ended (overlapping windows), mark the entry **`conflict`**.
- Show an Activity item and an Inbox "conflict" item (the kind already exists) with **Compare**:
  - a 3-pane diff of base (`before` in the ledger) / A's last write / current, built from the per-writer snapshots (store each writer's post-write blob hash);
  - actions **Keep current · Restore A's · Ask A to re-apply · Open in review**.
- The workspace review already refuses unsafe reverts between workspaces (`review_model.cpp:314`). Extend the same check to writers inside one workspace.
- **Automatic resolution (owner requirement, `[agents] conflicts = auto | ask`, default auto; `workspace/conflict_resolver`, `conflict_auto`).** Once neither writer still holds the file, Odin 3-way merges base / A's write / the file now (B's own start, `Writer.before`, as base when B edited on top of A). No true conflict: written at once (re-checked first), recorded in the ledger as `merge` with both writers, unreviewed. True conflicts: the non-conflicting changes are written, then a resolver bot (the workspace's idle Maestro session, else a background session of `[agents] conflict_bot`, any engine) gets both intents, both diffs and the conflicting parts; its result is verified (no markers, every one-sided change still there). Failure or `conflict_timeout`: the file is put back and the "needs you: conflict" item stays, Compare Writers prefilled with the attempt. Activity shows "Resolving…" then "Merged changes from A and B in f (auto)"; the review offers See How It Was Merged… (read only) and Undo Merge. A worktree Apply git refused is merged per file the same way (applied when every file merges cleanly). **Gaps closed:** a failed or timed-out attempt is retried before the user sees it: once more by the same bot told why it was not accepted, then by a different one (`[agents] conflict_fallback_bot`, else the same bot on another installed engine); only then the "needs you" item, Compare Writers prefilled with the best attempt, every attempt listed in the Activity item. Another bot writing the file while a resolver works: the resolver's merge is kept when it is in the file, else merged again from the new version (the resolver's verified write as A), at most 3 times. A worktree file truly in conflict goes to the same resolver flow (the run's task and whoever changed the folder as intents) in a copy under `<config>/worktrees/<run>.merge`; all the run's files are written together once merged (re-checked against the folder), else none, the worktree kept. Unreviewed "merged" Activity items are rebuilt from the ledgers after a restart.

**3d. Concurrency limit and queue view.**

- Settings › AI › Parallel work:
  - **"Bots at once in one folder"** (new, default 3; it counts user sessions, delegations, direct runs, forks and routines in the same root);
  - the existing `max_parallel` and `queue_concurrency`, made editable live (no restart).
- Routines go through the same limiter.
- Show the queue in Activity's QUEUED group and in the Board's Queue tab: position, why it waits ("3 bots already in wsA" or "waiting for Fixo's claim on x.cpp"), and **Run now**, which overrides the limit once.
- Fix the parent-holds-slot deadlock: a parent waiting on its child releases its slot while waiting (`orchestrator.cpp:179`).

**3e. Opt-in isolation per run.** "Run in a worktree" as a checkbox when forking or delegating (it exists for flows; default off). It is the recommended setting when overlap is `serialize` and the bots touch the same module. Results come back as a diff to apply, using the existing flow worktree path (`orchestrator.cpp:771-857`).

**Effort:** 3a 1 day; 3b 4–5 days; 3c 3–4 days; 3d 2–3 days; 3e 1–2 days.

### B4. Owner input 3: parallel instead of queues

**Send-to-busy-session options.** When the session is Working or Waiting, the Send button becomes a split button (and the Enter behavior follows the default below):

| Option | Keys | Behavior |
|---|---|---|
| **Run in parallel** (default) | Enter | Forks a sibling session in the same workspace that starts **now** (below). |
| **Steer** | Mod+Enter | Sends the message into the running turn: "also update the docs". Claude Code stream-json reads user messages mid-turn (applied at the next tool boundary). For ACP agents there is no mid-turn input in the protocol, so the option is disabled with the tooltip "Codex/Gemini can't take a message mid-turn"; check each engine's capability flag in `engine_catalog` / `engine::Profile` (new `supports_steer`). A steered message is shown in the chat right away, marked "↪ sent while working". |
| **Queue** | Alt+Enter | Today's behavior, explicit. The chip lists every queued message, editable and reorderable, each sent as **its own turn** instead of merged (`flush_queue` today joins them). The queue persists (B2a). |
| **Interrupt & send** | menu only | Today's "Send Now (interrupt)". |

- **The default is a setting** (`[ai] busy_send = parallel | steer | queue`; owner wants `parallel`).
- **Guard:** if the session is *Waiting for you* (a permission), Enter does not fork. It shows "Answer the pending permission first, or Run in parallel" inline, because a fork would multiply the waiting.

**How "Run in parallel" works:**

- **Engine-native fork first.** Claude Code `--resume <id> --fork-session` gives a branch with the full context and its own new session id.
- **Otherwise seed from the editor-kept history.** `session_history` → `seed_next_fresh()` / `handoff_` (`agent_session.cpp:406-414`), trimmed to the last N turns plus a summary (`agent_summary`).
- **The fork is a real session record:**
  - `parent = <key>` and `fork_of_block = <block index>`;
  - same workspace, engine, model and bot;
  - title "↳ <message head>";
  - it runs out of the panes (background) by default, so the main tab stays in front.
- **Shown in the main chat** as a **fork card**, the same component as direct @bot cards (`agent_view_direct.cpp`): live status, elapsed time, files touched, then the result summary when done, with **Open**, **Stop**, **Send to Review**.
- **Merged back into the main chat:**
  - when the fork ends, a short note is injected into the parent's **next** turn ("While you worked, a parallel run did X; files: a.cpp, b.cpp; result: …"). It is never sent mid-turn, and is the same mechanism as direct-route notes (`direct_route.cpp:257-268`);
  - "Merge into this chat" copies the fork's final answer as a quoted block.
- **Conflicts with Pain 3:**
  - forks and their parent run under **overlap = serialize** by default (B3b), and each fork is told in its system prompt which files the parent has claimed;
  - if the message mentions files the parent is editing, the fork card suggests "Run in a worktree" (B3e) before starting;
  - forks count toward "bots at once in one folder" (B3d); over the limit, the fork waits in QUEUED with a visible reason, not silently.
- **Files:**
  - `agent_view.cpp` (`send`, `say`, `deliver`, `flush_queue`, queue chip UI);
  - new `session/fork.{hpp,cpp}` (record creation and seeding; pure parts tested);
  - `sessions.cpp` (new `fork_session`);
  - `session_model.hpp` (`parent`, `fork_of_block`);
  - `agent_session.cpp` (steer: a `send_now` that writes a user message while in turn, Claude only);
  - `claude_engine.cpp` (`--fork-session`);
  - `ui/panels/agent*.xml` (split button).
- **Effort:** 5–7 days (steer 1–2; fork 3–4; per-message queue 1).

### B5. Owner input 2: remove the TEAM & BOTS sidebar section

**WORKSPACES rows become two-level:**

```
▾ ● Workspace 1           wsA · 3 bots · needs you · 2 changes
     🦉 Maestro  · Permission A2      ◆ needs you        (small 14 px mascot, 11 pt text)
     🦉 Maestro  · long job A1        ● working 2m
     🐙 Fixo     · @fixo fix lint     ● working 40s
     🦉 Maestro  · A3                 ✓ done (unread)
▸ ● Workspace 2           wsB · 2 bots · needs you
```

- **Rows come from the activity hub** (B0) filtered by workspace: same name and mascot as TEAM & BOTS today, smaller.
- **Status:** working / needs you / stuck / error / done-unread / queued. Idle open sessions are hidden behind "+2 idle".
- **Click jumps** (switch workspace, front the tab, scroll to the pending card). Hovering shows ✕ to stop.
- **Expanded by default** for the current workspace and any workspace with needs-you; collapsed otherwise. The collapse state is kept per workspace (`Entry.collapsed`).
- **Where TEAM & BOTS' functions go:**
  - **"+" new bot** → the TEAM window (Mod+Shift+T, which exists), plus a "New Bot…" item in the WORKSPACES section's "+" menu (New Workspace / New Session / New Bot…).
  - **Team window** (the ▦ grid button today) → the title-bar Activity pill's menu ("Team…", "Bots Board…"), and the command palette.
  - **Presence ("who works now")** → the per-workspace bot rows above (they *are* presence, now for all workspaces instead of only the focus session), plus the "now" panel in the Team window, fed by the hub.
  - **Per-bot queue counts ("2 queued")** → the bot row shows "☰ 2"; QUEUED in Activity.
  - **Strip ✕ (kill)** → the hover ✕ on the bot row.
- **Files:**
  - `ui/workspace.xml` (drop `sec.team`);
  - `explorer.cpp` (`apply_layout`, section list, Settings › Sidebar);
  - `team.cpp` (strip code becomes a data provider or is removed);
  - `workspaces_panel.cpp` (child rows; row cache);
  - `sessions.cpp` (`activities` per workspace now returns items, not counts).
- **Migration:** users who had TEAM & BOTS visible get a one-time hint "Bots now live under each workspace".
- **AI SESSIONS** stays for history ("saved", "from this folder") but could later fold into the same tree.
- **Effort:** 3–4 days on top of B0.

---

## C. Milestones (ordered by impact/effort)

| # | Milestone | Contents | Effort | Why this order |
|---|---|---|---|---|
| **M1** | Stop losing work (quick fixes) | B2b: closing a tab keeps the bot running; Mod+W on agent tabs. Fix P1-1 (`background_` on detach; no `show()` from another workspace). Seed `blocks_seen_` after load ("6001 new"). Clear stale presence. Persist the draft on close (minimal B2a: draft only). No auto "New session" on workspace creation. Status-bar "needs you" opens the waiting session. | 3–4 d | Highest-pain defects, all small and local |
| **M2** | One activity model + Activity modal + title-bar pill | B0 and B1a/B1b; DoneUnread with `seen_at`; Failed state; incremental updates (drop full rescans); dock badge | 7–9 d | Foundation for M3–M6; fixes "who needs me" across workspaces |
| **M3** | Bots under workspaces; remove TEAM & BOTS | B5 (+ jump-to-needs-you B2e) | 3–4 d | Visible sidebar win; owner request; uses M2 |
| **M4** | Parallel instead of queue | B4: split Send (Run in parallel default / Steer / Queue / Interrupt); fork with fork cards and notes back; per-message persistent queue | 5–7 d | Owner request; needs M2 for fork visibility; ship with M5's serialize default or as warn-only first |
| **M5** | Coordination | B3a every writer; B3b claims with warn/ask/serialize; B3d per-folder limit, live settings, queue reasons, deadlock fix; MCP `claims_list` | 7–9 d | Makes M4's parallel default safe |
| **M6** | Instant return to place | Full B2a view state (scroll anchor, folded cards, selection, queue); B2c MRU switcher across workspaces; B2d back/forward over sessions and workspaces; switch benchmark in CI | 4–5 d | Smooths heavy multitasking once M1 stops the losses |
| **M7** | Workspace board (kanban) | B1c: derived columns plus drag override, Pinned, per-card bot list, search | 4–5 d | Owner inspiration (a); builds on M2 and the ledger |
| **M8** | Conflict resolution + isolation | B3c 3-pane compare and actions; B3e worktree per fork/delegation | 4–6 d | Completes Pain 3 after claims reduce how often it happens |
| **M9** | Workspaces table | B1d table, sizes on a worker, bulk actions; treemap last | 3–4 d (+2 treemap) | Housekeeping; lowest urgency |

| **M10** | Bots that really move between engines | See "M10" below: skills follow the bot to its engine; the orchestrator's own sub-agent calls are routed through Odin when the bot runs on another engine; workflow docs kept in sync with the bots' engine/model | 6–8 d | Field report (Windows): moving the p2 reviewers to Codex only half-worked |

**Total:** about 46–61 developer-days. M1 alone removes the reproduced data-loss and focus-stealing bugs within a week.

### Test hooks to add with the work

- `activity:dump`, `activity:open`, `activity:act:<n>:<allow|deny|stop|read>`
- `sess:close-tab`
- `sess:fork:<text>`, `sess:steer:<text>`
- `claims:dump`
- `wsboard:dump`, `wsboard:move:<n>:<column>`

All of them fit `EditorApp::run_automated`. The scenarios in this audit (`/tmp/odin-mt/run.sh`) can become CI end-to-end tests with `fake_claude.py`: `wait:`, `permission` and `multiedit:` already cover them.

## Screenshots referenced

`/tmp/odin-mt/shots/`:

| File | Shows |
|---|---|
| `10-in-B.png` | Workspace B with a toast for B1, presence "working" |
| `11-back-in-A.png` | Counts overlap ("4 bots working" + "needs you (2)"), stale presence |
| `12-background.png` | "Background bots" lists the visible tabs; folder, not workspace |
| `13-board.png` | No workspace on cards; A3 missing from Done |
| `14-inbox.png` | Inbox with both permissions labeled by workspace |
| `20-L1-open.png`, `21-L1-top-draft.png` | Long session; "6001 new" bug |
| `22-L2.png`, `23-back-L1.png` | Workspace switch keeps scroll and draft |
| `24-closed.png` | Mod+W did not close the agent tab |
| `30-before-close.png`, `31-after-close.png`, `32-reopened.png` | Tab close loses draft and scroll |
| `40-two-bots-same-file.png`, `41-review.png` | Two bots, same file, no warning, single attribution |
| `42-closed-running.png`, `43-closed-working.png` | Intermediate runs (the click hit another tab or missed the ✕) |
| `44-closed-working.png` | Closing a working tab killed the bot; stale presence |
| `50-queued.png` | Queue chip shows only the last message |

## M10. Bots that really move between engines (field report)

A real case on Windows: the two p2 reviewers (self-reviewer-p2, reviewer-p2) were moved from Claude Code (Opus) to Codex (6.3 Astra, effort high / xhigh) through the bot's card. The Odin Assistant then had to tell the user three manual follow-ups before the verdicts could be trusted. Each one is a gap in Odin:

1. **Skills don't follow the bot.** The bots rely on the house skills (review-criteria, dominio-farmacia, coding-pattern, go-pattern, angular-pattern). They exist for Claude Code only; on Codex the reviewer runs without the review criteria, and self-reviewer-p2 is the gate before the MR.
   - Fix: when a bot's engine changes (or a bot runs on an engine), Odin publishes the skills the bot uses to that engine's skill location (Codex: `~/.codex/skills`, per engine via `engine::Setup::skills`), translated to its format, and keeps them in sync (hash-stamped like published agents; never overwrites a user-edited copy without asking).
   - The bot card shows "skills: 5 of 5 available on Codex" or what's missing, with a one-click publish.
   - Which skills a bot uses: from its contract (`skills = [...]`, see docs/plans/bot-contract.md), else detected from its prompt/agent file, else asked once.
2. **The engine switch is bypassed when the orchestrator calls the bot itself.** The switch is applied when the bot runs through Odin (`delegate`, `@bot`). If the orchestrator (Claude Code) calls `reviewer-p2` with its own Task/Agent tool, Claude Code runs its local sub-agent, on Opus.
   - Fix: for a bot assigned to another engine, Odin's Claude Code plugin installs a `PreToolUse` hook on `Task`/`Agent` that denies the call for that sub-agent and tells the orchestrator to use Odin's `delegate` tool with the same prompt (the reason text names the tool and arguments), so the call is routed to Codex. Alternative when hooks aren't available: publish the sub-agent file as a stub whose body only says to delegate through Odin.
   - Same for other orchestrating engines that have their own sub-agents (Kiro, Antigravity): their native call is redirected the same way where the engine allows it; where it doesn't, the bot card warns "called natively by <engine>, runs there".
   - The Activity view and the run card show the engine and model that actually ran, so a silent fallback to Opus is visible.
3. **Workflow docs drift from the bots' settings.** CLAUDE.md's model table still says opus for both reviewers after the switch.
   - Fix: Odin detects tables/lines in the workflow file (`WorkflowProfile` source) that name a bot's engine/model and, when the bot's settings change, offers a diff to update them (never edits silently). The bot contract becomes the single source; the workflow doc's table is generated from it when the user opts in.
   - Rules elsewhere in the doc that restrict engines (e.g. "no Codex/Astra for the adversary") are parsed as constraints: changing a bot against such a rule warns with the line; this case passes because the rule applies only to the adversary.
4. **Verification before trusting the switch.** A "Test run" on the bot card runs the bot once on its new engine against a sample (the last ticket's diff or a chosen one) and shows its report next to the previous engine's report for the same input, with the skills it loaded and the effort used.

Effort: 6–8 d. Order: after M2 (the Activity view shows the engine that ran); item 1 and 2 first (they change verdicts), 3 and 4 after. Ties into the Bot Contract plan (skills, engine, model and effort become contract fields).
