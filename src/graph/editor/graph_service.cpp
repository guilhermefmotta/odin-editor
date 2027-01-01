#include "graph/editor/graph_service.hpp"

#include "app/editor_app.hpp"
#include "core/command_registry.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/raven.hpp"
#include "core/signals.hpp"
#include "editor/document_manager.hpp"
#include "graph/editor/graph_tools.hpp"
#include "session/agent_session.hpp"
#include "session/session_model.hpp"
#include "session/sessions.hpp"
#include "workspace/workspace.hpp"
#include "workspace/workspace_changes.hpp"
#include "workspace/workspaces_panel.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <format>
#include <map>
#include <thread>
#include <vector>

namespace ed::graph {

namespace fs = std::filesystem;

namespace {

double wall_now() {
	return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string key_of(const fs::path& root) { return files::generic(root); }

// `inner` is `outer` or inside it ('/' paths)
bool holds(const std::string& outer, const std::string& inner) {
	if (outer.empty() || inner.size() < outer.size() || inner.compare(0, outer.size(), outer) != 0) return false;
	return inner.size() == outer.size() || outer.back() == '/' || inner[outer.size()] == '/';
}

std::string ago(double seconds) {
	if (seconds < 60) return std::format("{}s ago", static_cast<int>(seconds));
	if (seconds < 3600) return std::format("{}m ago", static_cast<int>(seconds / 60));
	return std::format("{}h ago", static_cast<int>(seconds / 3600));
}

Json text_result(const std::string& t, bool error = false) {
	return Json::object({ { "result", Json::object({ { "text", t }, { "is_error", error } }) } });
}

// a graph read back from its graph.json: the communities from the nodes', the report as written
std::shared_ptr<const Result> load_stored(const fs::path& root, const fs::path& dir) {
	std::string text;
	if (!files::read(dir / "graph.json", text)) return nullptr;
	std::optional<Graph> g = from_json(text);
	if (!g) return nullptr;
	auto r = std::make_shared<Result>();
	r->graph = std::move(*g);
	r->corpus.root = root;
	for (NodeIndex i = 0; i < r->graph.node_count(); ++i) {
		const int c = r->graph.node(i).community;
		if (c < 0) continue;
		if (static_cast<size_t>(c) >= r->communities.members.size()) r->communities.members.resize(static_cast<size_t>(c) + 1);
		r->communities.members[static_cast<size_t>(c)].push_back(i);
	}
	for (size_t c = 0; c < r->communities.members.size(); ++c) r->communities.labels.push_back(std::format("Community {}", c));
	files::read(dir / "GRAPH_REPORT.md", r->report);
	return r;
}

} // namespace

struct GraphService::Impl {
	explicit Impl(EditorApp& a) : app(a) {}

	struct Waiter {
		std::function<void(std::shared_ptr<const Result>)> answer;
		double deadline = 0;
	};
	struct Entry {
		fs::path root;
		std::shared_ptr<const Result> result;
		bool building = false, again = false, stale = false, loading = false, announced = false;
		double built_at = 0;   // wall clock of the graph in `result` (its file's when read back)
		double last_start = 0; // when the last build started
		double took = 0;       // how long the last build took
		std::string error;
		std::vector<Waiter> waiting;
	};

	EditorApp& app;
	std::shared_ptr<bool> alive = std::make_shared<bool>(true);
	std::map<std::string, Entry> entries;
	Timer debounce, tick;
	int signal_sub = -1;

	bool enabled() const { return app.config().graph_enabled; }

	Entry* entry_holding(const fs::path& folder) {
		const std::string k = key_of(folder);
		Entry* best = nullptr;
		size_t best_len = 0;
		for (auto& [root, e] : entries) {
			if (holds(root, k) && root.size() >= best_len) {
				best = &e;
				best_len = root.size();
			}
		}
		return best;
	}

