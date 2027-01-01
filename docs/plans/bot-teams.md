# Teams of bots (Team & Bots (name))

Status: phase 1 built, phase 2 core built (uncommitted); the rest of phase 2 and phases 3 and 4 planned.

## Why

Today Odin has one team: every bot and every skill the user has, all of them aimed at
software work. If the user also wants a marketing team, putting all those bots and skills in one
roster causes two problems:

- **The engine gets confused:** Maestro reads a roster of 20 bots and 40 skills and delegates a
  campaign brief to `cavecrew-builder`.
- **Tokens are wasted:** every session carries every bot's description and every skill's summary,
  graphify's context included, even when half of them have nothing to do with the work.

A **team** is a named group of bots, and optionally skills and a workflow, for one kind of work:
*Impl*, *MKT*, *Ops*. One team answers to one workflow, so several teams mean several workflows
side by side.

## The rule

**Selecting a team isolates it completely.** While *MKT* is selected:

- Only MKT's bots are on Maestro's roster, in the `--agents` file, in the sidebar and in delegation
  (`delegate`, `message_agent`, `queue_task`).
- Only MKT's skills are described to Maestro, when MKT names any. A team that names no skills keeps
  all of them.
- Maestro is in every team: he is the orchestrator, not a specialist.
- A bot's own on/off stays as the user set it. A bot turned off stays off in every team, and a team
  never switches a bot on.

Teams talk to each other only through an explicit action (phase 3): `@impl look at what MKT did`
opens a **new** session on the Impl team with a handoff of MKT's session. The two teams never share
a roster.

## UX

- In the **Team & Bots** header, to the left of `+`: a new **Teams** button (the `bots` icon).
- The header shows the team at work: `Team & Bots` with no team selected, `Team & Bots (MKT)` with
  one selected.
- The Teams button opens a menu:
  - `All bots (no team)` and each team with its bot count; the selected one is checked.
  - `New Team...` asks for a name, then opens the bots modal.
  - When a team is selected: `Bots and Skills of MKT...`, `Rename MKT...`, `Delete MKT...`.
- **Bots modal:** the team's name, a checkbox per bot (Maestro is not listed: he is always in) and a
  checkbox per skill (none ticked: every skill), then Save / Cancel.
- Command palette: `Team: Switch Team...`, `Team: New Team...`, `Team: Choose the Bots of the Team...`.

## Data

`<config>/teammates/teams.json`:

```json
{
  "active": "mkt",
  "teams": [
    { "id": "impl", "name": "Impl", "bots": ["gito", "cavecrew-builder"] },
    { "id": "mkt", "name": "MKT", "bots": ["copywriter", "seo"], "skills": ["brand-voice"], "workflow": "campaign" }
  ]
}
```

- The id is made from the name (`Team MKT` becomes `team-mkt`) and made unique with a suffix. It
  stays the same when the team is renamed, because sessions and flows refer to it.
- A bot id that no longer exists stays in the list, so a project's bot comes back when its
  workspace is opened again.
- If the active team is deleted, no team is active and every bot works again.

## Phases

### Phase 1: the team filter (built)

- `src/team/squads.{hpp,cpp}`: pure model (ids, select, rename, remove, isolation rules, JSON).
  Tests: `tests/unit_squads.cpp` (`unit_squads`, 33 checks).
- `Team::reload` reads `teams.json` and benches every bot outside the selected team (`enabled`
  false, the id kept in `benched_`). Because every consumer already honours `enabled`, one gate
  covers the roster (`claude_config`), the `--agents` file, the redirects, the sidebar, the CI
  center and the plugin AI app.
- `Team::save` and `set_enabled` never write a benched state into the bot's own file or into
  `looks.json`.
- `Team::maestro_roster` describes only the team's skills when the team names some.
- `src/team/squad_dialog.{hpp,cpp}`: the bots and skills modal.
- `TeamPanel`: the Teams button, the menu, the header title, the palette commands.
- `Explorer::set_section_title`.

