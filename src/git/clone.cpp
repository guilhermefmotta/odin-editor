#include "git/clone.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <map>

namespace ed::clone {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

bool contains(std::string_view haystack, std::string_view needle) { return haystack.find(needle) != std::string_view::npos; }

std::vector<std::string> split(std::string_view s, char sep) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= s.size()) {
		const size_t end = std::min(s.find(sep, start), s.size());
		if (end > start) out.emplace_back(s.substr(start, end - start));
		start = end + 1;
	}
	return out;
}

std::string join(const std::vector<std::string>& parts, size_t count, char sep) {
	std::string out;
	for (size_t i = 0; i < count && i < parts.size(); ++i) {
		if (i) out += sep;
		out += parts[i];
	}
	return out;
}

std::string strip_git(std::string s) {
	while (!s.empty() && s.back() == '/') s.pop_back();
	if (s.size() > 4 && s.ends_with(".git")) s.resize(s.size() - 4);
	return s;
}

std::string last_segment(std::string_view path) {
	std::string p(path);
	std::replace(p.begin(), p.end(), '\\', '/');
	while (!p.empty() && p.back() == '/') p.pop_back();
	const size_t slash = p.rfind('/');
	return strip_git(slash == std::string::npos ? p : p.substr(slash + 1));
}

bool host_like(std::string_view h) {
	if (h.empty() || h.find('.') == std::string_view::npos) return false;
	return std::all_of(h.begin(), h.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == ':'; });
}

std::string percent_encode(std::string_view s) {
	std::string out;
	for (unsigned char c : s) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += static_cast<char>(c);
		else out += std::format("%{:02X}", c);
	}
	return out;
}

} // namespace

// ---- URLs ----------------------------------------------------------------------------------------