	// the options of a root's build: [graph] max_files, the workspace's search scope when it is the shown one
	DetectOptions options_for(const fs::path& root) const {
		DetectOptions o;
		o.max_files = static_cast<size_t>(std::max(1, app.config().graph_max_files));
		o.respect_gitignore = app.config().search_respect_gitignore;
		const Workspace& ws = app.workspace();
		const scope::SearchScope& sc = ws.search_scope();
		if (!sc.active()) return o;
		const auto& roots = ws.roots();
		for (const WorkspaceRoot& r : roots.list()) {
			if (key_of(r.path) != key_of(root)) continue;
			const std::string prefix = roots.multi() ? r.name + "/" : std::string();
			o.include = [sc, prefix](const std::string& rel) { return sc.in_scope(prefix + rel); };
		}
		return o;
	}

	Entry& ensure(const fs::path& root) {
		const std::string k = key_of(root);
		auto [it, added] = entries.try_emplace(k);
		Entry& e = it->second;
		if (!added) return e;
		e.root = root;
		// what was built last time answers at once; a build follows
		e.loading = true;
		std::weak_ptr<bool> weak = alive;
		std::thread([this, weak, root, k] {
			std::shared_ptr<const Result> stored = load_stored(root, GraphService::store_dir(root));
			double when = 0;
			std::error_code ec;
			if (stored) {
				const auto t = fs::last_write_time(GraphService::store_dir(root) / "graph.json", ec);
				if (!ec) when = wall_now() - std::chrono::duration<double>(fs::file_time_type::clock::now() - t).count();
			}
			post_ui([this, weak, k, stored, when] {
				if (weak.expired()) return;
				const auto it = entries.find(k);
				if (it == entries.end()) return;
				Entry& e = it->second;
				e.loading = false;
				if (stored && !e.result) {
					e.result = stored;
					e.built_at = when;
					answer_waiting(e);
					sessions_know(e);
				}
				start_build(e);
			});
		}).detach();
		return e;
	}

	void start_build(Entry& e) {
		if (!enabled()) return;
		if (e.building) {
			e.again = true;
			return;
		}
		e.building = true;
		e.stale = false;
		e.last_start = wall_now();
		const fs::path root = e.root;
		const std::string k = key_of(root);
		DetectOptions options = options_for(root);
		std::weak_ptr<bool> weak = alive;
		log::info(std::format("graph: building {}", k));
		std::thread([this, weak, root, k, options = std::move(options)] {
			std::shared_ptr<const Result> built;
			std::string error;
			try {
				Result r = run(root, options);
				if (!write_outputs(r, GraphService::store_dir(root), &error)) log::warn(std::format("graph: cannot save {}: {}", k, error));
				built = std::make_shared<const Result>(std::move(r));
				error.clear();
			} catch (const std::exception& ex) {
				error = ex.what();
			} catch (...) {
				error = "the build failed";
			}
			post_ui([this, weak, k, built, error] {
				if (weak.expired()) return;
				const auto it = entries.find(k);
				if (it == entries.end()) return;
				finish(it->second, built, error);
			});
		}).detach();
	}

	void finish(Entry& e, std::shared_ptr<const Result> built, const std::string& error) {
		e.building = false;
		e.took = wall_now() - e.last_start;
		if (built) {
			const bool first = !e.result;
			e.result = std::move(built);
			e.built_at = wall_now();
			e.error.clear();
			log::info(std::format("graph: {} - {} nodes, {} edges in {:.2f}s", key_of(e.root), e.result->graph.node_count(), e.result->graph.edge_count(), e.took));
			if (!e.announced) {
				e.announced = true;
				app.status("Graph: {} symbols · {} files · built in {:.1f}s", e.result->graph.node_count(), e.result->corpus.code.size(), e.took);
			}
			if (first) sessions_know(e);
		} else {
			e.error = error;
			log::warn(std::format("graph: {} failed: {}", key_of(e.root), error));
		}
		answer_waiting(e);
		if (e.again) {
			e.again = false;
			schedule(e, 2.0);
		}
	}

	void answer_waiting(Entry& e) {
		if (!e.result && e.building) return;
		std::vector<Waiter> w = std::move(e.waiting);
		e.waiting.clear();
		for (Waiter& x : w) x.answer(e.result);
	}

	// the sessions of the shown workspace get the graph's note in their instructions
	void sessions_know(const Entry&) {
		if (!app.workspaces().ready()) return;
		const std::string ws = app.workspaces().active_id();
		if (!ws.empty()) app.sessions().scope_changed_for(ws);
	}

