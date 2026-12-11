#include "git/status_engine.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <git2.h>

#include <algorithm>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/types.h>
#endif

namespace ed::gitstatus {

namespace {

std::atomic<uint64_t> g_processes{ 0 };

// ---- hashing (FNV-1a, 64 bits) ----

constexpr uint64_t kFnvOffset = 1469598103934665603ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;

uint64_t fnv(const void* data, size_t size, uint64_t h = kFnvOffset) {
	const auto* p = static_cast<const unsigned char*>(data);
	for (size_t i = 0; i < size; ++i) {
		h ^= p[i];
		h *= kFnvPrime;
	}
	return h;
}

uint64_t fnv(std::string_view s, uint64_t h = kFnvOffset) { return fnv(s.data(), s.size(), h); }

// ---- a file's time and size, one system call ----

struct Sig {
	int64_t mtime = 0; // nanoseconds (Windows: 100 ns units)
	int64_t size = 0;
	bool dir = false;
	bool exists = false;
};

#ifdef _WIN32
std::wstring wide(const fs::path& p) { return files::os_path(p).wstring(); }

int64_t filetime(const FILETIME& t) { return (static_cast<int64_t>(t.dwHighDateTime) << 32) | t.dwLowDateTime; }
#endif

Sig sig_of(const fs::path& p) {
	Sig s;
#ifdef _WIN32
	WIN32_FILE_ATTRIBUTE_DATA data;
	if (!GetFileAttributesExW(wide(p).c_str(), GetFileExInfoStandard, &data)) return s;
	s.exists = true;
	s.dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	s.mtime = filetime(data.ftLastWriteTime);
	s.size = (static_cast<int64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
#else
	struct stat st;
	if (::stat(p.c_str(), &st) != 0) return s;
	s.exists = true;
	s.dir = S_ISDIR(st.st_mode);
#if defined(__APPLE__)
	const uint64_t m = static_cast<uint64_t>(st.st_mtimespec.tv_sec) * 1000000000 + st.st_mtimespec.tv_nsec;
	const uint64_t c = static_cast<uint64_t>(st.st_ctimespec.tv_sec) * 1000000000 + st.st_ctimespec.tv_nsec;
#else
	const uint64_t m = static_cast<uint64_t>(st.st_mtim.tv_sec) * 1000000000 + st.st_mtim.tv_nsec;
	const uint64_t c = static_cast<uint64_t>(st.st_ctim.tv_sec) * 1000000000 + st.st_ctim.tv_nsec;
#endif
	// both times, not m ^ c: equal ones (a file just written, a folder just changed) would cancel to 0
	s.mtime = static_cast<int64_t>(m * 0x9E3779B97F4A7C15ull ^ c);
	s.size = static_cast<int64_t>(st.st_size);
#endif
	return s;
}

uint64_t mix(uint64_t h, const Sig& s) {
	const int64_t v[3] = { s.exists ? 1 : 0, s.mtime, s.size };
	return fnv(v, sizeof v, h);
}

// The entries of a folder (name, time, size), one listing: Windows gives times and sizes with the
// names (no call per entry); POSIX one stat each.
template <class F>
void list_dir(const fs::path& dir, F&& each) {
#ifdef _WIN32
	WIN32_FIND_DATAW data;
	HANDLE h = FindFirstFileExW((wide(dir) + L"\\*").c_str(), FindExInfoBasic, &data, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
	if (h == INVALID_HANDLE_VALUE) return;
	do {
		const std::wstring name = data.cFileName;
		if (name == L"." || name == L"..") continue;
		Sig s;
		s.exists = true;
		s.dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
		s.mtime = filetime(data.ftLastWriteTime);
		s.size = (static_cast<int64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
		each(fs::path(name).string(), s);
	} while (FindNextFileW(h, &data));
	FindClose(h);
#else
	DIR* d = ::opendir(dir.c_str());
	if (!d) return;
	while (dirent* e = ::readdir(d)) {
		const char* name = e->d_name;
		if (std::strcmp(name, ".") == 0 || std::strcmp(name, "..") == 0) continue;
		each(std::string(name), sig_of(dir / name));
	}
	::closedir(d);
#endif
}

std::string trimmed(std::string s) {
	while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
	return s;
}

// ---- libgit2 ----

void init_libgit2() {
	static std::once_flag once;
	std::call_once(once, [] {
		git_libgit2_init();
		// status reads, never writes: no fsync to wait for; a modest object cache per repository
		git_libgit2_opts(GIT_OPT_ENABLE_FSYNC_GITDIR, 0);
	});
}

std::string last_error(const char* what) {
	const git_error* e = git_error_last();
	return std::string(what) + ": " + (e && e->message ? e->message : "unknown error");
}

template <class T, void (*Free)(T*)>
struct Owned {
	T* p = nullptr;
	Owned() = default;
	Owned(const Owned&) = delete;
	Owned& operator=(const Owned&) = delete;
	~Owned() {
		if (p) Free(p);
	}
	T** out() { return &p; }
	T* get() const { return p; }
};
using Repo = Owned<git_repository, git_repository_free>;
using Ref = Owned<git_reference, git_reference_free>;
using Config = Owned<git_config, git_config_free>;
using StatusList = Owned<git_status_list, git_status_list_free>;
using Index = Owned<git_index, git_index_free>;

bool config_true(git_config* cfg, const char* name) {
	int value = 0;
	return git_config_get_bool(&value, cfg, name) == 0 && value != 0;
}

char index_char(unsigned s) {
	if (s & GIT_STATUS_INDEX_NEW) return 'A';
	if (s & GIT_STATUS_INDEX_DELETED) return 'D';
	if (s & GIT_STATUS_INDEX_RENAMED) return 'R';
	if (s & GIT_STATUS_INDEX_TYPECHANGE) return 'T';
	if (s & GIT_STATUS_INDEX_MODIFIED) return 'M';
	return '.';
}

char worktree_char(unsigned s) {
	if (s & GIT_STATUS_WT_DELETED) return 'D';
	if (s & GIT_STATUS_WT_TYPECHANGE) return 'T';
	if (s & GIT_STATUS_WT_MODIFIED) return 'M';
	if (s & GIT_STATUS_WT_RENAMED) return 'R';
	return '.';
}

// "UU", "AA", "DU"... from the stages the index holds for the path (as git status names them)
void conflict_chars(git_index* index, const char* path, char& x, char& y) {
	const git_index_entry *ancestor = nullptr, *ours = nullptr, *theirs = nullptr;
	x = y = 'U';
	if (!index || git_index_conflict_get(&ancestor, &ours, &theirs, index, path) != 0) return;
	const bool a = ancestor != nullptr, o = ours != nullptr, t = theirs != nullptr;
	if (a && !o && !t) x = 'D', y = 'D';
	else if (!a && o && !t) x = 'A', y = 'U';
	else if (a && o && !t) x = 'U', y = 'D';
	else if (!a && !o && t) x = 'U', y = 'A';
	else if (a && !o && t) x = 'D', y = 'U';
	else if (!a && o && t) x = 'A', y = 'A';
	else x = 'U', y = 'U';
}

std::string oid_hex(const git_oid* oid) {
	char buffer[GIT_OID_MAX_HEXSIZE + 1] = {};
	git_oid_tostr(buffer, sizeof buffer, oid);
	return buffer;
}

} // namespace

// ---------------------------------------------------------------------------
//  Discovery
// ---------------------------------------------------------------------------

bool skipped_dir(std::string_view name) {
	static constexpr std::string_view kSkipped[] = { ".git", "node_modules", "target", "build", "dist", "vendor", ".gradle", "out" };
	return std::find(std::begin(kSkipped), std::end(kSkipped), name) != std::end(kSkipped);
}

std::string key_of(const fs::path& root) {
	std::string key = files::generic(root.lexically_normal());
	while (key.size() > 1 && key.back() == '/' && !(key.size() == 3 && key[1] == ':')) key.pop_back();
	return key;
}

std::vector<RepoInfo> discover(const fs::path& root, int depth) {
	std::vector<RepoInfo> found;
	// a remote root (ssh://, wsl://): its repositories' status comes from git there (Git::refresh)
	if (root.empty() || gitfiles::detail::is_remote(root)) return found;
	if (auto r = gitfiles::repo_at(root)) found.push_back(*r);
	// breadth first, folders only; a repository is not looked into (its own folders are its)
	std::vector<std::pair<fs::path, int>> pending{ { root, 0 } };
	size_t visited = 0;
	while (!pending.empty() && visited < 20000) {
		auto [dir, level] = std::move(pending.back());
		pending.pop_back();
		if (level >= depth) continue;
		std::error_code error;
		for (fs::directory_iterator it(dir, fs::directory_options::skip_permission_denied, error), end; !error && it != end; it.increment(error)) {
			++visited;
			const std::string name = it->path().filename().string();
			if (name.empty() || name[0] == '.' || skipped_dir(name)) continue;
			std::error_code e2;
			if (!it->is_directory(e2) || it->is_symlink(e2)) continue;
			if (auto r = gitfiles::repo_at(it->path())) {
				found.push_back(*r);
				continue;
			}
			pending.emplace_back(it->path(), level + 1);
		}
	}
	std::sort(found.begin(), found.end(), [](const RepoInfo& a, const RepoInfo& b) { return key_of(a.root) < key_of(b.root); });
	return found;
}

fs::path index_file(const fs::path& config_dir, const fs::path& root) {
	char name[32];
	std::snprintf(name, sizeof name, "%016llx.json", static_cast<unsigned long long>(fnv(key_of(root))));
	return config_dir / "repo-index" / name;
}

std::optional<std::vector<RepoInfo>> load_index(const fs::path& config_dir, const fs::path& root) {
	std::string text;
	if (!files::read(index_file(config_dir, root), text)) return std::nullopt;
	const auto json = Json::parse(text);
	if (!json || (*json)["root"].as_string() != key_of(root) || !(*json)["repos"].is_array()) return std::nullopt;
	std::vector<RepoInfo> repos;
	for (const Json& r : (*json)["repos"].items()) {
		RepoInfo info;
		info.root = fs::path(r["root"].as_string());
		info.git_dir = fs::path(r["git_dir"].as_string());
		info.common_dir = fs::path(r["common_dir"].as_string());
		info.worktree = r["worktree"].as_bool();
		if (info.root.empty() || info.git_dir.empty()) return std::nullopt;
		repos.push_back(std::move(info));
	}
	return repos;
}

std::vector<IndexedRoot> load_all_indexes(const fs::path& config_dir) {
	std::vector<IndexedRoot> out;
	std::error_code error;
	for (fs::directory_iterator it(config_dir / "repo-index", error), end; !error && it != end; it.increment(error)) {
		if (it->path().extension() != ".json") continue;
		std::string text;
		if (!files::read(it->path(), text)) continue;
		const auto json = Json::parse(text);
		if (!json || !(*json)["root"].is_string()) continue;
		const fs::path root((*json)["root"].as_string());
		// the file of this root (another one with the same root: not ours)
		if (root.empty() || index_file(config_dir, root).filename() != it->path().filename()) continue;
		if (auto repos = load_index(config_dir, root)) out.push_back({ root, std::move(*repos) });
	}
	std::sort(out.begin(), out.end(), [](const IndexedRoot& a, const IndexedRoot& b) { return a.root < b.root; });
	return out;
}

bool save_index(const fs::path& config_dir, const fs::path& root, const std::vector<RepoInfo>& repos) {
	Json list = Json::array();
	for (const RepoInfo& r : repos) {
		list.push(Json::object({ { "root", key_of(r.root) },
			{ "git_dir", key_of(r.git_dir) },
			{ "common_dir", key_of(r.common_dir) },
			{ "worktree", r.worktree } }));
	}
	Json doc = Json::object({ { "root", key_of(root) }, { "repos", std::move(list) } });
	const fs::path file = index_file(config_dir, root);
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	// written aside, then moved over: a reader never sees half of it
	const fs::path tmp = file.string() + ".tmp";
	if (!files::write(tmp, doc.dump() + "\n")) return false;
	fs::rename(tmp, file, error);
	return !error;
}

// ---------------------------------------------------------------------------
//  The gate
// ---------------------------------------------------------------------------

uint64_t stamp(const RepoInfo& repo) {
	const Sig gd = sig_of(repo.git_dir);
	if (!gd.exists) return 0;
	uint64_t h = mix(kFnvOffset, gd); // files created / renamed in it: index.lock -> index, MERGE_HEAD...
	h = mix(h, sig_of(repo.git_dir / "index"));
	h = mix(h, sig_of(repo.git_dir / "HEAD"));
	h = mix(h, sig_of(repo.common_dir / "packed-refs"));
	h = mix(h, sig_of(repo.common_dir / "config")); // the upstream, ignore rules, extensions
	const std::string branch = gitfiles::branch(repo);
	if (!branch.empty()) {
		h = mix(h, sig_of(repo.common_dir / "refs" / "heads" / fs::path(branch)));
		// the upstream's ref under any remote ("origin/<branch>"): a fetch moves ahead / behind
		list_dir(repo.common_dir / "refs" / "remotes", [&](const std::string& remote, const Sig& s) {
			if (s.dir) h = mix(fnv(remote, h), sig_of(repo.common_dir / "refs" / "remotes" / remote / fs::path(branch)));
		});
	}
	h = mix(h, sig_of(repo.common_dir / "info" / "exclude"));
	// the work tree's top level, its entries (order free: the sum of each one's hash). Not the
	// folder's own time: node_modules / target appearing in it is no change of status.
	if (!sig_of(repo.root).exists) return 0;
	uint64_t entries = 0;
	list_dir(repo.root, [&](const std::string& name, const Sig& s) {
		if (name == ".git" || (s.dir && skipped_dir(name))) return;
		entries += mix(fnv(name), s);
	});
	return fnv(&entries, sizeof entries, h) | 1; // never 0 (0: gone)
}

// ---------------------------------------------------------------------------
//  One status
// ---------------------------------------------------------------------------

void sort_entries(gitmodel::RepoStatus& status) {
	using gitmodel::EntryKind;
	auto rank = [](const gitmodel::StatusEntry& e) { return e.kind == EntryKind::Untracked ? 1 : e.kind == EntryKind::Ignored ? 2 : 0; };
	std::stable_sort(status.entries.begin(), status.entries.end(), [&](const gitmodel::StatusEntry& a, const gitmodel::StatusEntry& b) {
		const int ra = rank(a), rb = rank(b);
		if (ra != rb) return ra < rb;
		return a.path < b.path;
	});
}

bool same_status(const gitmodel::RepoStatus& a, const gitmodel::RepoStatus& b) {
	if (a.branch != b.branch || a.upstream != b.upstream || a.ahead != b.ahead || a.behind != b.behind) return false;
	if (a.entries.size() != b.entries.size()) return false;
	for (size_t i = 0; i < a.entries.size(); ++i) {
		const auto &x = a.entries[i], &y = b.entries[i];
		if (x.path != y.path || x.orig_path != y.orig_path || x.kind != y.kind || x.index != y.index || x.worktree != y.worktree) return false;
	}
	return true;
}

uint64_t processes_started() { return g_processes.load(); }

std::optional<StatusResult> status_libgit2(const fs::path& root, bool recurse_untracked, std::string* why) {
	init_libgit2();
	auto fail = [&](std::string reason) -> std::optional<StatusResult> {
		if (why) *why = std::move(reason);
		return std::nullopt;
	};
	// never a remote URI: libgit2 would look for it on this disk (status_cli runs git there)
	if (gitfiles::detail::is_remote(root)) return fail("a remote repository");
	Repo repo;
	if (git_repository_open_ext(repo.out(), files::generic(root).c_str(), GIT_REPOSITORY_OPEN_NO_SEARCH, nullptr) != 0)
		return fail(last_error("open"));
	if (git_repository_is_bare(repo.get())) return fail("a bare repository");
	{
		// what libgit2 does not read as git does: git itself answers
		Config cfg;
		if (git_repository_config_snapshot(cfg.out(), repo.get()) != 0) return fail(last_error("config"));
		if (config_true(cfg.get(), "core.sparseCheckout")) return fail("sparse checkout");
		if (config_true(cfg.get(), "core.splitIndex")) return fail("split index");
		if (config_true(cfg.get(), "index.sparse")) return fail("sparse index");
		const char* monitor = nullptr;
		if (git_config_get_string(&monitor, cfg.get(), "core.fsmonitor") == 0 && monitor && *monitor) {
			int on = 0;
			if (git_config_parse_bool(&on, monitor) != 0 || on) return fail("fsmonitor");
		}
		if (git_config_get_string(&monitor, cfg.get(), "extensions.partialClone") == 0) return fail("partial clone");
	}
	StatusResult out;
	out.backend = Backend::Libgit2;
	gitmodel::RepoStatus& st = out.status;

	// the branch, HEAD, the upstream and how far apart they are
	Ref head;
	const int head_error = git_repository_head(head.out(), repo.get());
	if (head_error == GIT_EUNBORNBRANCH || head_error == GIT_ENOTFOUND) {
		Ref sym;
		if (git_reference_lookup(sym.out(), repo.get(), "HEAD") == 0 && git_reference_type(sym.get()) == GIT_REFERENCE_SYMBOLIC) {
			std::string target = git_reference_symbolic_target(sym.get());
			st.branch = target.rfind("refs/heads/", 0) == 0 ? target.substr(11) : target;
		}
	} else if (head_error != 0) {
		return fail(last_error("HEAD"));
	} else {
		if (const git_oid* oid = git_reference_target(head.get())) out.head = oid_hex(oid);
		if (git_repository_head_detached(repo.get()) == 1) {
			st.branch = "(detached)";
		} else {
			st.branch = git_reference_shorthand(head.get());
			git_buf upstream = GIT_BUF_INIT;
			if (git_branch_upstream_name(&upstream, repo.get(), git_reference_name(head.get())) == 0) {
				const std::string name(upstream.ptr, upstream.size);
				if (name.rfind("refs/remotes/", 0) == 0) st.upstream = name.substr(13);
				else if (name.rfind("refs/heads/", 0) == 0) st.upstream = name.substr(11);
				else st.upstream = name;
				git_oid theirs;
				const git_oid* ours = git_reference_target(head.get());
				if (ours && git_reference_name_to_id(&theirs, repo.get(), name.c_str()) == 0) {
					size_t ahead = 0, behind = 0;
					if (git_graph_ahead_behind(&ahead, &behind, repo.get(), ours, &theirs) == 0) {
						st.ahead = static_cast<int>(ahead);
						st.behind = static_cast<int>(behind);
					}
				}
			}
			git_buf_dispose(&upstream);
		}
	}

	// the changed files
	git_status_options opts = GIT_STATUS_OPTIONS_INIT;
	opts.show = GIT_STATUS_SHOW_INDEX_AND_WORKDIR;
	opts.flags = GIT_STATUS_OPT_INCLUDE_UNTRACKED | GIT_STATUS_OPT_RENAMES_HEAD_TO_INDEX | GIT_STATUS_OPT_SORT_CASE_SENSITIVELY;
	if (recurse_untracked) opts.flags |= GIT_STATUS_OPT_RECURSE_UNTRACKED_DIRS;
	StatusList list;
	if (git_status_list_new(list.out(), repo.get(), &opts) != 0) return fail(last_error("status"));
	Index index;
	bool index_read = false;
	const size_t count = git_status_list_entrycount(list.get());
	st.entries.reserve(count);
	for (size_t i = 0; i < count; ++i) {
		const git_status_entry* s = git_status_byindex(list.get(), i);
		if (!s || s->status == GIT_STATUS_CURRENT || (s->status & GIT_STATUS_IGNORED)) continue;
		gitmodel::StatusEntry e;
		const git_diff_delta* hi = s->head_to_index;
		const git_diff_delta* iw = s->index_to_workdir;
		const char* path = hi && hi->new_file.path ? hi->new_file.path : iw && iw->new_file.path ? iw->new_file.path : iw ? iw->old_file.path : nullptr;
		if (!path) continue;
		e.path = path;
		if (s->status & GIT_STATUS_CONFLICTED) {
			if (!index_read) {
				index_read = true;
				git_repository_index(index.out(), repo.get());
			}
			e.kind = gitmodel::EntryKind::Unmerged;
			conflict_chars(index.get(), path, e.index, e.worktree);
		} else if (s->status == GIT_STATUS_WT_NEW) {
			e.kind = gitmodel::EntryKind::Untracked;
			e.index = e.worktree = '?';
			if (!e.path.empty() && e.path.back() == '/') e.path.pop_back(); // an untracked folder
		} else {
			e.index = index_char(s->status);
			e.worktree = worktree_char(s->status);
			if (e.index == '.' && e.worktree == '.') continue;
			if ((s->status & GIT_STATUS_INDEX_RENAMED) && hi && hi->old_file.path) {
				e.kind = gitmodel::EntryKind::Renamed;
				e.orig_path = hi->old_file.path;
			}
		}
		st.entries.push_back(std::move(e));
	}
	sort_entries(st);
	out.ok = true;
	return out;
}

StatusResult status_cli(const fs::path& root, bool recurse_untracked) {
	StatusResult out;
	out.backend = Backend::Cli;
	std::vector<std::string> argv = { "git", "--no-pager", "-c", "core.quotepath=off", "--no-optional-locks", "status", "--porcelain=v2", "--branch", "-z" };
	if (recurse_untracked) argv.push_back("--untracked-files=all");
	++g_processes;
	const ProcessResult r = Process::run(argv, root);
	if (!r.started) {
		out.error = "git is not installed or not in PATH";
		return out;
	}
	if (r.exit_code != 0) {
		out.error = trimmed(r.err.empty() ? r.out : r.err);
		return out;
	}
	out.status = gitmodel::parse_status_v2(r.out);
	sort_entries(out.status);
	// "# branch.oid <sha>" ("(initial)" before the first commit)
	if (const size_t at = r.out.find("# branch.oid "); at != std::string::npos) {
		const size_t end = r.out.find('\0', at);
		const std::string oid = r.out.substr(at + 13, end == std::string::npos ? std::string::npos : end - at - 13);
		if (oid != "(initial)") out.head = oid;
	}
	out.ok = true;
	return out;
}

StatusResult status_of(const fs::path& root, bool recurse_untracked, bool allow_libgit2) {
	std::string why;
	if (allow_libgit2) {
		if (auto r = status_libgit2(root, recurse_untracked, &why)) return std::move(*r);
	}
	StatusResult r = status_cli(root, recurse_untracked);
	if (!r.ok && !why.empty()) r.error = why + "; " + r.error;
	return r;
}

// ---------------------------------------------------------------------------
//  The engine
// ---------------------------------------------------------------------------

Engine::Engine() : Engine(Options{}) {}

Engine::Engine(Options options) : options_(options) {
	unsigned n = options_.workers;
	if (n == 0) n = std::clamp(std::thread::hardware_concurrency(), 1u, 8u);
	workers_.reserve(n);
	for (unsigned i = 0; i < n; ++i) workers_.emplace_back([this](std::stop_token stop) { work(stop); });
}

Engine::~Engine() {
	for (auto& w : workers_) w.request_stop();
	wake_.notify_all();
	workers_.clear(); // joins
}

void Engine::set_listener(Listener listener) {
	std::lock_guard lock(listener_mutex_);
	listener_ = std::move(listener);
}

void Engine::set_repos(const std::vector<RepoInfo>& repos) {
	std::lock_guard lock(mutex_);
	std::unordered_map<std::string, Entry> next;
	// the expanded (focused) repository stays known, in the list or not
	for (auto& [key, e] : entries_) {
		if (e.expanded) next.emplace(key, std::move(e));
	}
	for (const RepoInfo& r : repos) {
		const std::string key = key_of(r.root);
		if (next.count(key)) continue;
		auto it = entries_.find(key);
		if (it != entries_.end()) {
			it->second.repo = r;
			next.emplace(key, std::move(it->second));
		} else {
			Entry e;
			e.repo = r;
			next.emplace(key, std::move(e));
		}
	}
	entries_ = std::move(next);
}

void Engine::add_repo(const RepoInfo& repo) {
	std::lock_guard lock(mutex_);
	Entry& e = entries_[key_of(repo.root)];
	e.repo = repo;
}

std::vector<RepoInfo> Engine::repos() const {
	std::lock_guard lock(mutex_);
	std::vector<RepoInfo> out;
	out.reserve(entries_.size());
	for (const auto& [key, e] : entries_) out.push_back(e.repo);
	std::sort(out.begin(), out.end(), [](const RepoInfo& a, const RepoInfo& b) { return key_of(a.root) < key_of(b.root); });
	return out;
}

void Engine::set_expanded(const fs::path& root, bool expanded) {
	std::lock_guard lock(mutex_);
	if (auto it = entries_.find(key_of(root)); it != entries_.end()) it->second.expanded = expanded;
}

void Engine::enqueue(Task task, Priority priority) {
	std::shared_ptr<Sweep> counted; // a sweep's share, given back once the lock is released
	{
		std::lock_guard lock(mutex_);
		if (queued_.count(task.key)) {
			// waiting already: a forced or high request upgrades it
			auto upgrade = [&](std::deque<Task>& q) {
				for (auto it = q.begin(); it != q.end(); ++it) {
					if (it->key != task.key) continue;
					it->force = it->force || task.force;
					if (priority == Priority::High && &q == &low_) {
						Task moved = std::move(*it);
						q.erase(it);
						high_.push_back(std::move(moved));
					}
					return true;
				}
				return false;
			};
			if (!upgrade(high_)) upgrade(low_);
			// the one waiting stands for the sweep's request (its change is published all the same)
			counted = std::move(task.sweep);
		} else {
			queued_.insert(task.key);
			(priority == Priority::High ? high_ : low_).push_back(std::move(task));
		}
	}
	if (counted) finish_sweep(counted, false);
	else wake_.notify_one();
}

void Engine::request(const fs::path& root, Priority priority, bool force) {
	Task t;
	t.key = key_of(root);
	t.force = force;
	enqueue(std::move(t), priority);
}

void Engine::sweep(std::chrono::milliseconds max_age, std::function<void(bool)> done) {
	std::vector<std::string> keys;
	{
		std::lock_guard lock(mutex_);
		for (const auto& [key, e] : entries_) keys.push_back(key);
	}
	auto s = std::make_shared<Sweep>();
	s->done = std::move(done);
	s->left = static_cast<int>(keys.size()) + 1; // +1: held until every task is queued
	for (std::string& key : keys) {
		Task t;
		t.key = std::move(key);
		t.max_age = max_age;
		t.sweep = s;
		enqueue(std::move(t), Priority::Low);
	}
	finish_sweep(s, false);
}

void Engine::finish_sweep(const std::shared_ptr<Sweep>& sweep, bool changed) {
	if (!sweep) return;
	if (changed) sweep->changed = true;
	if (sweep->left.fetch_sub(1) == 1 && sweep->done) sweep->done(sweep->changed.load());
}

void Engine::work(std::stop_token stop) {
	while (!stop.stop_requested()) {
		Task task;
		{
			std::unique_lock lock(mutex_);
			wake_.wait(lock, stop, [&] { return !high_.empty() || !low_.empty(); });
			if (stop.stop_requested()) return;
			std::deque<Task>& q = !high_.empty() ? high_ : low_;
			task = std::move(q.front());
			q.pop_front();
			queued_.erase(task.key);
			running_.insert(task.key);
			++busy_;
		}
		const bool changed = run(task.key, task.force, task.max_age, nullptr);
		finish_sweep(task.sweep, changed);
		{
			std::lock_guard lock(mutex_);
			running_.erase(task.key);
			--busy_;
		}
		idle_cv_.notify_all();
	}
}

bool Engine::run(const std::string& key, bool force, std::chrono::milliseconds max_age, SnapshotPtr* out) {
	RepoInfo repo;
	SnapshotPtr previous;
	bool expanded = false;
	uint64_t seq = 0;
	{
		std::lock_guard lock(mutex_);
		auto it = entries_.find(key);
		if (it == entries_.end()) return false;
		repo = it->second.repo;
		previous = it->second.snap;
		expanded = it->second.expanded;
		seq = ++it->second.seq;
	}
	// the gate: taken before the status, so a change made while it is computed shows next time
	const uint64_t now_stamp = stamp(repo);
	const auto now = std::chrono::steady_clock::now();
	if (!force && previous && previous->stamp == now_stamp && now_stamp != 0 && previous->expanded == expanded &&
		(max_age.count() <= 0 || now - previous->when < max_age)) {
		++gate_hits_;
		if (out) *out = previous;
		return false;
	}
	auto snap = std::make_shared<Snapshot>();
	snap->repo = repo;
	snap->expanded = expanded;
	snap->stamp = now_stamp;
	snap->when = now;
	if (now_stamp == 0) {
		snap->error = "the repository is gone";
	} else {
		StatusResult r = status_of(repo.root, expanded, options_.allow_libgit2);
		++computed_;
		(r.backend == Backend::Libgit2 ? libgit2_ : cli_)++;
		snap->ok = r.ok;
		snap->status = std::move(r.status);
		snap->head = std::move(r.head);
		snap->backend = r.backend;
		snap->error = std::move(r.error);
	}
	const bool changed = !previous || previous->ok != snap->ok || previous->head != snap->head || previous->error != snap->error ||
		!same_status(previous->status, snap->status);
	snap->version = previous ? previous->version + (changed ? 1 : 0) : 1;
	SnapshotPtr stored = snap;
	{
		std::lock_guard lock(mutex_);
		auto it = entries_.find(key);
		if (it == entries_.end()) return false; // forgotten meanwhile
		// a newer computation started after this one: its result wins
		if (it->second.snap && it->second.seq > seq && it->second.snap->when > now) {
			if (out) *out = it->second.snap;
			return false;
		}
		it->second.snap = stored;
	}
	if (out) *out = stored;
	if (changed) {
		++published_;
		std::lock_guard lock(listener_mutex_);
		if (listener_) listener_({ stored });
	}
	return changed;
}

SnapshotPtr Engine::refresh_now(const RepoInfo& repo, bool force) {
	const std::string key = key_of(repo.root);
	{
		std::lock_guard lock(mutex_);
		if (!entries_.count(key)) entries_[key].repo = repo;
	}
	SnapshotPtr out;
	run(key, force, std::chrono::milliseconds(0), &out);
	return out;
}

SnapshotPtr Engine::get(const fs::path& root) const {
	std::lock_guard lock(mutex_);
	const auto it = entries_.find(key_of(root));
	return it == entries_.end() ? nullptr : it->second.snap;
}

std::vector<SnapshotPtr> Engine::snapshots() const {
	std::lock_guard lock(mutex_);
	std::vector<SnapshotPtr> out;
	for (const auto& [key, e] : entries_) {
		if (e.snap) out.push_back(e.snap);
	}
	return out;
}

Engine::Stats Engine::stats() const {
	Stats s;
	s.computed = computed_;
	s.gate_hits = gate_hits_;
	s.libgit2 = libgit2_;
	s.cli = cli_;
	s.published = published_;
	return s;
}

bool Engine::idle() const {
	std::lock_guard lock(mutex_);
	return high_.empty() && low_.empty() && busy_ == 0;
}

void Engine::wait_idle() const {
	std::unique_lock lock(mutex_);
	idle_cv_.wait(lock, [&] { return high_.empty() && low_.empty() && busy_ == 0; });
}

std::optional<HeadInfo> head_info(Engine* engine, const fs::path& root) {
	if (!engine) return std::nullopt;
	const auto repo = gitfiles::repo_at(root);
	if (!repo) return std::nullopt;
	const SnapshotPtr snap = engine->refresh_now(*repo, true);
	if (!snap || !snap->ok) return std::nullopt;
	HeadInfo info;
	info.branch = snap->status.branch == "(detached)" ? std::string("HEAD") : snap->status.branch;
	info.head = snap->head.substr(0, 7);
	info.conflicts = snap->status.count_conflicts();
	info.worktree = repo->worktree;
	info.repo_name = (repo->worktree ? repo->common_dir.parent_path() : repo->root).filename().string();
	return info;
}

} // namespace ed::gitstatus