Url parse_url(std::string_view text, const std::vector<std::string>& gitlab_hosts, const std::vector<std::string>& github_hosts) {
	Url u;
	std::string_view t = trim(text);
	// "git clone <url> [dir]" pasted whole
	if (t.starts_with("git clone ")) {
		t = trim(t.substr(10));
		while (t.starts_with("-")) { // options before the URL ("--depth 1" takes a value)
			const size_t sp = t.find(' ');
			if (sp == std::string_view::npos) return u;
			const std::string_view opt = t.substr(0, sp);
			t = trim(t.substr(sp));
			if ((opt == "--depth" || opt == "-b" || opt == "--branch" || opt == "-o" || opt == "--origin") && !t.empty()) {
				const size_t sp2 = t.find(' ');
				t = sp2 == std::string_view::npos ? std::string_view() : trim(t.substr(sp2));
			}
		}
		if (const size_t sp = t.find(' '); sp != std::string_view::npos) t = t.substr(0, sp);
	}
	if (t.empty() || std::any_of(t.begin(), t.end(), [](char c) { return c == '\n' || c == '\r' || c == ' ' || c == '\t'; })) return u;
	const std::string s(t);
	// a local repository: file://, an absolute path (POSIX, Windows)
	if (s.starts_with("file://")) {
		u.kind = Url::Kind::File;
		u.url = s;
		u.name = last_segment(s.substr(7));
		return u.name.empty() ? Url{} : u;
	}
	const bool windows_abs = s.size() > 2 && std::isalpha(static_cast<unsigned char>(s[0])) && s[1] == ':' && (s[2] == '\\' || s[2] == '/');
	if (s.front() == '/' || s.starts_with("~/") || windows_abs) {
		u.kind = Url::Kind::File;
		u.url = s;
		u.name = last_segment(s);
		return u.name.empty() ? Url{} : u;
	}
	std::string scheme, rest;
	if (const size_t p = s.find("://"); p != std::string::npos) {
		scheme = lower(s.substr(0, p));
		rest = s.substr(p + 3);
		if (scheme == "https" || scheme == "http") u.kind = Url::Kind::Https;
		else if (scheme == "ssh" || scheme == "git+ssh" || scheme == "ssh+git") u.kind = Url::Kind::Ssh;
		else if (scheme == "git") u.kind = Url::Kind::Git;
		else return u;
	} else if (const size_t colon = s.find(':'); colon != std::string::npos && colon > 0 && s.find('/') > colon) {
		// scp style: git@host:group/repo.git
		u.kind = Url::Kind::Ssh;
		const std::string authority = s.substr(0, colon);
		const std::string host = authority.substr(authority.rfind('@') == std::string::npos ? 0 : authority.rfind('@') + 1);
		const std::string path = strip_git(s.substr(colon + 1));
		if (host.empty() || path.empty() || path.find_first_not_of('/') == std::string::npos) return Url{};
		u.url = s;
		u.host = lower(host);
		u.path = path;
		while (!u.path.empty() && u.path.front() == '/') u.path.erase(0, 1);
		u.name = last_segment(u.path);
		u.forge = ci::parse_remote(s, gitlab_hosts, github_hosts).forge;
		return u.name.empty() ? Url{} : u;
	} else {
		// "github.com/acme/app": a host and a path, taken as https
		const size_t slash = s.find('/');
		if (slash == std::string::npos || !host_like(s.substr(0, slash))) return u;
		u.kind = Url::Kind::Https;
		scheme = "https";
		rest = s;
	}
	// authority / path
	const size_t slash = rest.find('/');
	const std::string authority = rest.substr(0, slash);
	std::string host = authority.substr(authority.rfind('@') == std::string::npos ? 0 : authority.rfind('@') + 1);
	std::string port;
	if (const size_t c = host.find(':'); c != std::string::npos) {
		port = host.substr(c);
		host.resize(c);
	}
	std::string path = slash == std::string::npos ? std::string() : rest.substr(slash + 1);
	if (const size_t q = path.find_first_of("?#"); q != std::string::npos) path.resize(q);
	if (host.empty()) return Url{};
	u.host = lower(host);
	std::vector<std::string> parts = split(path, '/');
	bool rebuilt = scheme == "https" && s.find("://") == std::string::npos; // "github.com/acme/app"
	if (u.kind == Url::Kind::Https) {
		ci::Forge forge = ci::parse_remote("https://" + u.host + "/x/y", gitlab_hosts, github_hosts).forge;
		// a GitLab page: "group/app/-/tree/dev", "group/app/-/merge_requests/3"
		if (const auto dash = std::find(parts.begin(), parts.end(), "-"); dash != parts.end()) {
			const size_t at = static_cast<size_t>(dash - parts.begin());
			if (at + 2 < parts.size() && parts[at + 1] == "tree") u.branch = join({ parts.begin() + static_cast<long>(at) + 2, parts.end() }, parts.size(), '/');
			parts.resize(at);
			rebuilt = true;
		} else if (forge == ci::Forge::GitHub && parts.size() > 2) {
			// a GitHub page: "acme/app/tree/dev", "acme/app/pull/3", "acme/app/blob/main/x"
			if (parts[2] == "tree" && parts.size() > 3) u.branch = join({ parts.begin() + 3, parts.end() }, parts.size(), '/');
			parts.resize(2);
			rebuilt = true;
		}
	}
	u.path = strip_git(join(parts, parts.size(), '/'));
	if (u.path.empty()) return Url{};
	u.name = last_segment(u.path);
	if (u.name.empty()) return Url{};
	u.url = rebuilt ? std::format("{}://{}{}/{}.git", scheme, authority.substr(0, authority.size() - host.size() - port.size()) + host, port, u.path)
					: s;
	u.forge = ci::parse_remote("https://" + u.host + "/" + u.path, gitlab_hosts, github_hosts).forge;
	return u;
}

bool looks_like_url(std::string_view text) {
	const std::string_view t = trim(text);
	if (t.empty() || t.size() > 400) return false;
	const Url u = parse_url(t);
	if (!u.ok() || u.kind == Url::Kind::File) return false;
	// a bare "host/path" needs two path segments (not every "a.b/c" is a repository)
	if (t.find("://") == std::string_view::npos && !contains(t, "@") && std::count(u.path.begin(), u.path.end(), '/') < 1) return false;
	return true;
}

std::string folder_name(std::string_view name) {
	std::string out;
	for (unsigned char c : name) {
		const bool keep = std::isalnum(c) || c == '.' || c == '_' || c == '-' || c >= 0x80;
		if (keep) out += static_cast<char>(c);
		else if (!out.empty() && out.back() != '-') out += '-';
	}
	while (!out.empty() && (out.front() == '-' || out.front() == '.')) out.erase(0, 1);
	while (!out.empty() && (out.back() == '-' || out.back() == '.')) out.pop_back();
	if (out.size() > 4 && lower(out).ends_with(".git")) out.resize(out.size() - 4);
	return out.empty() ? std::string("repo") : out;
}

// ---- progress ------------------------------------------------------------------------------------

namespace {

struct Phase {
	const char* name;
	double from, to;
};
// how much of the whole clone each phase is (by time, roughly)
constexpr Phase kPhases[] = {
	{ "Enumerating objects", 0.00, 0.02 },
	{ "Counting objects", 0.02, 0.05 },
	{ "Compressing objects", 0.05, 0.10 },
	{ "Receiving objects", 0.10, 0.80 },
	{ "Resolving deltas", 0.80, 0.95 },
	{ "Updating files", 0.95, 1.00 },
	{ "Checking out files", 0.95, 1.00 },
};

} // namespace