	// a build soon, no more often than every max(10 s, 3x the last build's time)
	void schedule(Entry& e, double delay) {
		e.stale = true;
		const double gap = std::max(10.0, 3.0 * e.took);
		const double wait = std::max(delay, e.last_start + gap - wall_now());
		debounce.start(std::max(0.2, wait), false, [this] {
			for (auto& [k, x] : entries) {
				if (x.stale && !x.loading) start_build(x);
			}
		});
	}

	// the shown workspace's local roots get a graph
	void sync() {
		if (!enabled()) return;
		const Workspace& ws = app.workspace();
		if (!ws.has_folder() || ws.remote()) return;
		for (const WorkspaceRoot& r : ws.roots().list()) {
			std::error_code ec;
			if (fs::is_directory(r.path, ec)) ensure(r.path);
		}
	}

	// the folder a call is about: its session's working folder, else the one it gave
	fs::path folder_of(const Json& params) {
		const std::string of = app.sessions().resolve_session(params["session"].as_string(), fs::path(params["cwd"].as_string()));
		const std::string key = params["lane"].as_string().empty() ? of : params["lane"].as_string();
		session::AgentSession* me = key.empty() ? nullptr : app.sessions().engine_session(key, false);
		if (!me && !of.empty()) me = app.sessions().engine_session(of);
		if (me && !me->run_cwd().empty()) return me->run_cwd();
		if (!params["cwd"].as_string().empty()) return fs::path(params["cwd"].as_string());
		return app.workspace().has_folder() ? app.workspace().current_root() : fs::path();
	}

	// the root a folder's graph is built for: a root that holds it (a graph's, the shown workspace's),
	// else its repository, else the folder
	fs::path root_for(const fs::path& folder) {
		if (Entry* e = entry_holding(folder)) return e->root;
		const Workspace& ws = app.workspace();
		if (!ws.remote()) {
			const int i = ws.roots().root_of(folder);
			if (i >= 0) return ws.roots().list()[static_cast<size_t>(i)].path;
		}
		const fs::path repo = session::find_repo_root(folder);
		return repo.empty() ? folder : repo;
	}

	// a path a tool was given, as the graph names files (relative to its root)
	static std::string file_arg(const std::string& given, const fs::path& cwd, const fs::path& root) {
		if (given.empty()) return given;
		fs::path p(given);
		std::error_code ec;
		if (p.is_relative()) p = cwd / p;
		if (!fs::exists(p, ec)) return given;
		const fs::path rel = fs::relative(p, root, ec);
		const std::string r = files::generic(rel);
		if (ec || r.empty() || r.rfind("..", 0) == 0) return given;
		return r;
	}

