#include "workspace/search_scope.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "core/path_key.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <functional>

namespace ed::scope {

std::string normalize(std::string_view path) {
	std::string p(path);
	std::replace(p.begin(), p.end(), '\\', '/');
	while (p.starts_with("./")) p.erase(0, 2);
	if (p == ".") p.clear();
	while (!p.empty() && p.back() == '/') p.pop_back();
	// "a//b" -> "a/b"
	for (size_t i; (i = p.find("//")) != std::string::npos;) p.erase(i, 1);
	return p;
}

bool is_under(std::string_view path, std::string_view dir) {
	if (dir.empty()) return true;
	if (path.size() < dir.size()) return false;
	// case as the file system has it (core/path_key): "C:/Dev/x" is under "c:/dev" (a Windows path,
	// every path on Windows and macOS); a POSIX path on Linux compares exactly
	if (pathkey::compare_normal(path.substr(0, dir.size()), dir) != 0) return false;
	return path.size() == dir.size() || path[dir.size()] == '/' || dir.back() == '/';
}

std::string fold(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (size_t i = 0; i < text.size(); ++i) {
		const auto c = static_cast<unsigned char>(text[i]);
		// U+00C0..U+00FF (Latin-1 letters with accents): C3 80..C3 BF
		if (c == 0xC3 && i + 1 < text.size()) {
			const auto d = static_cast<unsigned char>(text[i + 1]);
			static constexpr const char* kBase = // 0x80..0xBF
				"aaaaaaaceeeeiiii" "dnooooo*ouuuuyts"  // C0..DF (upper case)
				"aaaaaaaceeeeiiii" "dnooooo/ouuuuyty"; // E0..FF
			if (d >= 0x80 && d <= 0xBF) {
				const char base = kBase[d - 0x80];
				if (base != '*' && base != '/') {
					out += base;
					++i;
					continue;
				}
			}
		}
		out += static_cast<char>(c < 0x80 ? std::tolower(c) : c);
	}
	return out;
}

namespace {

bool glob_folded(std::string_view p, std::string_view t) {
	// iterative, with one backtrack point per '*'
	size_t pi = 0, ti = 0, star = std::string_view::npos, mark = 0;
	while (ti < t.size()) {
		if (pi < p.size() && (p[pi] == '?' || p[pi] == t[ti])) {
			++pi;
			++ti;
		} else if (pi < p.size() && p[pi] == '*') {
			while (pi < p.size() && p[pi] == '*') ++pi; // "**" as "*"
			star = pi;
			mark = ti;
		} else if (star != std::string_view::npos) {
			pi = star;
			ti = ++mark;
		} else {
			return false;
		}
	}
	while (pi < p.size() && p[pi] == '*') ++pi;
	return pi == p.size();
}

std::string leaf(std::string_view path) {
	const size_t slash = path.rfind('/');
	return std::string(slash == std::string_view::npos ? path : path.substr(slash + 1));
}

std::vector<std::string> outermost(std::vector<std::string> list) {
	std::sort(list.begin(), list.end());
	list.erase(std::unique(list.begin(), list.end()), list.end());
	std::vector<std::string> out;
	for (std::string& p : list) {
		// sorted: an ancestor comes before what is inside it
		if (std::any_of(out.begin(), out.end(), [&](const std::string& o) { return is_under(p, o); })) continue;
		out.push_back(std::move(p));
	}
	return out;
}

} // namespace

bool glob_match(std::string_view pattern, std::string_view text) { return glob_folded(fold(pattern), fold(text)); }

void SearchScope::set_rules(std::vector<Rule> rules) {
	rules_.clear();
	for (Rule& r : rules) {
		r.path = normalize(r.path);
		std::erase_if(rules_, [&](const Rule& o) { return o.path == r.path; });
		rules_.push_back(std::move(r));
	}
}

const Rule* SearchScope::nearest(std::string_view path) const {
	const Rule* best = nullptr;
	for (const Rule& r : rules_) {
		if (is_under(path, r.path) && (!best || r.path.size() > best->path.size())) best = &r;
	}
	return best;
}

bool SearchScope::in_scope(std::string_view path) const {
	if (rules_.empty()) return true;
	const Rule* r = nearest(path);
	return !r || r->include;
}

bool SearchScope::has_included_below(std::string_view dir) const {
	return std::any_of(rules_.begin(), rules_.end(), [&](const Rule& r) { return r.include && r.path != dir && is_under(r.path, dir); });
}

bool SearchScope::has_excluded_below(std::string_view dir) const {
	return std::any_of(rules_.begin(), rules_.end(), [&](const Rule& r) { return !r.include && r.path != dir && is_under(r.path, dir); });
}

bool SearchScope::walk(std::string_view dir) const { return rules_.empty() || in_scope(dir) || has_included_below(dir); }

State SearchScope::state(std::string_view dir) const {
	if (rules_.empty()) return State::In;
	if (in_scope(dir)) return has_excluded_below(dir) ? State::Partial : State::In;
	return has_included_below(dir) ? State::Partial : State::Out;
}

bool SearchScope::only_mode() const {
	return std::any_of(rules_.begin(), rules_.end(), [](const Rule& r) { return r.path.empty() && !r.include; });
}

void SearchScope::drop_at_or_below(std::string_view path) {
	std::erase_if(rules_, [&](const Rule& r) { return is_under(r.path, path); });
}

void SearchScope::include(const std::vector<std::string>& paths) {
	for (const std::string& raw : paths) {
		const std::string p = normalize(raw);
		drop_at_or_below(p);
		if (!in_scope(p)) rules_.push_back({ p, true });
	}
	// "only" with nothing left included: everything again
	if (rules_.size() == 1 && rules_[0].path.empty() && rules_[0].include) rules_.clear();
}

void SearchScope::exclude(const std::vector<std::string>& paths) {
	for (const std::string& raw : paths) {
		const std::string p = normalize(raw);
		drop_at_or_below(p);
		if (in_scope(p)) rules_.push_back({ p, false });
	}
}

void SearchScope::only(const std::vector<std::string>& paths) {
	std::vector<std::string> list;
	for (const std::string& p : paths) list.push_back(normalize(p));
	list = outermost(std::move(list));
	rules_.clear();
	if (list.empty() || std::find(list.begin(), list.end(), std::string()) != list.end()) return; // "only everything"
	rules_.push_back({ "", false });
	for (std::string& p : list) rules_.push_back({ std::move(p), true });
}

void SearchScope::toggle(const std::vector<std::string>& paths) {
	const bool all_in = std::all_of(paths.begin(), paths.end(), [&](const std::string& p) { return state(normalize(p)) == State::In; });
	if (all_in) exclude(paths);
	else include(paths);
}

std::string SearchScope::chip_text() const {
	if (rules_.empty()) return {};
	size_t in = 0, out = 0;
	for (const Rule& r : rules_) {
		if (r.path.empty()) continue;
		(r.include ? in : out) += 1;
	}
	auto folders = [](size_t n) { return std::format("{} folder{}", n, n == 1 ? "" : "s"); };
	if (only_mode()) return out > 0 ? std::format("Scope: {} ({} excluded inside)", folders(in), out) : "Scope: " + folders(in);
	if (in > 0) return std::format("Scope: {} excluded, {} back in", folders(out), in);
	return std::format("Scope: {} excluded", folders(out));
}

size_t SearchScope::count_in(const std::vector<std::string>& folders) const {
	return static_cast<size_t>(std::count_if(folders.begin(), folders.end(), [&](const std::string& f) { return state(f) != State::Out; }));
}

std::string SearchScope::to_json() const {
	Json rules = Json::array();
	for (const Rule& r : rules_) rules.push(Json::object({ { "path", r.path }, { "include", r.include } }));
	return Json::object({ { "version", 1 }, { "rules", std::move(rules) } }).dump() + "\n";
}

std::optional<SearchScope> SearchScope::from_json(std::string_view text) {
	const auto v = Json::parse(text);
	if (!v || !v->is_object() || !(*v)["rules"].is_array()) return std::nullopt;
	std::vector<Rule> rules;
	for (const Json& r : (*v)["rules"].items()) {
		if (!r.is_object() || !r["path"].is_string()) continue;
		rules.push_back({ r["path"].as_string(), r["include"].as_bool(true) });
	}
	SearchScope s;
	s.set_rules(std::move(rules));
	return s;
}

std::vector<std::string> match_folders(const std::vector<std::string>& folders, std::string_view raw) {
	const std::string pattern = normalize(raw);
	if (pattern.empty()) return {};
	// an exact path wins
	if (std::find(folders.begin(), folders.end(), pattern) != folders.end()) return { pattern };
	const bool by_path = pattern.find('/') != std::string::npos;
	const bool glob = pattern.find_first_of("*?") != std::string::npos;
	const std::string needle = fold(pattern);
	std::vector<std::string> hits;
	for (const std::string& f : folders) {
		const std::string subject = fold(by_path ? std::string_view(f) : std::string_view(leaf(f)));
		const bool hit = glob ? glob_folded(needle, subject) : subject.find(needle) != std::string::npos;
		if (hit) hits.push_back(f);
	}
	return outermost(std::move(hits));
}

fs::path legacy_file_for(const fs::path& config_dir, const std::string& workspace_key) {
	return config_dir / "scope" / std::format("{:016x}.json", std::hash<std::string>{}(workspace_key));
}

fs::path file_for(const fs::path& config_dir, const std::string& workspace_key) {
	const fs::path file = config_dir / "scope" / (pathkey::stable_name(workspace_key) + ".json");
	files::adopt_legacy(file, legacy_file_for(config_dir, workspace_key)); // named by std::hash before: renamed once
	return file;
}

bool save(const fs::path& file, const SearchScope& scope) {
	std::error_code error;
	if (!scope.active()) {
		fs::remove(file, error); // everything searched: nothing kept
		return true;
	}
	fs::create_directories(file.parent_path(), error);
	return files::write(file, scope.to_json());
}

SearchScope load(const fs::path& file) {
	std::string text;
	if (!files::read(file, text)) return {};
	return SearchScope::from_json(text).value_or(SearchScope{});
}

std::string workspace_key(std::string_view id) { return "odin-workspace:" + std::string(id); }

SearchScope load_workspace(const fs::path& config_dir, std::string_view id, const std::string& legacy_key) {
	if (id.empty()) return legacy_key.empty() ? SearchScope{} : load(file_for(config_dir, legacy_key));
	const fs::path own = file_for(config_dir, workspace_key(id));
	std::error_code error;
	if (fs::exists(own, error)) return load(own);
	// the first time: the scope its folder had (kept by folder before)
	SearchScope s = legacy_key.empty() ? SearchScope{} : load(file_for(config_dir, legacy_key));
	save_workspace(config_dir, id, s);
	return s;
}

bool save_workspace(const fs::path& config_dir, std::string_view id, const SearchScope& scope) {
	if (id.empty()) return false;
	const fs::path file = file_for(config_dir, workspace_key(id));
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	return files::write(file, scope.to_json()); // also when everything is searched: the id has its own now
}

void forget_workspace(const fs::path& config_dir, std::string_view id) {
	if (id.empty()) return;
	std::error_code error;
	fs::remove(file_for(config_dir, workspace_key(id)), error);
}

std::string place_owner(std::string_view id) { return "workspace-id:" + std::string(id); }

bool migrate_place(Json& all, const std::string& owner, const std::string& legacy) {
	if (!all.is_object() || owner.empty() || all.has(owner) || legacy.empty() || !all.has(legacy)) return false;
	all.set(owner, all[legacy]);
	return true;
}

std::vector<std::string> selection_targets(std::vector<std::string> folders) {
	for (std::string& f : folders) f = normalize(f);
	return outermost(std::move(folders));
}

} // namespace ed::scope