std::optional<Progress> parse_progress_line(std::string_view line) {
	std::string_view l = trim(line);
	if (l.starts_with("remote: ")) l = trim(l.substr(8));
	if (l.starts_with("Cloning into")) {
		Progress p;
		p.phase = "Cloning";
		p.line = std::string(l);
		return p;
	}
	const size_t colon = l.find(':');
	if (colon == std::string_view::npos) return std::nullopt;
	const std::string_view name = l.substr(0, colon);
	const Phase* phase = nullptr;
	for (const Phase& ph : kPhases) {
		if (name == ph.name) phase = &ph;
	}
	if (!phase) return std::nullopt;
	Progress p;
	p.phase = std::string(name);
	p.line = std::string(l);
	std::string_view rest = trim(l.substr(colon + 1));
	// "45% (450/1000), 1.20 MiB | 2.30 MiB/s" or "1234, done." (enumerating: a count only)
	if (const size_t pct = rest.find('%'); pct != std::string_view::npos && pct <= 3) {
		int v = 0;
		for (char c : rest.substr(0, pct)) {
			if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
			v = v * 10 + (c - '0');
		}
		p.percent = std::clamp(v, 0, 100);
		rest = trim(rest.substr(pct + 1));
	}
	std::string detail;
	if (rest.starts_with("(")) {
		const size_t close = rest.find(')');
		if (close != std::string_view::npos) {
			detail = std::string(rest.substr(1, close - 1));
			rest = trim(rest.substr(close + 1));
		}
	}
	if (rest.starts_with(",")) rest = trim(rest.substr(1));
	if (rest.ends_with(", done.")) rest.remove_suffix(7);
	else if (rest.ends_with("done.")) rest.remove_suffix(5);
	rest = trim(rest);
	if (rest.ends_with(",")) rest.remove_suffix(1);
	if (!rest.empty() && (p.percent >= 0 || detail.empty())) detail += (detail.empty() ? "" : ", ") + std::string(rest);
	p.detail = detail;
	const double within = p.percent >= 0 ? p.percent / 100.0 : 0.0;
	p.fraction = phase->from + (phase->to - phase->from) * within;
	return p;
}

bool ProgressParser::line(std::string_view text) {
	if (trim(text).empty()) return false;
	if (const auto p = parse_progress_line(text)) {
		const double keep = progress_.fraction;
		progress_ = *p;
		progress_.fraction = std::max(keep, p->fraction); // submodules start their phases again: never backwards
		return true;
	}
	return false;
}

bool ProgressParser::feed(std::string_view chunk) {
	bool changed = false;
	for (char c : chunk) {
		if (c == '\r' || c == '\n') {
			const bool progress = line(partial_);
			changed |= progress;
			// a complete line that is no progress: what git says (errors, hints, warnings)
			if (!progress && c == '\n' && !trim(partial_).empty()) {
				messages_ += partial_;
				messages_ += '\n';
				if (messages_.size() > 16384) messages_.erase(0, messages_.size() - 16384);
			}
			partial_.clear();
		} else {
			partial_ += c;
		}
	}
	return changed;
}

// ---- errors --------------------------------------------------------------------------------------