Limit: the team applies to sessions **started** after the switch. A session already open keeps
the roster it started with.

### Phase 2: full isolation at the engine level

Built (uncommitted):

- **Claude Code hook:** `<config>/bot-redirects.json` also lists the benched bots, each with a `team`
  field (`team::benched_for`, in `src/team/bot_move.{hpp,cpp}`). The PreToolUse hook denies a
  Task/Agent call for one with "not in the team MKT". No delegation is offered, and the call is
  denied even when no editor is running. `Team::write_redirects` writes both lists.
- **Skills:** a session started while a team that names skills is selected gets
  `--disallowedTools Skill(<name>)` for every other skill it knows (`Team::benched_skill_rules`, set
  in `AgentView` and on each lane).
- **Odin MCP:** `delegate`, `message_agent` and `queue_task` refuse a benched bot
  (`Team::bench_reason`). `team_list` already shows it as not enabled; a field that names its team is still to do.
- **Other engines:** `publish_bots` already skips bots that are not enabled, so benched bots are
  not published. Pruning the skills already published for other engines is still to do.
- Tests: `tests/unit_bot_move.cpp` `test_benched`.

Still planned:

Phase 1 filters what Odin hands to the engine. But Claude Code still loads, on its own,
`~/.claude/agents/*`, plugin agents (`caveman:*`) and `~/.claude/skills/*`. So a benched bot can
still be called through the native Agent tool. To close that gap:

- **Claude Code:** the plugin's PreToolUse hook (`bot-redirects.json`) denies a Task/Agent call for
  a benched bot, with the message "not in team MKT". The benched skills are published to the
  session as disabled (`--disallowedTools Skill(<name>)`, or the session's own settings file with
  `skillOverrides`).
- **Other engines:** `engine::Setup::publish_agents` and `publish_bot_skills` publish only the
  team's bots and skills to Kiro, Antigravity and OpenCode. `prune_bot_skills` removes the rest from
  Odin's copies.
- **Odin MCP:** `delegate`, `message_agent`, `queue_task` and `team_list` refuse, or leave out, a
  bot outside the session's team.
- **Graphify / native intelligence:** the graph context and the condenser are injected only if the
  team uses them (a team setting `intel: on|off`), so a marketing team does not pay for the code
  graph.
- Acceptance: a benchmark with `scripts/bench_intel.py` on the same questions with no team and
  with the Impl team, measuring tokens per turn (expected: fewer input tokens, with the
  roster and the skills smaller).

### Phase 3: teams bound to sessions and cross-team handoff

- A session records its team (`session.team`, kept in its metadata); the WORKSPACES row shows a
  chip with the team name. Switching the team in the header sets the team for new sessions only;
  an open session keeps its own, and its header lets the user change it (a restart of the engine
  with the new roster).
- `@<team-id> <text>` in the composer (the mention picker lists teams after bots): opens a **new**
  session on that team, seeded with a handoff of the current session (the summary Odin already
  builds for engine switches, plus the files changed). The two sessions are linked: the new one
  can `reply` to the first through `message_agent`, and the first shows a link card.
- No session ever holds two teams' rosters.

### Phase 4: a workflow per team

- `Squad::workflow` names a flow (`.odin/flows/<name>.yml`) or instruction file that replaces the
  orchestration rules for sessions of that team, so Impl follows the dev workflow and MKT a
  campaign workflow. `workflow_get` / `workflow_set` become per team.
- Team templates ("Marketing starter": copywriter, SEO, social, with their skills) to start from,
  in line with the paid teams of the open-core model.

## Risks

- **The team is global per Odin config (phase 1):** two windows share the selection. Phase 3
  moves it onto the session.
- **Phase 1 does not stop native agent loading on Claude Code;** phase 2 does.
- **A bot shared by several teams is fine:** the bot is the same file, and only its membership
  changes.
