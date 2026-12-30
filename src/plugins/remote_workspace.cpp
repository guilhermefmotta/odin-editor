#include "plugins/remote_workspace.hpp"

#include "core/files.hpp"
#include "features/text_search.hpp"
#include "plugins/host_protocol.hpp"
#include "remote/host.hpp"
#include "remote/routing.hpp"
#include "remote/target.hpp"
#include "workspace/file_index.hpp"

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <utility>

namespace ed::plugins {

namespace {

// "a/./b/../c" -> "a/c"; a URI's "ssh://host" (and a leading "/") kept; ".." above the top stays
// as a marker (the path is outside)
std::string normalize(const std::string& path, bool& escaped) {
	std::string prefix, rest = path;
	if (const size_t scheme = path.find("://"); scheme != std::string::npos) {
		const size_t slash = path.find('/', scheme + 3);
		prefix = slash == std::string::npos ? path : path.substr(0, slash);
		rest = slash == std::string::npos ? std::string() : path.substr(slash);
	}
	std::replace(rest.begin(), rest.end(), '\\', '/');
	const bool absolute = !rest.empty() && rest.front() == '/';
	std::vector<std::string> parts;
	size_t i = 0;
	escaped = false;
	while (i <= rest.size()) {
		size_t j = rest.find('/', i);
		if (j == std::string::npos) j = rest.size();
		const std::string part = rest.substr(i, j - i);
		i = j + 1;
		if (part.empty() || part == ".") continue;
		if (part == "..") {
			if (parts.empty()) escaped = true;
			else parts.pop_back();
			continue;
		}
		parts.push_back(part);
	}
	std::string out = prefix + (absolute ? "/" : "");
	for (size_t k = 0; k < parts.size(); ++k) out += (k ? "/" : "") + parts[k];
	return out;
}

bool under(const std::string& path, const std::string& root) {
	if (root.empty()) return false;
	if (path == root) return true;
	const std::string r = root.back() == '/' ? root : root + "/";
	return path.starts_with(r);
}

} // namespace

ResolvedPath resolve_plugin_path(const WorkspaceScope& ctx, const std::string& raw) {
	ResolvedPath out;
	if (raw.empty()) {
		out.error = "no path";
		return out;
	}
	const std::string root0 = ctx.roots.empty() ? std::string() : files::generic(ctx.roots.front());
	std::string generic = raw;
	std::replace(generic.begin(), generic.end(), '\\', '/');
	std::string editor;
	const bool absolute = generic.starts_with("/") || (generic.size() > 2 && generic[1] == ':' && generic[2] == '/');
	if (remote::is_remote_path(fs::path(generic))) editor = generic;
	else if (absolute) editor = ctx.remote && !ctx.roots.empty() ? files::generic(remote::editor_path(ctx.roots.front(), generic)) : generic;
	else {
		if (root0.empty()) {
			out.error = "no workspace folder for a relative path";
			return out;
		}
		bool escaped = false;
		const std::string rel = normalize(generic, escaped);
		if (escaped) {
			out.error = raw + " is outside the workspace";
			return out;
		}
		editor = root0 + "/" + rel;
	}
	bool escaped = false;
	editor = normalize(editor, escaped);
	if (escaped) {
		out.error = raw + " is not a valid path";
		return out;
	}
	out.editor = fs::path(editor);
	for (const fs::path& r : ctx.roots) {
		bool e = false;
		if (under(editor, normalize(files::generic(r), e))) out.inside = true;
	}
	if (!ctx.plugin_dir.empty()) {
		bool e = false;
		const std::string there = ctx.remote ? remote::host_path(out.editor) : editor;
		out.own = under(normalize(there, e), normalize(ctx.plugin_dir, e)) && (!ctx.remote || remote::key_of(editor) == remote::key_of(root0));
	}
	return out;
}

namespace {

// each argument's real place ("?" when it cannot be told), one per line: what is not there yet is taken
// from its nearest folder that is
constexpr const char* kRealPaths = R"sh(for a; do
	p=$a; rest=
	while [ ! -e "$p" ] && [ ! -L "$p" ] && [ "$p" != / ]; do rest="/$(basename -- "$p")$rest"; p=$(dirname -- "$p"); done
	if [ -d "$p" ]; then r=$(cd -P -- "$p" 2>/dev/null && pwd -P)
	else r=$(readlink -f -- "$p" 2>/dev/null || realpath "$p" 2>/dev/null); fi
	[ -n "$r" ] || { r="?"; rest=; }
	printf '%s\n' "$r$rest"
done)sh";

// a path of a request that reads or writes it: allowed by name (fs:any, fs:workspace in the workspace, the
// plugin's own folder to read), then, unless anything goes, where its links really lead
void with_path(const std::shared_ptr<const WorkspaceScope>& scope, const Json& params, bool write, RpcPeer::Reply reply,
	std::function<void(remote::Located where, RpcPeer::Reply reply)> go) {
	const WorkspaceScope& ctx = *scope;
	const std::string shown = params["path"].as_string();
	const ResolvedPath p = resolve_plugin_path(ctx, shown);
	if (!p.error.empty()) return reply(RpcResult::failure(kRpcInvalidParams, p.error));
	const bool any = has(ctx.granted, "fs:any"), workspace = has(ctx.granted, "fs:workspace"), own = p.own && !write;
	if (!any && !own && !(p.inside && workspace))
		return reply(RpcResult::failure(kRpcDenied, "permission denied: " + (p.inside || !workspace ? std::string("permission fs:workspace needed")
																								  : shown + " is outside the workspace's folders (fs:any needed)")));
	remote::Located where = remote::host_for(p.editor);
	if (!where.host) return reply(RpcResult::failure(kRpcInternal, files::generic(p.editor) + ": its remote is not connected"));
	if (any) return go(std::move(where), std::move(reply));
	if (!where.host->remote()) { // a folder of this computer beside the remote ones
		PathScope local;
		for (const fs::path& r : ctx.roots)
			if (!remote::is_remote_path(r)) local.roots.push_back(r);
		if (const std::string why = check_path(files::generic(p.editor), local, ctx.granted, write); !why.empty())
			return reply(RpcResult::failure(kRpcDenied, "permission denied: " + why));
		return go(std::move(where), std::move(reply));
	}
	std::vector<std::string> argv = { "sh", "-c", kRealPaths, "sh", where.path };
	const std::string key = remote::key_of(files::generic(p.editor));
	if (workspace)
		for (const fs::path& r : ctx.roots)
			if (remote::is_remote_path(r) && remote::key_of(files::generic(r)) == key) argv.push_back(remote::host_path(r));
	if (own) argv.push_back(ctx.plugin_dir);
	const size_t asked = argv.size() - 4;
	for (const std::string& a : argv)
		if (&a != &argv[2] && a.find('\n') != std::string::npos) return reply(RpcResult::failure(kRpcInvalidParams, "a path has no line breaks"));
	std::shared_ptr<remote::Host> host = where.host;
	host->exec(std::move(argv), "/", {}, {}, [where, asked, shown, reply, go = std::move(go)](remote::Result<remote::ExecResult> r) {
		std::vector<std::string> real;
		if (r.ok()) {
			size_t from = 0;
			for (size_t nl; (nl = r.value.out.find('\n', from)) != std::string::npos; from = nl + 1) real.push_back(r.value.out.substr(from, nl - from));
		}
		if (real.size() != asked || !real.front().starts_with("/"))
			return reply(RpcResult::failure(kRpcInternal, "cannot tell where " + shown + " is" + (r.ok() ? std::string() : ": " + r.error->message)));
		bool e = false;
		for (size_t i = 1; i < real.size(); ++i)
			if (real[i].starts_with("/") && under(normalize(real.front(), e), normalize(real[i], e))) return go(where, reply);
		reply(RpcResult::failure(kRpcDenied, "permission denied: " + shown + " leads outside the workspace's folders (fs:any needed)"));
	});
}

constexpr uint64_t kMaxRead = 16u << 20; // workspace.read, as the Lua host's

// one folder of the workspace on its Host
struct RootAt {
	std::shared_ptr<remote::Host> host;
	std::string path;   // on that host
	std::string prefix; // put before a relative path of it: "" for the first folder, else its absolute path and '/'
};

// the folders whose host is connected; relative results resolve again with resolve_plugin_path
std::vector<RootAt> located_roots(const WorkspaceScope& ctx) {
	std::vector<RootAt> out;
	for (size_t i = 0; i < ctx.roots.size(); ++i) {
		remote::Located where = remote::host_for(ctx.roots[i]);
		if (where.host) out.push_back({ where.host, where.path, i == 0 ? std::string() : (ctx.remote ? where.path : files::generic(ctx.roots[i])) + "/" });
	}
	return out;
}

// workspace.find / workspace.search over the folders, one after the other
struct Walk {
	std::vector<RootAt> roots;
	Json out = Json::array();
	size_t limit = 0;
	Json params;
	RpcPeer::Reply reply;
	std::mutex mutex; // `out`: batches come on worker threads
};

void find_step(const std::shared_ptr<Walk>& w, size_t i) {
	{
		std::unique_lock lock(w->mutex);
		if (i >= w->roots.size() || w->out.size() >= w->limit) {
			Json out = std::move(w->out);
			lock.unlock();
			return w->reply(RpcResult::success(std::move(out)));
		}
	}
	const RootAt& root = w->roots[i];
	remote::IndexRoot r;
	r.path = root.path;
	r.no_links = true;
	root.host->index({ r }, 200000,
		[w, i, globs = GlobList(w->params["glob"].as_string())](std::vector<IndexEntry>&& batch) {
			std::lock_guard lock(w->mutex);
			for (const IndexEntry& e : batch) {
				if (w->out.size() >= w->limit) return;
				if (!e.is_dir && (globs.empty() || globs.matches(e.path))) w->out.push(w->roots[i].prefix + e.path);
			}
		},
		[w, i](remote::Result<size_t> r) {
			if (!r.ok()) return w->reply(RpcResult::failure(kRpcInternal, "workspace.find: " + r.error->message));
			find_step(w, i + 1);
		});
}

void search_step(const std::shared_ptr<Walk>& w, size_t i) {
	{
		std::unique_lock lock(w->mutex);
		if (i >= w->roots.size() || w->out.size() >= w->limit) {
			Json out = std::move(w->out);
			lock.unlock();
			return w->reply(RpcResult::success(std::move(out)));
		}
	}
	const RootAt& root = w->roots[i];
	remote::SearchQuery q;
	q.root = root.path;
	q.query = w->params["query"].as_string();
	q.options.match_case = w->params["case"].as_bool();
	q.options.whole_word = w->params["word"].as_bool();
	q.options.regex = w->params["regex"].as_bool();
	q.include = w->params["glob"].as_string();
	q.max_hits = w->limit;
	q.max_file_size = 8u << 20;
	q.no_links = true;
	root.host->search(std::move(q),
		[w, i](std::vector<text_search::FileHits>&& batch) {
			std::lock_guard lock(w->mutex);
			for (const text_search::FileHits& f : batch)
				for (const text_search::Hit& hit : f.hits) {
					if (w->out.size() >= w->limit) return;
					w->out.push(Json::object({ { "path", w->roots[i].prefix + f.path }, { "line", hit.line + 1 }, { "column", hit.column + 1 }, { "text", hit.preview } }));
				}
		},
		[w, i](remote::Result<remote::SearchSummary> r) {
			if (!r.ok()) return w->reply(RpcResult::failure(kRpcInternal, "workspace.search: " + r.error->message));
			search_step(w, i + 1);
		});
}

} // namespace