Failure classify(std::string_view err, int exit_code) {
	Failure f;
	if (exit_code == 0) return f;
	const std::string l = lower(err);
	// git's own words: the last "fatal:" / "error:" / "ERROR:" line
	std::string said;
	for (const std::string& line : split(err, '\n')) {
		const std::string t(trim(line));
		const std::string lt = lower(t);
		if (lt.starts_with("fatal:") || lt.starts_with("error:") || lt.starts_with("remote: error") || lt.starts_with("remote: fatal") || lt.starts_with("ssh:")
			|| lt.starts_with("git@") || contains(lt, "permission denied"))
			said = t;
	}
	if (said.empty()) {
		const std::vector<std::string> lines = split(err, '\n');
		for (auto it = lines.rbegin(); it != lines.rend(); ++it) {
			if (!trim(*it).empty()) {
				said = std::string(trim(*it));
				break;
			}
		}
	}
	auto with = [&](std::string message) { return said.empty() ? message : message + "\n" + said; };
	if (exit_code == -1 || exit_code == 127 || contains(l, "command not found") || contains(l, "is not recognized as an internal")) {
		f.kind = Error::NoGit;
		f.message = with("git could not be started: is it installed and on the PATH?");
	} else if (contains(l, "already exists and is not an empty directory")) {
		f.kind = Error::Exists;
		f.message = with("The destination folder already exists and is not empty: pick another folder name.");
	} else if (contains(l, "remote branch") && contains(l, "not found")) {
		f.kind = Error::Branch;
		f.message = with("That branch does not exist in the repository: leave the branch empty for the default one.");
	} else if (contains(l, "host key verification failed")) {
		f.kind = Error::Auth;
		f.message = with("The server's SSH host key is not known yet: connect once in a terminal (ssh -T git@host) to accept it, then clone again.");
	} else if (contains(l, "authentication failed") || contains(l, "permission denied (publickey") || contains(l, "could not read username")
		|| contains(l, "could not read password") || contains(l, "terminal prompts disabled") || contains(l, "error: 401") || contains(l, "error: 403")
		|| contains(l, "access denied") || contains(l, "not logged in") || contains(l, "auth login") || contains(l, "invalid username or password")
		|| contains(l, "permission denied")) {
		f.kind = Error::Auth;
		f.message = with("Authentication failed: the repository needs your credentials. Use the SSH URL with a key in your ssh-agent, a git credential "
						 "helper, or log in to the forge's CLI (gh auth login / glab auth login).");
	} else if (contains(l, "repository not found") || contains(l, "does not appear to be a git repository") || contains(l, "project not found")
		|| contains(l, "could not find repository") || contains(l, "could not resolve to a repository") || contains(l, "error: 404") || contains(l, "not found") || contains(l, "does not exist")) {
		f.kind = Error::NotFound;
		f.message = with("The repository was not found: check the URL (a private repository also answers \"not found\" without access).");
	} else if (contains(l, "could not resolve host") || contains(l, "connection timed out") || contains(l, "connection refused")
		|| contains(l, "network is unreachable") || contains(l, "failed to connect") || contains(l, "operation timed out")
		|| contains(l, "could not resolve hostname") || contains(l, "unable to access")) {
		f.kind = Error::Network;
		f.message = with("The server could not be reached: check the network (and a VPN for a company's forge).");
	} else {
		f.kind = Error::Other;
		f.message = said.empty() ? std::format("git clone failed (exit code {}).", exit_code) : said;
	}
	return f;
}

// ---- the user's repositories ---------------------------------------------------------------------

namespace {

std::string str(const Json& j, std::initializer_list<const char*> keys) {
	for (const char* k : keys) {
		if (const Json& v = j[k]; v.is_string() && !v.as_string().empty()) return v.as_string();
	}
	return {};
}

std::string owner_of(const std::string& full) {
	const size_t slash = full.rfind('/');
	return slash == std::string::npos ? std::string() : full.substr(0, slash);
}

std::string name_of(const std::string& full) {
	const size_t slash = full.rfind('/');
	return slash == std::string::npos ? full : full.substr(slash + 1);
}

} // namespace

std::vector<Repo> parse_github(std::string_view json, const std::string& host) {
	std::vector<Repo> out;
	const auto parsed = Json::parse(json);
	if (!parsed || !parsed->is_array()) return out;
	for (const Json& j : parsed->items()) {
		Repo r;
		r.forge = ci::Forge::GitHub;
		r.host = host.empty() ? std::string("github.com") : host;
		r.full = str(j, { "full_name", "nameWithOwner", "fullName" });
		if (r.full.empty()) {
			const std::string login = j["owner"]["login"].as_string(), name = j["name"].as_string();
			if (!login.empty() && !name.empty()) r.full = login + "/" + name;
		}
		if (r.full.empty()) continue;
		r.name = str(j, { "name" });
		if (r.name.empty()) r.name = name_of(r.full);
		r.owner = j["owner"]["login"].as_string();
		if (r.owner.empty()) r.owner = owner_of(r.full);
		r.description = j["description"].as_string();
		r.is_private = j["private"].as_bool(j["isPrivate"].as_bool(j["visibility"].as_string() == "private" || j["visibility"].as_string() == "PRIVATE"));
		r.fork = j["fork"].as_bool(j["isFork"].as_bool());
		r.archived = j["archived"].as_bool(j["isArchived"].as_bool());
		r.updated = str(j, { "pushed_at", "pushedAt", "updated_at", "updatedAt" });
		r.ssh_url = str(j, { "ssh_url", "sshUrl" });
		if (r.ssh_url.empty()) r.ssh_url = std::format("git@{}:{}.git", r.host, r.full);
		r.https_url = str(j, { "clone_url" });
		if (r.https_url.empty()) {
			const std::string web = str(j, { "html_url", "url" });
			r.https_url = (web.starts_with("https://") ? web : std::format("https://{}/{}", r.host, r.full)) + ".git";
		}
		r.default_branch = str(j, { "default_branch", "defaultBranch" });
		if (r.default_branch.empty()) r.default_branch = j["defaultBranchRef"]["name"].as_string();
		out.push_back(std::move(r));
	}
	return out;
}

