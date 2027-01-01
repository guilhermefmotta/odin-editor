# The code graph

Odin keeps a knowledge graph of each workspace's code and answers the bots' questions from it, on
every engine. It is a C++ port of [graphify](https://github.com/Graphify-Labs/graphify) (Apache-2.0):
the same pipeline, the same files, the same answers, with no Python to install and fast enough to
run on its own when a workspace opens.

```
detect -> extract (tree-sitter) -> build -> cluster (Louvain) -> analyze -> GRAPH_REPORT.md + graph.json
```

- **Nodes**: files, classes / structs / interfaces, functions, methods, with `file:line`.
- **Edges**: `contains`, `method`, `calls`, `imports` / `imports_from`, `inherits`, `uses`..., each
  marked `EXTRACTED` (read from the syntax tree) or `INFERRED` (resolved by name across files).
- **Communities**: clusters of code that belong together (graphify's Louvain, seed 42), the most
  connected nodes ("god nodes"), surprising connections and suggested questions in the report.
- **Languages**: Python, JavaScript, TypeScript / TSX, Go, Rust, C, C++, Java, C#, Kotlin, Ruby, PHP, Bash.

The code is in `src/graph/` (the pipeline, pure code: `src/graph/graph.hpp`) and `src/graph/editor/`
(the editor's side). The plan is `docs/plans/native-intelligence.md` (N1, N2).

## In the editor

- When a local workspace opens, each of its folders gets its graph, built on a thread of its own
  (the window never waits). Only the folders of the workspace's search scope are read, and at most
  `[graph] max_files` code files.
- It is kept in `<config>/graph/<hash of the folder>/` (`graph.json`, `GRAPH_REPORT.md`), never in
  the repository. At the next start the stored graph answers at once, then it is built again.
- It follows the changes: a file saved in the editor, a bot's edit (the workspace's change ledger),
  or a question asked of a graph more than two minutes old builds it again (debounced, at most every
  10 s or 3x the last build's time).
- Palette: **Graph: Rebuild the Code Graph of This Workspace**, **Graph: Show the Code Graph Report**.
- Remote workspaces have no graph yet (it will be built by `odin-server`, next to the files).

```toml
[graph]
enabled = true      # false: no graph is built, the graph_* tools say so
max_files = 200000  # code files read at most
```

## For the bots: MCP tools

Read-only, allowed without a prompt, answered from the graph of the folder the calling session works
in (a folder that has none yet is built first; the call waits up to 90 s):

| Tool | Answers |
|---|---|
| `graph_query` {question, budget?, mode?, depth?} | the nodes and edges relevant to a question (BFS or DFS from the best matches), within a token budget |
| `graph_node` {label} / `graph_neighbors` {label, relation?} | one node (file:line, kind, community, degree) / its links |
| `graph_path` {from, to} | the shortest chain of relations between two nodes |
| `graph_callers` / `graph_callees` {symbol, depth?} | who calls it / what it calls, file:line |
| `graph_importers` {file} / `graph_tests` {target} / `graph_outline` {file} | importers, the tests of, a file's definitions |
| `graph_community` {id} / `graph_god_nodes` {top?} | a cluster's members / the core abstractions |
| `graph_report` / `graph_stats` | GRAPH_REPORT.md / size and age |

When a graph is built, every session's instructions (on every engine) get a "Code graph" section that
tells the bot to ask the graph before grep or reading many files; Maestro passes it on to the bots it
delegates to.

## On the command line

Headless (no window), graphify's commands and files:

```sh
odin-editor graphify .                       # graphify-out/graph.json + GRAPH_REPORT.md (like `graphify update .`)
odin-editor graphify . --out /tmp/g          # elsewhere (GRAPHIFY_OUT works too)
odin-editor graphify query "how does auth reach the database" [--dfs] [--budget 1500] [--depth 3]
odin-editor graphify def Client              # where it is
odin-editor graphify callers send --depth 2  # what reaches it
odin-editor graphify callees send
odin-editor graphify chain main save         # the path from one to the other
odin-editor graphify path A B | explain X | importers FILE | tests NAME | outline FILE
odin-editor graphify stats | gods | report | community 3
```

`--graph path` reads another graph.json. The graph.json is graphify's node-link format (networkx):
graphify's own tools read it, and `odin-editor graphify query` reads one graphify wrote.

## What stays with graphify (Python)

The AI extraction of documents, papers, images and video (concepts linked to code), and the exports
(HTML, Obsidian, Neo4j, wiki). The bundled `graphify` skill (`bundled_skills/graphify/`) uses Odin's
native graph first and the Python package only for those.
