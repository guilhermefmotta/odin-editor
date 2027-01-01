#include "graph/editor/graph_cli.hpp"

#include "core/files.hpp"
#include "graph/graph.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#endif

namespace ed::graph {
namespace {

namespace fs = std::filesystem;

// odin-editor.exe is a GUI program: started from a console it has no stdout / stderr of its own.
// The parent console's, when there is one and nothing was redirected (a pipe or a file stays).
void attach_console() {
#ifdef _WIN32
	const auto usable = [](DWORD which) {
		HANDLE h = GetStdHandle(which);
		return h != nullptr && h != INVALID_HANDLE_VALUE && GetFileType(h) != FILE_TYPE_UNKNOWN;
	};
	if (usable(STD_OUTPUT_HANDLE) && usable(STD_ERROR_HANDLE)) return;
	if (!AttachConsole(ATTACH_PARENT_PROCESS)) return;
	if (!usable(STD_OUTPUT_HANDLE)) (void)std::freopen("CONOUT$", "w", stdout);
	if (!usable(STD_ERROR_HANDLE)) (void)std::freopen("CONOUT$", "w", stderr);
	SetConsoleOutputCP(CP_UTF8);
#endif
}

void out(const std::string& text) {
	std::fwrite(text.data(), 1, text.size(), stdout);
	if (text.empty() || text.back() != '\n') std::fputc('\n', stdout);
	std::fflush(stdout);
}

int fail(const std::string& message, int code = 1) {
	std::fprintf(stderr, "%s\n", message.c_str());
	return code;
}

const char* kUsage =
	"Usage: odin-editor graphify [path] [--out dir]           build graph.json + GRAPH_REPORT.md (graphify-out/)\n"
	"       odin-editor graphify update [path]                the same (code only, no LLM)\n"
	"       odin-editor graphify query \"<question>\" [--dfs] [--budget N] [--depth N] [--graph path]\n"
	"       odin-editor graphify path \"<from>\" \"<to>\" [--graph path]\n"
	"       odin-editor graphify explain \"<node>\" [--graph path]\n"
	"       odin-editor graphify def|callers|callees|importers|tests|outline NAME [--depth N]\n"
	"       odin-editor graphify chain FROM TO\n"
	"       odin-editor graphify stats | report | gods [--graph path]\n"
	"Odin's native code graph (a C++ port of graphify: docs/graph.md).\n";

fs::path out_folder_name() {
	if (const char* o = std::getenv("GRAPHIFY_OUT"); o && *o) return fs::path(o);
	return fs::path("graphify-out");
}

fs::path default_graph() { return out_folder_name() / "graph.json"; }

// the value of `--name value` / `--name=value` at args[i] (i advanced); nullopt: not that flag
std::optional<std::string> flag(const std::vector<std::string>& args, size_t& i, std::string_view name) {
	const std::string& a = args[i];
	if (a == name) {
		if (i + 1 >= args.size()) return std::string();
		return args[++i];
	}
	if (a.size() > name.size() && a.compare(0, name.size(), name) == 0 && a[name.size()] == '=') return a.substr(name.size() + 1);
	return std::nullopt;
}

std::optional<Graph> load(const fs::path& path, std::string& error) {
	std::string text;
	if (!files::read(path, text)) {
		error = "error: no graph at " + files::generic(path) + " (build it first: odin-editor graphify .)";
		return std::nullopt;
	}
	auto g = from_json(text);
	if (!g) error = "error: " + files::generic(path) + " is not a graph.json";
	return g;
}

int build(const std::vector<std::string>& args) {
	fs::path root = ".";
	std::optional<fs::path> out_dir;
	DetectOptions options;
	unsigned threads = 0;
	bool have_path = false;
	for (size_t i = 0; i < args.size(); ++i) {
		if (auto v = flag(args, i, "--out")) {
			if (v->empty()) return fail("error: --out needs a folder");
			out_dir = fs::path(*v);
		} else if (auto m = flag(args, i, "--max-files")) {
			options.max_files = static_cast<size_t>(std::max(1, std::atoi(m->c_str())));
		} else if (auto t = flag(args, i, "--threads")) {
			threads = static_cast<unsigned>(std::max(0, std::atoi(t->c_str())));
		} else if (args[i] == "--no-viz" || args[i] == "--update" || args[i] == "--force" || args[i] == "--code-only") {
			// graphify's flags that change nothing here (no HTML, always a full AST pass)
		} else if (args[i] == "--no-gitignore") {
			options.respect_gitignore = false;
		} else if (!args[i].empty() && args[i][0] == '-') {
			return fail("error: unknown option: " + args[i] + "\n" + kUsage);
		} else if (have_path) {
			return fail("error: at most one path");
		} else {
			root = fs::path(args[i]);
			have_path = true;
		}
	}
	std::error_code ec;
	if (!fs::is_directory(root, ec)) return fail("error: path not found: " + files::generic(root));
	root = fs::weakly_canonical(fs::absolute(root, ec), ec);
	const fs::path dir = out_dir ? (out_dir->is_absolute() ? *out_dir : fs::absolute(*out_dir, ec))
								 : (out_folder_name().is_absolute() ? out_folder_name() : root / out_folder_name());
	out("Updating code graph in " + files::generic(root) + " (no LLM needed)...");
	// the output folder is never read as corpus
	const std::string out_rel = files::generic(fs::relative(dir, root, ec));
	if (!ec && !out_rel.empty() && out_rel.rfind("..", 0) != 0) options.exclude.push_back(out_rel + "/**");
	Result result = run(root, options, threads);
	std::string error;
	if (!write_outputs(result, dir, &error)) return fail("error: cannot write " + files::generic(dir) + (error.empty() ? "" : ": " + error));
	char line[256];
	std::snprintf(line, sizeof line, "%zu code files -> %zu nodes, %zu edges, %zu communities in %.2fs", result.corpus.code.size(),
		result.graph.node_count(), result.graph.edge_count(), result.communities.members.size(), result.seconds);
	out(line);
	out("  " + files::generic(dir / "graph.json"));
	out("  " + files::generic(dir / "GRAPH_REPORT.md"));
	if (!result.corpus.warning.empty()) out(result.corpus.warning);
	out("Code graph updated. Docs, papers and images need the AI pass: /graphify in your AI assistant.");
	return 0;
}

// the common tail of the read-only commands: --graph path, the positional arguments
struct ReadArgs {
	fs::path graph = default_graph();
	std::vector<std::string> positional;
	QueryOptions query;
	int depth = 1; // callers / callees (--depth); the query's own is query.depth
	bool ok = true;
	std::string error;
};

ReadArgs read_args(const std::vector<std::string>& args) {
	ReadArgs r;
	for (size_t i = 0; i < args.size(); ++i) {
		if (auto g = flag(args, i, "--graph")) r.graph = fs::path(*g);
		else if (auto b = flag(args, i, "--budget")) {
			char* end = nullptr;
			const long v = std::strtol(b->c_str(), &end, 10);
			if (b->empty() || *end || v <= 0) {
				r.ok = false;
				r.error = "error: --budget must be an integer";
			}
			r.query.token_budget = static_cast<size_t>(v);
		} else if (auto d = flag(args, i, "--depth")) {
			const int v = std::atoi(d->c_str());
			if (v < 1 || v > 6) {
				r.ok = false;
				r.error = "error: --depth must be an integer from 1 to 6";
			}
			r.query.depth = v;
			r.depth = v;
		} else if (auto c = flag(args, i, "--context")) r.query.context_filters.push_back(*c);
		else if (args[i] == "--dfs") r.query.mode = "dfs";
		else if (args[i] == "--bfs") r.query.mode = "bfs";
		else if (args[i] == "--all" || args[i] == "--undirected" || args[i] == "--directed" || args[i] == "--no-doc-demotion") {
			// graphify's, no effect on a code-only undirected graph
		} else r.positional.push_back(args[i]);
	}
	return r;
}

} // namespace

int run_cli(int argc, char** argv) {
	attach_console();
	files::utf8_process();
	std::vector<std::string> args;
	for (int i = 2; i < argc; ++i) args.emplace_back(argv[i]);
	if (!args.empty() && (args[0] == "--help" || args[0] == "-h" || args[0] == "help")) {
		std::fputs(kUsage, stdout);
		return 0;
	}
	const std::string cmd = args.empty() ? std::string() : args[0];
	if (cmd == "update" || cmd == "extract" || cmd == "build") return build({ args.begin() + 1, args.end() });
	static const char* const kRead[] = { "query", "path", "chain", "explain", "def", "callers", "callees", "importers", "tests", "outline",
		"stats", "report", "gods", "community" };
	bool read = false;
	for (const char* r : kRead) read = read || cmd == r;
	if (!read) return build(args);

	ReadArgs r = read_args({ args.begin() + 1, args.end() });
	if (!r.ok) return fail(r.error);
	const auto need = [&](size_t n, const char* usage) { return r.positional.size() >= n ? 0 : fail(usage); };
	if (cmd == "query" && need(1, "Usage: odin-editor graphify query \"<question>\" [--dfs] [--budget N] [--depth N] [--graph path]")) return 1;
	if (cmd == "path" && need(2, "Usage: odin-editor graphify path \"<source>\" \"<target>\" [--graph path]")) return 1;
	for (const char* one : { "def", "callers", "callees", "importers", "tests", "outline" })
		if (cmd == one && need(1, "Usage: odin-editor graphify def|callers|callees|importers|tests|outline NAME [--depth N] [--graph path]")) return 1;
	if (cmd == "chain" && need(2, "Usage: odin-editor graphify chain FROM TO [--graph path]")) return 1;
	if (cmd == "explain" && need(1, "Usage: odin-editor graphify explain \"<node>\" [--graph path]")) return 1;
	if (cmd == "community" && need(1, "Usage: odin-editor graphify community <id> [--graph path]")) return 1;
	if (cmd == "report") {
		std::string text;
		const fs::path report = r.graph.parent_path() / "GRAPH_REPORT.md";
		if (!files::read(report, text)) return fail("error: no report at " + files::generic(report));
		out(text);
		return 0;
	}
	std::string error;
	const std::optional<Graph> g = load(r.graph, error);
	if (!g) return fail(error);
	if (cmd == "query") out(query_graph(*g, r.positional[0], r.query));
	else if (cmd == "path" || cmd == "chain") out(shortest_path(*g, r.positional[0], r.positional[1]));
	else if (cmd == "def") out(get_node(*g, r.positional[0]));
	else if (cmd == "callers") out(callers(*g, r.positional[0], r.depth));
	else if (cmd == "callees") out(callees(*g, r.positional[0], r.depth));
	else if (cmd == "importers") out(importers(*g, r.positional[0]));
	else if (cmd == "tests") out(tests_of(*g, r.positional[0]));
	else if (cmd == "outline") out(outline(*g, r.positional[0]));
	else if (cmd == "explain") out(get_node(*g, r.positional[0]) + "\n" + get_neighbors(*g, r.positional[0]));
	else if (cmd == "stats") out(graph_stats(*g));
	else if (cmd == "gods") out(god_nodes_text(*g));
	else if (cmd == "community") out(get_community(*g, std::atoi(r.positional[0].c_str())));
	return 0;
}

} // namespace ed::graph