std::vector<Repo> parse_gitlab(std::string_view json, const std::string& host) {
	std::vector<Repo> out;
	const auto parsed = Json::parse(json);
	if (!parsed || !parsed->is_array()) return out;
	for (const Json& j : parsed->items()) {
		Repo r;
		r.forge = ci::Forge::GitLab;
		r.host = host.empty() ? std::string("gitlab.com") : host;
		r.full = str(j, { "path_with_namespace" });
		if (r.full.empty()) continue;
		r.name = str(j, { "path" });
		if (r.name.empty()) r.name = name_of(r.full);
		r.owner = j["namespace"]["full_path"].as_string();
		if (r.owner.empty()) r.owner = owner_of(r.full);
		r.description = j["description"].as_string();
		const std::string visibility = j["visibility"].as_string();
		r.is_private = !visibility.empty() && visibility != "public";
		r.fork = j.has("forked_from_project");
		r.archived = j["archived"].as_bool();
		r.updated = str(j, { "last_activity_at", "updated_at", "created_at" });
		r.ssh_url = str(j, { "ssh_url_to_repo" });
		if (r.ssh_url.empty()) r.ssh_url = std::format("git@{}:{}.git", r.host, r.full);
		r.https_url = str(j, { "http_url_to_repo" });
		if (r.https_url.empty()) r.https_url = std::format("https://{}/{}.git", r.host, r.full);
		r.default_branch = j["default_branch"].as_string();
		out.push_back(std::move(r));
	}
	return out;
}

void sort_recent(std::vector<Repo>& repos) {
	// ISO 8601 in UTC sorts as text
	std::stable_sort(repos.begin(), repos.end(), [](const Repo& a, const Repo& b) { return a.updated > b.updated; });
}

std::vector<std::string> owners(const std::vector<Repo>& repos) {
	std::map<std::string, int> count;
	std::vector<std::string> order;
	for (const Repo& r : repos) {
		if (r.owner.empty()) continue;
		if (count[r.owner]++ == 0) order.push_back(r.owner);
	}
	std::stable_sort(order.begin(), order.end(), [&](const std::string& a, const std::string& b) { return count[a] > count[b]; });
	return order;
}

std::vector<const Repo*> filter(const std::vector<Repo>& repos, std::string_view query, std::string_view owner) {
	std::vector<std::string> words;
	for (const std::string& w : split(lower(trim(query)), ' ')) words.push_back(w);
	std::vector<const Repo*> out;
	for (const Repo& r : repos) {
		if (!owner.empty() && r.owner != owner) continue;
		const std::string hay = lower(r.full + " " + r.description);
		if (std::all_of(words.begin(), words.end(), [&](const std::string& w) { return contains(hay, w); })) out.push_back(&r);
	}
	return out;
}

