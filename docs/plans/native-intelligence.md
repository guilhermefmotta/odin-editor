# Native intelligence: code graph, condensed output, lean modes

Status: proposal and contract (2027-01-01). Owner's decision: build it natively in Odin, not as
skills on top of external tools. Odin will grow and take the dependencies this needs.

Goal: every workspace answers questions on a shorter, more coherent path, whatever the engine. Today
a bot greps and reads files to learn a repository, every command's full output goes back to the
model, and how tersely a bot writes or how much code it adds depends on skills the user installed.
Four ideas from outside tools become native features, the same on every engine:

| Idea | From | Becomes |
|---|---|---|
| A knowledge graph of the workspace, queried before raw search | graphify (Apache-2.0) | **N1–N4**: Odin's code graph, its MCP tools, its UI, optional AI enrichment |
| Command output condensed before it reaches the model | RTK (Apache-2.0) | **N5**: Odin's output condenser |
| The smallest change that solves the task | ponytail (MIT) | **N6**: the *Lean* mode |
| Terse replies, full technical substance | caveman (MIT skills; its engine/proxy parts are BSL and are **not** used) | **N6**: the *Terse* mode |

Ideas are re-implemented, not copied, and each source is credited in `docs/licenses.md` (NOTICE
for the Apache-2.0 ones). The `bundled_skills/` copies of graphify, rtk and ponytail stay until the
native features cover them, then are removed.

## A. What exists today (the seams)

| Seam | Where | Use |
|---|---|---|
| Workspace file index (cached, 170k files) | `src/features/index_search.*`, `src/workspace/` | The files the graph reads; the search scope limits it |
| `file_saved` and other events | `src/core/signals.hpp` | Incremental graph updates |
| MCP tools for bots, whitelist | `src/mcp/mcp_server.cpp`, `src/mcp/tool_registry.*` | `graph_*` tools on every engine |
| Maestro's generated instructions, session context Odin gives each engine | `src/team/` (session_skills, Maestro generation), `src/engine/*` | "Ask the graph first"; the Lean / Terse mode text |
| Claude Code plugin hooks (PreToolUse already used by bot_move) | `src/panels/claude_integration.*`, `src/team/bot_move.*` | Rewriting Bash commands through the condenser |
| ACP client (terminal capability off today) | `src/engine/acp_protocol.cpp` | Later: Odin runs ACP agents' commands and condenses them |
| Token usage | `src/analytics/` | "Tokens saved" by the condenser and the graph |
| Background jobs, Activity | `src/core/` workers, `src/activity/` | The graph's build shows as a job, never blocks the UI |

## B. Milestones

- **N1 Code graph core** (`src/graph/`, `third_party/tree-sitter/`). Tree-sitter (MIT, C) and the
  grammars of C, C++, Go, Rust, Python, JavaScript, TypeScript/TSX, Java, C#, Kotlin, Ruby, PHP,
  Bash, vendored and compiled in (no runtime to install). Per file: definitions (functions,
  methods, classes/structs/interfaces, constants), references/calls, imports, tests (test files
  and test functions), with file:line. A workspace graph: nodes (file, symbol), edges (defines,
  calls, imports, tests, inherits), each marked EXTRACTED (from the tree) or INFERRED (name
  resolution across files). Communities (Louvain), god nodes (highest degree), a plain-language
  summary (`report()`). Built in the background when a workspace opens, updated per saved file,
  stored per workspace in `<config>/graph/<workspace-id>/` (binary + JSON export), never inside the
  repository. Bounded by the workspace's search scope and `[graph] max_files` (default 200000).
  Remote workspaces: built on the remote side by `odin-server` (same code), queried over IPC.
- **N2 Graph for every engine.** MCP tools (G2), Maestro's instructions ("this workspace has a
  graph: ask it before grep / reading files"), and the same note in every session's context on
  every engine. `@graph <question>` in the composer answers from the graph without a session turn.
- **N3 Graph UI.** *Graph: Ask…* in the palette; **Map** modal (communities as clusters, zoom,
  click a node opens file:line); *Callers / Callees / Tests of This* in the editor's context menu;
  in the changes drawer, *Impact*: the callers and tests of what a bot changed; the graph's state in
  Activity ("Graph: 12,430 symbols · updated 3s ago").
- **N4 AI enrichment (on demand).** Docs, Markdown, PDFs and images become nodes linked to code
  (concepts, decisions, "this doc describes that module"), run by the default engine through
  Odin's engine core (no API key of its own), with a token budget shown before it starts. Never
  automatic.
- **N5 Output condenser.** `odin-editor --condense -- <cmd...>` runs a command with the same exit
  code and prints a condensed output: per-tool filters (git status/diff/log, cargo, go test, npm /
  pnpm / yarn, pytest, jest/vitest, make/cmake/ninja, ls/find/tree, grep/rg, docker, kubectl) that
  keep every error, failure, file:line and summary line and drop progress bars, repeated lines,
  passing-test noise and ANSI codes; unknown commands pass through untouched. The full output is
  kept (`<config>/condense/<id>.log`) and its path printed when lines were dropped. Claude Code:
  the Odin plugin's PreToolUse hook rewrites Bash commands to go through it. Stats: tokens saved
  per command in Token Usage. `[ai] condense = true` (Settings › AI), off per session.