bool serve_workspace(const std::shared_ptr<const WorkspaceScope>& scope, const std::string& method, const Json& params, RpcPeer::Reply reply) {
	const WorkspaceScope& ctx = *scope;
	const std::string shown = params["path"].as_string();
	if (method == "workspace.folders") {
		Json folders = Json::array();
		for (const fs::path& r : ctx.roots) folders.push(ctx.remote ? remote::host_path(r) : files::generic(r));
		reply(RpcResult::success(folders));
	} else if (method == "workspace.read") {
		with_path(scope, params, false, std::move(reply), [shown](remote::Located where, RpcPeer::Reply reply) {
			where.host->stat(where.path, [host = where.host, path = where.path, reply, shown](remote::Result<remote::FileStat> st) {
				if (st.ok() && st.value.exists && st.value.size > kMaxRead) return reply(RpcResult::failure(kRpcInternal, "too big to read: " + shown));
				host->read(path, [reply, shown](remote::Result<remote::FileData> r) {
					if (!r.ok()) reply(RpcResult::failure(kRpcInternal, "cannot read " + shown + ": " + r.error->message));
					else reply(RpcResult::success(Json(std::move(r.value.data))));
				});
			});
		});
	} else if (method == "workspace.write") {
		with_path(scope, params, true, std::move(reply), [shown, text = params["text"].as_string()](remote::Located where, RpcPeer::Reply reply) {
			auto write = [host = where.host, path = where.path, text, reply, shown] {
				host->write(path, text, std::nullopt, [reply, shown](remote::Result<remote::FileStat> r) {
					if (!r.ok()) reply(RpcResult::failure(kRpcInternal, "cannot write " + shown + ": " + r.error->message));
					else reply(RpcResult::success(Json(true)));
				});
			};
			// its folder first (a failure shows as the write's)
			const size_t slash = where.path.find_last_of('/');
			if (slash == std::string::npos || slash == 0) write();
			else where.host->mkdir(where.path.substr(0, slash), true, [write](remote::Result<bool>) { write(); });
		});
	} else if (method == "workspace.find" || method == "workspace.search") {
		if (!has(ctx.granted, "fs:workspace") && !has(ctx.granted, "fs:any")) {
			reply(RpcResult::failure(kRpcDenied, "permission denied: permission fs:workspace needed"));
			return true;
		}
		const bool search = method == "workspace.search";
		if (search && params["query"].as_string().empty()) {
			reply(RpcResult::failure(kRpcInvalidParams, "workspace.search: no query"));
			return true;
		}
		auto w = std::make_shared<Walk>();
		w->roots = located_roots(ctx);
		if (w->roots.size() < ctx.roots.size()) {
			reply(RpcResult::failure(kRpcInternal, method + ": the workspace's remote is not connected"));
			return true;
		}
		w->limit = static_cast<size_t>(std::clamp(params["limit"].as_int(search ? 200 : 500), 1, 5000));
		w->params = params;
		w->reply = std::move(reply);
		if (search) search_step(w, 0);
		else find_step(w, 0);
	} else {
		return false;
	}
	return true;
}

} // namespace ed::plugins