std::string ago(const std::string& iso, long long now) {
	int y = 0, mo = 0, d = 0, h = 0, mi = 0, s = 0;
	if (iso.size() < 19 || std::sscanf(iso.c_str(), "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) != 6) return {};
	// days from the civil date (Howard Hinnant's algorithm): no timegm / _mkgmtime
	const int yy = y - (mo <= 2 ? 1 : 0);
	const int era = (yy >= 0 ? yy : yy - 399) / 400;
	const unsigned yoe = static_cast<unsigned>(yy - era * 400);
	const unsigned doy = (153u * static_cast<unsigned>(mo + (mo > 2 ? -3 : 9)) + 2u) / 5u + static_cast<unsigned>(d) - 1u;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	const long long days = static_cast<long long>(era) * 146097 + static_cast<long long>(doe) - 719468;
	long long t = days * 86400 + h * 3600 + mi * 60 + s;
	// "+02:00" / "-0300" offsets
	if (iso.size() > 19) {
		const size_t sign = iso.find_first_of("+-", 19);
		if (sign != std::string::npos) {
			int oh = 0, om = 0;
			if (std::sscanf(iso.c_str() + sign + 1, "%2d:%2d", &oh, &om) >= 1 || std::sscanf(iso.c_str() + sign + 1, "%2d%2d", &oh, &om) >= 1)
				t -= (iso[sign] == '+' ? 1 : -1) * (oh * 3600 + om * 60);
		}
	}
	const long long delta = std::max(0LL, now - t);
	if (delta < 60) return "just now";
	if (delta < 3600) return std::format("{} min ago", delta / 60);
	if (delta < 86400) return std::format("{} h ago", delta / 3600);
	if (delta < 2 * 86400) return "yesterday";
	if (delta < 30 * 86400) return std::format("{} days ago", delta / 86400);
	static const char* months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
	return std::format("{} {} {}", d, months[std::clamp(mo, 1, 12) - 1], y);
}

std::vector<std::string> list_argv(ci::Forge forge, const std::string& host, const std::string& query, const std::string& owner) {
	if (forge == ci::Forge::GitHub) {
		const bool dotcom = host.empty() || host == "github.com";
		// a search narrowed to an owner (an org with many repositories): gh search repos
		if (!query.empty() && !owner.empty() && dotcom)
			return { "gh", "search", "repos", query, "--owner", owner, "--limit", "50", "--json",
				"fullName,name,owner,description,isPrivate,isFork,isArchived,updatedAt,url,defaultBranch" };
		std::vector<std::string> argv{ "gh", "api" };
		if (!dotcom) argv.insert(argv.end(), { "--hostname", host });
		argv.push_back("user/repos?per_page=100&sort=pushed&affiliation=owner,collaborator,organization_member");
		return argv;
	}
	if (forge == ci::Forge::GitLab) {
		std::string endpoint = "projects?membership=true&simple=true&archived=false&order_by=last_activity_at&per_page=100";
		if (!query.empty()) endpoint += "&search=" + percent_encode(query);
		std::vector<std::string> argv{ "glab", "api" };
		if (!host.empty()) argv.insert(argv.end(), { "--hostname", host });
		argv.push_back(endpoint);
		return argv;
	}
	return {};
}

std::vector<Repo> fetch(ci::Forge forge, const std::string& host, const std::string& query, const std::string& owner, std::string& error) {
	const std::vector<std::string> argv = list_argv(forge, host, query, owner);
	if (argv.empty()) return {};
	const ProcessResult r = Process::run(argv, files::home());
	const std::string cli = ci::forge_cli(forge);
	if (!r.started) {
		error = cli + " is not installed or not on the PATH.";
		return {};
	}
	if (r.exit_code != 0) {
		std::string e(trim(r.err.empty() ? r.out : r.err));
		if (e.size() > 400) e = e.substr(0, 400) + "\xE2\x80\xA6";
		const std::string le = lower(e);
		if (contains(le, "auth") || contains(le, "401") || contains(le, "not logged")) e += std::format(" (log in once in a terminal: {} auth login)", cli);
		error = e.empty() ? std::format("{} exited with code {}", cli, r.exit_code) : e;
		return {};
	}
	std::vector<Repo> repos = forge == ci::Forge::GitHub ? parse_github(r.out, host.empty() ? "github.com" : host) : parse_gitlab(r.out, host.empty() ? "gitlab.com" : host);
	sort_recent(repos);
	return repos;
}

// ---- branches ------------------------------------------------------------------------------------

std::vector<std::string> parse_ls_remote(std::string_view out, std::string& default_branch) {
	std::vector<std::string> names;
	default_branch.clear();
	for (const std::string& raw : split(out, '\n')) {
		const std::string line(trim(raw));
		// "ref: refs/heads/main\tHEAD"
		if (line.starts_with("ref: refs/heads/")) {
			const size_t tab = line.find('\t');
			default_branch = line.substr(16, tab == std::string::npos ? std::string::npos : tab - 16);
			continue;
		}
		const size_t tab = line.find('\t');
		if (tab == std::string::npos) continue;
		const std::string ref = line.substr(tab + 1);
		if (ref.starts_with("refs/heads/")) names.push_back(ref.substr(11));
	}
	std::sort(names.begin(), names.end());
	if (const auto it = std::find(names.begin(), names.end(), default_branch); it != names.end()) std::rotate(names.begin(), it, it + 1);
	return names;
}

namespace {

// a process run to its end with extra environment (Process::run has none): spawn and wait
ProcessResult run_env(const std::vector<std::string>& argv, const fs::path& cwd, const std::vector<std::string>& env) {
	struct Shared {
		std::mutex mutex;
		std::condition_variable cv;
		bool done = false;
		ProcessResult r;
	};
	auto shared = std::make_shared<Shared>();
	std::unique_ptr<Process> p = Process::spawn(argv, cwd,
		[shared](std::string_view chunk) {
			std::lock_guard lock(shared->mutex);
			shared->r.out.append(chunk);
		},
		[shared](int code) {
			std::lock_guard lock(shared->mutex);
			shared->r.exit_code = code;
			shared->done = true;
			shared->cv.notify_all();
		},
		env,
		[shared](std::string_view chunk) {
			std::lock_guard lock(shared->mutex);
			shared->r.err.append(chunk);
		});
	if (!p) return {};
	{
		std::unique_lock lock(shared->mutex);
		if (!shared->cv.wait_for(lock, std::chrono::seconds(60), [&] { return shared->done; })) {
			lock.unlock();
			p->terminate();
			lock.lock();
			shared->cv.wait_for(lock, std::chrono::seconds(5), [&] { return shared->done; });
		}
	}
	p.reset();
	std::lock_guard lock(shared->mutex);
	ProcessResult r = shared->r;
	r.started = true;
	return r;
}

} // namespace

std::vector<std::string> branches(const std::string& url, ci::Forge via, const std::string& host, const std::string& full, std::string& default_branch,
	std::string& error) {
	default_branch.clear();
	if (via != ci::Forge::None && !full.empty()) {
		std::vector<std::string> argv;
		if (via == ci::Forge::GitHub) {
			argv = { "gh", "api" };
			if (!host.empty() && host != "github.com") argv.insert(argv.end(), { "--hostname", host });
			argv.push_back("repos/" + full + "/branches?per_page=100");
		} else {
			argv = { "glab", "api" };
			if (!host.empty()) argv.insert(argv.end(), { "--hostname", host });
			argv.push_back("projects/" + percent_encode(full) + "/repository/branches?per_page=100");
		}
		const ProcessResult r = Process::run(argv, files::home());
		if (!r.started || r.exit_code != 0) {
			error = r.started ? std::string(trim(r.err.empty() ? r.out : r.err)).substr(0, 300) : argv[0] + " is not installed or not on the PATH.";
			return {};
		}
		std::vector<std::string> names;
		if (const auto j = Json::parse(r.out)) {
			for (const Json& b : j->items()) {
				if (const std::string n = b["name"].as_string(); !n.empty()) names.push_back(n);
				if (b["default"].as_bool()) default_branch = b["name"].as_string();
			}
		}
		std::sort(names.begin(), names.end());
		if (const auto it = std::find(names.begin(), names.end(), default_branch); it != names.end()) std::rotate(names.begin(), it, it + 1);
		return names;
	}
	const ProcessResult r = run_env({ "git", "ls-remote", "--symref", "--", url, "HEAD", "refs/heads/*" }, files::home(), { "GIT_TERMINAL_PROMPT=0", "GCM_INTERACTIVE=never" });
	if (!r.started || r.exit_code != 0) {
		error = r.started ? classify(r.err, r.exit_code).message : std::string("git could not be started: is it installed and on the PATH?");
		return {};
	}
	return parse_ls_remote(r.out, default_branch);
}

// ---- the clone ------------------------------------------------------------------------------------

std::vector<std::string> clone_argv(const Options& o, fs::path& cwd, std::vector<std::string>& env) {
	std::vector<std::string> flags{ "--progress" };
	if (o.shallow) flags.insert(flags.end(), { "--depth", "1" });
	if (o.submodules) {
		flags.push_back("--recurse-submodules");
		if (o.shallow) flags.push_back("--shallow-submodules");
	}
	if (!o.branch.empty()) flags.insert(flags.end(), { "--branch", o.branch });
	std::string dest;
	if (const std::string base = files::remote_base(files::generic(o.dest)); !base.empty()) {
		const std::string canonical = files::remote_canonical(files::generic(o.dest));
		dest = canonical.substr(base.size());
		if (dest.empty()) dest = "/";
		std::string parent = dest.substr(0, dest.find_last_of('/'));
		if (parent.empty()) parent = "/";
		cwd = fs::path(base + parent);
	} else {
		dest = o.dest.string();
		cwd = o.dest.parent_path();
	}
	env = { "GIT_TERMINAL_PROMPT=0" };
	std::vector<std::string> argv;
	if (o.via == ci::Forge::GitHub && !o.via_full.empty()) {
		const std::string repo = o.via_host.empty() || o.via_host == "github.com" ? o.via_full : o.via_host + "/" + o.via_full;
		argv = { "gh", "repo", "clone", repo, dest, "--" };
		argv.insert(argv.end(), flags.begin(), flags.end());
	} else if (o.via == ci::Forge::GitLab && !o.via_full.empty()) {
		argv = { "glab", "repo", "clone", o.via_full, dest, "--" };
		argv.insert(argv.end(), flags.begin(), flags.end());
		if (!o.via_host.empty() && o.via_host != "gitlab.com") env.push_back("GITLAB_HOST=" + o.via_host);
	} else {
		argv = { "git", "clone" };
		argv.insert(argv.end(), flags.begin(), flags.end());
		argv.insert(argv.end(), { "--", o.url, dest });
	}
	return argv;
}

std::optional<Failure> check_destination(const fs::path& dest) {
	if (dest.empty()) return Failure{ Error::Other, "Choose where to clone the repository." };
	if (files::is_remote(dest)) return std::nullopt;
	std::error_code error;
	if (!fs::exists(dest, error)) return std::nullopt;
	if (fs::is_directory(dest, error) && fs::directory_iterator(dest, error) == fs::directory_iterator()) return std::nullopt;
	return Failure{ Error::Exists, std::format("{} already exists: pick another folder name.", files::generic(dest)) };
}

struct Job::State {
	std::mutex mutex;
	ProgressParser parser;
	bool cancelled = false, running = false, remove_on_cancel = false;
	Process* process = nullptr;
	fs::path dest;
	std::function<void(const Progress&)> on_progress;
	std::function<void(const Result&)> on_done;
};

Job::~Job() {
	cancel();
	process_.reset(); // waits for its reader thread
}

bool Job::running() const {
	if (!state_) return false;
	std::lock_guard lock(state_->mutex);
	return state_->running;
}

Progress Job::progress() const {
	if (!state_) return {};
	std::lock_guard lock(state_->mutex);
	return state_->parser.progress();
}

void Job::cancel() {
	if (!state_) return;
	std::lock_guard lock(state_->mutex);
	if (!state_->running) return;
	state_->cancelled = true;
	if (state_->process) state_->process->terminate(); // that clone's process (and its children), nothing else
}

bool Job::start(Options options, std::function<void(const Progress&)> on_progress, std::function<void(const Result&)> on_done) {
	options_ = std::move(options);
	auto state = std::make_shared<State>();
	state->dest = options_.dest;
	state->on_progress = std::move(on_progress);
	state->on_done = std::move(on_done);
	state->running = true;
	state_ = state;
	auto finish = [state](Result r) {
		{
			std::lock_guard lock(state->mutex);
			state->running = false;
			state->process = nullptr;
		}
		if (state->on_done) state->on_done(r);
	};
	if (const auto bad = check_destination(options_.dest)) {
		finish({ false, *bad, options_.dest });
		return false;
	}
	fs::path cwd;
	std::vector<std::string> env;
	const std::vector<std::string> argv = clone_argv(options_, cwd, env);
	// the parent folder: made here (a remote one on its host)
	if (files::is_remote(cwd)) {
		const std::string base = files::remote_base(files::generic(cwd));
		const std::string parent = files::remote_canonical(files::generic(cwd)).substr(base.size());
		Process::run({ "mkdir", "-p", parent.empty() ? std::string("/") : parent }, fs::path(base + "/"));
	} else {
		std::error_code error;
		fs::create_directories(cwd, error);
		state->remove_on_cancel = !fs::exists(options_.dest, error);
	}
	std::unique_ptr<Process> process = Process::spawn_tree(argv, cwd,
		[state](std::string_view chunk) {
			Progress shown;
			bool changed = false;
			{
				std::lock_guard lock(state->mutex);
				changed = state->parser.feed(chunk);
				if (changed) shown = state->parser.progress();
			}
			if (changed && state->on_progress) state->on_progress(shown);
		},
		[state, finish](int code) {
			Result r;
			r.dest = state->dest;
			bool cancelled = false;
			std::string said;
			{
				std::lock_guard lock(state->mutex);
				cancelled = state->cancelled;
				said = state->parser.messages();
			}
			if (cancelled) {
				r.failure = { Error::Cancelled, "The clone was cancelled." };
				// what git left of it (it removes it itself on a signal; a killed tree may not)
				if (state->remove_on_cancel && !files::is_remote(state->dest)) {
					std::error_code error;
					fs::remove_all(state->dest, error);
				}
			} else if (code == 0) {
				r.ok = true;
			} else {
				r.failure = classify(said, code);
			}
			finish(std::move(r));
		},
		env);
	if (!process) {
		const std::string program = argv.empty() ? std::string("git") : argv.front();
		finish({ false, { Error::NoGit, program + " could not be started: is it installed and on the PATH?" }, options_.dest });
		return false;
	}
	{
		std::lock_guard lock(state->mutex);
		if (state->running) state->process = process.get();
		const bool cancel_now = state->cancelled && state->running;
		if (cancel_now) process->terminate();
	}
	process_ = std::move(process);
	return true;
}

Job::Result run(const Options& options, Progress* last) {
	std::mutex mutex;
	std::condition_variable cv;
	bool done = false;
	Job::Result result;
	{
		Job job;
		job.start(options, [&](const Progress& p) {
			if (last) {
				std::lock_guard lock(mutex);
				*last = p;
			} }, [&](const Job::Result& r) {
			std::lock_guard lock(mutex);
			result = r;
			done = true;
			cv.notify_all();
		});
		std::unique_lock lock(mutex);
		cv.wait(lock, [&] { return done; });
	}
	return result;
}

} // namespace ed::clone