- **N6 Lean and Terse modes.** Two built-in behaviors every session can have on any engine, given
  in the context Odin already writes for each session (so they need no skill): **Lean** (the
  smallest complete change, reuse before writing, no speculative code, a last line with what was
  skipped and the risks) and **Terse** (short replies, no filler, technical terms and code exact;
  persisted text such as commits and docs stays normal prose). Levels: off / lite / full / ultra.
  Settings › AI (`[ai] lean`, `[ai] terse`), per bot (teammate fields `lean:` / `terse:`) and per
  session (the composer's ▾). Maestro passes them on to the bots it delegates to.

## C. Order

N1, N5 and N6 run in parallel (separate folders). N2 and N3 start when N1's API (G1) is merged;
N4 last.

## D. Tests

- N1: a fixture repository per language (definitions, calls, imports, tests found with the right
  file:line); incremental update after an edit equals a full rebuild; a 100k-file synthetic tree
  builds under a time budget in `bench_graph`; communities stable for the same input.
- N2: each MCP tool against the fixture graph; Maestro's instructions mention the graph only when
  one exists.
- N5: golden files per filter (input, expected condensed output), exit codes preserved, unknown
  commands byte-identical, the hook's rewrite (fake_claude).
- N6: the session context per engine contains the mode text at each level; off means absent.

## E. Risks

- Tree-sitter grammars add size (each 0.2–2 MB of C): measured in the release zip; the rarely used
  ones can move behind a download later.
- Name resolution across files is heuristic: edges keep EXTRACTED / INFERRED so tools can say how
  sure they are.
- A condenser that drops the one line a bot needed: every filter keeps errors and file:line, the
  full log is one path away, and `[ai] condense` turns it off.

## G. Shared contract

### G1. Graph API (`src/graph/graph.hpp`, N1 owns)

```cpp
namespace ed::graph {
enum class NodeKind { File, Function, Method, Class, Struct, Interface, Enum, Constant, Module, Test };
enum class EdgeKind { Defines, Calls, Imports, Tests, Inherits, References };
enum class Certainty { Extracted, Inferred };
struct Node { uint32_t id; NodeKind kind; std::string name, qualified, file; int line = 0, end_line = 0; std::string language; int community = -1; };
struct Edge { uint32_t from, to; EdgeKind kind; Certainty certainty; int line = 0; };
struct Hit  { Node node; std::string why; };              // a query's answer row
class Graph {                                             // one workspace's graph, thread-safe reads
public:
	std::vector<Hit> def(std::string_view symbol) const;
	std::vector<Hit> callers(std::string_view symbol, int depth = 1) const;
	std::vector<Hit> callees(std::string_view symbol, int depth = 1) const;
	std::vector<Hit> importers(std::string_view file) const;
	std::vector<Hit> tests_of(std::string_view symbol_or_file) const;
	std::vector<Hit> outline(std::string_view file) const;
	std::vector<Hit> path(std::string_view from, std::string_view to) const;  // shortest path
	std::vector<Hit> query(std::string_view question, size_t budget_tokens) const; // keyword + BFS
	std::string report() const;                           // communities, god nodes, in words
	struct Stats { size_t files, symbols, edges; int communities; double built_at; };
	Stats stats() const;
};
class Service {                                           // owns the graphs, builds in the background
public:
	static Service& of(class EditorApp&);
	std::shared_ptr<const Graph> graph(const std::string& workspace_id) const; // null until built
	void rebuild(const std::string& workspace_id);
	Signal<const std::string&> changed;                   // a workspace's graph was (re)built / updated
};
}
```

### G2. MCP tools (N2 owns; answers are terse `file:line name — why` lines)

`graph_def {symbol}`, `graph_callers {symbol, depth?}`, `graph_callees {symbol, depth?}`,
`graph_importers {file}`, `graph_tests {target}`, `graph_outline {file}`, `graph_path {from, to}`,
`graph_query {question, budget?}`, `graph_report {}`. All read-only, scoped to the caller's
workspace, whitelisted for every engine.

### G3. Condenser (N5 owns: `src/condense/`)

`std::string condense(const std::vector<std::string>& argv, std::string_view output, int exit_code, Stats&)`
plus the `--condense` entry in `main.cpp`. Filters are pure functions (testable on golden files).

### G4. Modes (N6 owns: `src/modes/`)

`std::string mode_text(Mode mode, Level level)`; `struct ModeSettings { Level lean, terse; }`
resolved session > bot > `[ai]`. The text is appended by the code that writes each session's
context (one place per engine family), never by editing the user's files.

### G5. Ownership

N1: `src/graph/`, `third_party/tree-sitter*`, `cmake/tree_sitter.cmake`, `tests/unit_graph.cpp`,
`tests/fixtures/graph/`. N5: `src/condense/`, `tests/unit_condense.cpp`, `tests/fixtures/condense/`.
N6: `src/modes/`, `tests/unit_modes.cpp`. Shared files (`CMakeLists.txt`, `tests/CMakeLists.txt`,
`main.cpp`, `config.*`, `settings_modal.*`, `mcp_server.cpp`): small appended blocks only.