	static std::string answer(const std::string& method, const Json& params, const Result& r, const fs::path& cwd, double built_at,
		bool building) {
		const Graph& g = r.graph;
		const fs::path& root = r.corpus.root;
		const int depth = std::clamp(params["depth"].as_int(1), 1, 6);
		if (method == "graph_query") {
			QueryOptions q;
			q.mode = params["mode"].as_string() == "dfs" ? "dfs" : "bfs";
			q.depth = std::clamp(params["depth"].as_int(3), 1, 6);
			q.token_budget = static_cast<size_t>(std::clamp(params["budget"].as_int(2000), 100, 50000));
			return query_graph(g, params["question"].as_string(), q);
		}
		if (method == "graph_node") return get_node(g, params["label"].as_string());
		if (method == "graph_neighbors") return get_neighbors(g, params["label"].as_string(), params["relation"].as_string());
		if (method == "graph_path") return shortest_path(g, params["from"].as_string(), params["to"].as_string());
		if (method == "graph_callers") return callers(g, params["symbol"].as_string(), depth);
		if (method == "graph_callees") return callees(g, params["symbol"].as_string(), depth);
		if (method == "graph_importers") return importers(g, file_arg(params["file"].as_string(), cwd, root));
		if (method == "graph_tests") return tests_of(g, file_arg(params["target"].as_string(), cwd, root));
		if (method == "graph_outline") return outline(g, file_arg(params["file"].as_string(), cwd, root));
		if (method == "graph_community") return get_community(g, params["id"].as_int(0));
		if (method == "graph_god_nodes") return god_nodes_text(g, static_cast<size_t>(std::clamp(params["top"].as_int(10), 1, 100)));
		if (method == "graph_report") return r.report.empty() ? graph_stats(g) : r.report;
		// graph_stats
		std::string s = graph_stats(g);
		s += std::format("\nRoot: {}\nBuilt: {}{}\n", files::generic(root), built_at > 0 ? ago(wall_now() - built_at) : std::string("now"),
			building ? " (updating now)" : "");
		return s;
	}
};

GraphService::GraphService(EditorApp& app) : impl_(std::make_unique<Impl>(app)) {}

GraphService& GraphService::of(EditorApp& app) {
	static GraphService* s = new GraphService(app); // lives as long as the app
	return *s;
}

fs::path GraphService::store_dir(const fs::path& root) {
	uint64_t h = 1469598103934665603ull;
	for (char c : files::generic(root)) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
	return files::config_dir() / "graph" / std::format("{:016x}", h);
}

void GraphService::init() {
	Impl& m = *impl_;
	std::weak_ptr<bool> weak = m.alive;
	m.app.workspace().on_changed([&m, weak](bool) {
		if (!weak.expired()) m.sync();
	});
	// a file saved in the editor: its root's graph again (debounced)
	m.signal_sub = signals::subscribe([&m, weak](const signals::Signal& s) {
		if (weak.expired() || s.kind != "file_saved") return;
		const std::string path = s.get("file.path");
		if (language_of(path).empty()) return;
		if (Impl::Entry* e = m.entry_holding(fs::path(path))) m.schedule(*e, 2.0);
	});
	// a bot's edit (the workspaces' ledgers): the shown workspace's graphs again
	m.app.workspace_changes().on_changed([&m, weak] {
		if (weak.expired() || !m.app.workspace().has_folder()) return;
		for (const WorkspaceRoot& r : m.app.workspace().roots().list()) {
			const auto it = m.entries.find(key_of(r.path));
			if (it != m.entries.end() && it->second.result) m.schedule(it->second, 4.0);
		}
	});
	// the calls that wait for a first build answer in time
	m.tick.start(5.0, true, [&m] {
		const double now = wall_now();
		for (auto& [k, e] : m.entries) {
			std::vector<Impl::Waiter> keep;
			for (Impl::Waiter& w : e.waiting) {
				if (w.deadline <= now) w.answer(nullptr);
				else keep.push_back(std::move(w));
			}
			e.waiting = std::move(keep);
		}
	});
	m.app.commands().add("graph.rebuild", "Graph: Rebuild the Code Graph of This Workspace", "", [this] {
		const Workspace& ws = impl_->app.workspace();
		if (!ws.has_folder() || ws.remote()) {
			impl_->app.status("Graph: only a local workspace has a code graph");
			return;
		}
		for (const WorkspaceRoot& r : ws.roots().list()) rebuild(r.path);
		impl_->app.status("Graph: building…");
	});
	m.app.commands().add("graph.report", "Graph: Show the Code Graph Report", "", [this] {
		const Workspace& ws = impl_->app.workspace();
		if (!ws.has_folder()) return;
		const fs::path report = store_dir(ws.current_root()) / "GRAPH_REPORT.md";
		std::error_code ec;
		if (!fs::exists(report, ec)) {
			impl_->app.status("Graph: not built yet (Graph: Rebuild the Code Graph)");
			return;
		}
		impl_->app.docs().open(report);
	});
	m.sync();
}

void GraphService::shutdown() {
	Impl& m = *impl_;
	m.alive.reset(); // the builds still running deliver nothing
	m.debounce.cancel();
	m.tick.cancel();
	if (m.signal_sub >= 0) signals::unsubscribe(m.signal_sub);
	m.signal_sub = -1;
	for (auto& [k, e] : m.entries) {
		for (Impl::Waiter& w : e.waiting) w.answer(nullptr);
		e.waiting.clear();
	}
}

void GraphService::rebuild(const fs::path& root) {
	Impl::Entry& e = impl_->ensure(root);
	if (!e.loading) impl_->start_build(e);
}

std::shared_ptr<const Result> GraphService::result_for(const fs::path& folder) const {
	if (Impl::Entry* e = impl_->entry_holding(folder)) return e->result;
	return nullptr;
}

std::string GraphService::context_note(const fs::path& folder) const {
	if (!impl_->enabled()) return {};
	const std::shared_ptr<const Result> r = result_for(folder);
	if (!r || r->graph.node_count() == 0) return {};
	return std::format(
		"## Code graph\nThis workspace has a code graph (Odin's native graphify: {} code files, {} nodes, {} edges, {} communities; "
		"kept up to date as files change). Ask it BEFORE grep or reading many files: `graph_query` {{question}} for how things fit "
		"together, `graph_callers` / `graph_callees` {{symbol}} for the impact of a change, `graph_outline` {{file}}, `graph_tests` "
		"{{target}}, `graph_path` {{from, to}}, `graph_node` {{label}}; `graph_report` for the overview (god nodes, communities). "
		"Answers are file:line lines: then read only the files they point to.\n",
		r->corpus.code.size(), r->graph.node_count(), r->graph.edge_count(), r->communities.members.size());
}

bool GraphService::dispatch(const std::string& method, const Json& params, ipc::Server::Reply reply) {
	if (!is_tool(method)) return false;
	Impl& m = *impl_;
	if (!m.enabled()) {
		reply(text_result("The code graph is off ([graph] enabled = false in editor.toml). Use search / find_files.", true));
		return true;
	}
	const fs::path cwd = m.folder_of(params);
	std::error_code ec;
	if (cwd.empty() || !fs::is_directory(cwd, ec)) {
		reply(text_result("No local folder to read a code graph of (a remote workspace's graph is not built yet). Use search / find_files.", true));
		return true;
	}
	const fs::path root = m.root_for(cwd);
	Impl::Entry& e = m.ensure(root);
	std::weak_ptr<bool> weak = m.alive;
	auto respond = [method, params, cwd, weak, &m, key = key_of(root), reply = std::move(reply)](std::shared_ptr<const Result> r) mutable {
		if (!r) {
			const auto it = weak.expired() ? m.entries.end() : m.entries.find(key);
			const std::string why = it != m.entries.end() && !it->second.error.empty() ? " (" + it->second.error + ")" : std::string();
			reply(text_result("The code graph of " + key + " is still being built" + why + ": ask again in a moment, or use search / find_files.", true));
			return;
		}
		double built_at = 0;
		bool building = false;
		if (const auto it = m.entries.find(key); it != m.entries.end()) {
			built_at = it->second.built_at;
			building = it->second.building;
		}
		// the answer off the UI thread (a query over a big graph takes a while), the reply back on it
		run_async([method, params, cwd, r, built_at, building, reply = std::move(reply)]() mutable {
			std::string text = Impl::answer(method, params, *r, cwd, built_at, building);
			post_ui([reply = std::move(reply), text = std::move(text)] { reply(text_result(text)); });
		});
	};
	if (e.result) {
		// an old graph answers now; a build follows when files may have changed since
		if (!e.building && wall_now() - e.built_at > 120.0) m.schedule(e, 0.5);
		respond(e.result);
		return true;
	}
	e.waiting.push_back({ std::move(respond), wall_now() + 90.0 });
	if (!e.loading && !e.building) m.start_build(e);
	return true;
}

void GraphService::test(const std::string& what) {
	Impl& m = *impl_;
	if (what == "rebuild") {
		for (auto& [k, e] : m.entries) m.start_build(e);
		return;
	}
	for (const auto& [k, e] : m.entries) {
		std::fprintf(stderr, "graph: %s %s nodes=%zu edges=%zu building=%d stale=%d took=%.2f%s\n", k.c_str(),
			e.result ? "ready" : "none", e.result ? e.result->graph.node_count() : 0, e.result ? e.result->graph.edge_count() : 0,
			e.building ? 1 : 0, e.stale ? 1 : 0, e.took, e.error.empty() ? "" : (" error=" + e.error).c_str());
	}
}

} // namespace ed::graph
