# Roadmap

What is planned for Odin, grouped by area. Each item is a GitHub issue with its context and
acceptance criteria; comments and pull requests are welcome there. Items marked *good first issue*
are a good place to start.

## Engines

- [x] [#1](https://github.com/guilhermefmotta/custom-editor/issues/1) Engine: Codex CLI (OpenAI): built in through the `codex-acp` adapter (to verify against the real adapter)
- [ ] [#2](https://github.com/guilhermefmotta/custom-editor/issues/2) Engine: verify Gemini CLI over ACP and ship a preset (preset shipped: `gemini --acp`; a real session is still to verify)
- [x] [#3](https://github.com/guilhermefmotta/custom-editor/issues/3) Engine: OpenCode over ACP: built in (`opencode acp`; to verify against the real CLI)
- [ ] [#4](https://github.com/guilhermefmotta/custom-editor/issues/4) Engine: verify the Kiro engine against the real kiro-cli
- [ ] [#5](https://github.com/guilhermefmotta/custom-editor/issues/5) Engine: more agents via ACP — Cursor, Copilot CLI, Grok, Aider, local models (Ollama / LM Studio)
- [x] [#6](https://github.com/guilhermefmotta/custom-editor/issues/6) Engine picker per teammate (`engine:` in its file, the teammate form)
- [ ] [#7](https://github.com/guilhermefmotta/custom-editor/issues/7) ACP: map subagent sessions, terminals and turn cost (turn cost done: `usage_update`)

## Agent workflow

- [ ] [#8](https://github.com/guilhermefmotta/custom-editor/issues/8) Diff line annotations sent back to the agent
- [ ] [#9](https://github.com/guilhermefmotta/custom-editor/issues/9) "New task" button: create a worktree and a session in one step
- [ ] [#10](https://github.com/guilhermefmotta/custom-editor/issues/10) Run the same prompt on N agents and compare
- [ ] [#11](https://github.com/guilhermefmotta/custom-editor/issues/11) Warn about port conflicts across worktrees
- [ ] [#12](https://github.com/guilhermefmotta/custom-editor/issues/12) Cloud routines (Claude Code scheduled agents)
- [ ] [#13](https://github.com/guilhermefmotta/custom-editor/issues/13) Mobile / remote access to sessions and the inbox — first a companion to follow agents and approve (premium cloud relay)
- [ ] [#30](https://github.com/guilhermefmotta/odin-editor/issues/30) Agent-to-agent messages and a queue per agent

## Platforms and packaging

- [ ] [#14](https://github.com/guilhermefmotta/custom-editor/issues/14) Verify the background routines service on Windows and Linux
- [ ] [#15](https://github.com/guilhermefmotta/custom-editor/issues/15) Tray / menu-bar icon
- [ ] [#16](https://github.com/guilhermefmotta/custom-editor/issues/16) Linux: clicking a desktop notification opens the editor *(good first issue)*
- [ ] [#17](https://github.com/guilhermefmotta/custom-editor/issues/17) Packaging: signed and notarized macOS app
- [ ] [#18](https://github.com/guilhermefmotta/custom-editor/issues/18) Packaging: Windows installer
- [ ] [#19](https://github.com/guilhermefmotta/custom-editor/issues/19) Packaging: Linux AppImage and/or Flatpak

## Pipelines, merge requests and Git hosts

- [ ] [#20](https://github.com/guilhermefmotta/custom-editor/issues/20) Verify the GitHub path of Pipelines & MRs
- [ ] [#21](https://github.com/guilhermefmotta/custom-editor/issues/21) Merge request approval and merge actions
- [ ] [#22](https://github.com/guilhermefmotta/custom-editor/issues/22) Test Pipelines & MRs on a real self-hosted GitLab

## Language servers

- [ ] [#23](https://github.com/guilhermefmotta/custom-editor/issues/23) LSP: Java with jdtls
- [ ] [#24](https://github.com/guilhermefmotta/custom-editor/issues/24) LSP: gopls organize imports on save *(good first issue)*

## Interface, languages and accessibility

- [ ] [#25](https://github.com/guilhermefmotta/custom-editor/issues/25) Polish tooltips and combo boxes *(good first issue)*
- [ ] [#26](https://github.com/guilhermefmotta/custom-editor/issues/26) Internationalization (pt-BR first)
- [ ] [#27](https://github.com/guilhermefmotta/custom-editor/issues/27) Accessibility

## Infrastructure and docs

- [ ] [#28](https://github.com/guilhermefmotta/custom-editor/issues/28) CI: GitHub Actions builds are blocked (billing)
- [ ] [#29](https://github.com/guilhermefmotta/custom-editor/issues/29) Contributing guide and developer docs *(good first issue)*

## Not planned (for now)

- Bypassing Claude Code permissions from routines or automation: prompts are always answered by
  the user or by an approval rule the user wrote.
- Writing to `~/.claude/settings.json`: the integration stays a regular Claude Code plugin.
