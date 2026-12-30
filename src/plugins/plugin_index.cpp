#include "plugins/plugin_index.hpp"

#include "core/files.hpp"
#include "core/fuzzy.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <format>
#include <set>
#include <system_error>

namespace ed::plugins {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

bool all_digits(std::string_view s) {
	if (s.empty()) return false;
	for (char c : s)
		if (!std::isdigit(static_cast<unsigned char>(c))) return false;
	return true;
}

// a number of a version (no leading zeros but "0"); -1 when not one
int number(std::string_view s) {
	if (!all_digits(s) || s.size() > 9 || (s.size() > 1 && s.front() == '0')) return -1;
	return std::atoi(std::string(s).c_str());
}

std::vector<std::string_view> split(std::string_view s, char sep) {
	std::vector<std::string_view> out;
	size_t start = 0;
	while (true) {
		const size_t at = s.find(sep, start);
		out.push_back(s.substr(start, at == std::string_view::npos ? std::string_view::npos : at - start));
		if (at == std::string_view::npos) break;
		start = at + 1;
	}
	return out;
}

// ---- ranges -------------------------------------------------------------------

enum class Op { Lt, Le, Gt, Ge, Eq };
struct Comparator {
	Op op = Op::Eq;
	SemVer v;
};
using ComparatorSet = std::vector<Comparator>; // all of them (AND)

// "1", "1.2", "1.2.3", "1.x", "*", with a prerelease on full versions: the parts given (-1: wildcard)
struct Partial {
	int major = -1, minor = -1, patch = -1;
	std::string pre;
};

std::optional<Partial> parse_partial(std::string_view text) {
	text = trim(text);
	if (!text.empty() && (text.front() == 'v' || text.front() == '=')) text.remove_prefix(1);
	if (const size_t plus = text.find('+'); plus != std::string_view::npos) text = text.substr(0, plus);
	Partial p;
	if (const size_t dash = text.find('-'); dash != std::string_view::npos) {
		p.pre = std::string(text.substr(dash + 1));
		text = text.substr(0, dash);
		if (p.pre.empty()) return std::nullopt;
	}
	if (text.empty()) return std::nullopt;
	const auto parts = split(text, '.');
	if (parts.size() > 3) return std::nullopt;
	int* slots[3] = { &p.major, &p.minor, &p.patch };
	bool wild = false;
	for (size_t i = 0; i < parts.size(); ++i) {
		const std::string_view part = parts[i];
		if (part == "x" || part == "X" || part == "*") {
			wild = true;
			continue;
		}
		if (wild) return std::nullopt; // "1.x.3"
		const int n = number(part);
		if (n < 0) return std::nullopt;
		*slots[i] = n;
	}
	if (!p.pre.empty() && p.patch < 0) return std::nullopt;
	return p;
}

SemVer full(const Partial& p) {
	SemVer v;
	v.major = std::max(0, p.major);
	v.minor = std::max(0, p.minor);
	v.patch = std::max(0, p.patch);
	v.pre = p.pre;
	return v;
}

SemVer make(int major, int minor, int patch) {
	SemVer v;
	v.major = major;
	v.minor = minor;
	v.patch = patch;
	return v;
}

// one comparator token ("^1.2", ">=1.0.0", "1.x") -> its comparators; false when malformed
bool desugar(std::string_view token, ComparatorSet& out) {
	std::string_view op;
	for (std::string_view o : { ">=", "<=", ">", "<", "=", "^", "~" })
		if (token.starts_with(o)) {
			op = o;
			break;
		}
	if (op == "~" && token.starts_with("~>")) token.remove_prefix(1); // ~>1.2 (rubygems' spelling)
	const auto p = parse_partial(token.substr(op.size()));
	if (!p) return false;
	const SemVer lo = full(*p);
	if (op == "^") {
		if (p->major < 0) return true; // ^*: anything
		out.push_back({ Op::Ge, lo });
		if (p->major > 0) out.push_back({ Op::Lt, make(p->major + 1, 0, 0) });
		else if (p->minor < 0) out.push_back({ Op::Lt, make(1, 0, 0) });
		else if (p->minor > 0 || p->patch < 0) out.push_back({ Op::Lt, make(0, p->minor + 1, 0) });
		else out.push_back({ Op::Lt, make(0, 0, p->patch + 1) });
		return true;
	}
	if (op == "~") {
		if (p->major < 0) return true;
		out.push_back({ Op::Ge, lo });
		if (p->minor < 0) out.push_back({ Op::Lt, make(p->major + 1, 0, 0) });
		else out.push_back({ Op::Lt, make(p->major, p->minor + 1, 0) });
		return true;
	}
	const bool partial = p->major < 0 || p->minor < 0 || p->patch < 0;
	if (op.empty() || op == "=") {
		if (p->major < 0) return true; // "*"
		if (!partial) {
			out.push_back({ Op::Eq, lo });
			return true;
		}
		out.push_back({ Op::Ge, lo });
		out.push_back({ Op::Lt, p->minor < 0 ? make(p->major + 1, 0, 0) : make(p->major, p->minor + 1, 0) });
		return true;
	}
	if (p->major < 0) {
		// ">=*" / "<=*" match everything, "<*" / ">*" nothing
		if (op == ">" || op == "<") out.push_back({ Op::Lt, make(0, 0, 0) });
		return true;
	}
	// the version just above the partial one: >1.2 means >=1.3.0, <=1.2 means <1.3.0
	const SemVer above = p->minor < 0 ? make(p->major + 1, 0, 0) : make(p->major, p->minor + 1, 0);
	if (op == ">=") out.push_back({ Op::Ge, lo });
	else if (op == "<") out.push_back({ Op::Lt, lo });
	else if (op == ">") out.push_back(partial ? Comparator{ Op::Ge, above } : Comparator{ Op::Gt, lo });
	else if (op == "<=") out.push_back(partial ? Comparator{ Op::Lt, above } : Comparator{ Op::Le, lo });
	return true;
}

std::optional<std::vector<ComparatorSet>> parse_range(std::string_view range) {
	std::vector<ComparatorSet> sets;
	size_t start = 0;
	while (true) {
		const size_t bar = range.find("||", start);
		const std::string_view alt = trim(range.substr(start, bar == std::string_view::npos ? std::string_view::npos : bar - start));
		ComparatorSet set;
		// tokens by whitespace, an operator alone joined with what follows (">= 1.0")
		std::vector<std::string> tokens;
		size_t i = 0;
		while (i < alt.size()) {
			while (i < alt.size() && std::isspace(static_cast<unsigned char>(alt[i]))) ++i;
			size_t j = i;
			while (j < alt.size() && !std::isspace(static_cast<unsigned char>(alt[j]))) ++j;
			if (j > i) tokens.emplace_back(alt.substr(i, j - i));
			i = j;
		}
		for (size_t t = 0; t < tokens.size(); ++t) {
			std::string token = tokens[t];
			if (token.find_first_not_of("<>=^~") == std::string::npos) {
				if (t + 1 >= tokens.size()) return std::nullopt;
				token += tokens[++t];
			}
			if (token == "-") return std::nullopt; // hyphen ranges: not supported
			if (!desugar(token, set)) return std::nullopt;
		}
		sets.push_back(std::move(set));
		if (bar == std::string_view::npos) break;
		start = bar + 2;
	}
	return sets;
}

bool test(const Comparator& c, const SemVer& v) {
	const int r = v.compare(c.v);
	switch (c.op) {
	case Op::Lt: return r < 0;
	case Op::Le: return r <= 0;
	case Op::Gt: return r > 0;
	case Op::Ge: return r >= 0;
	case Op::Eq: return r == 0;
	}
	return false;
}

bool test_set(const ComparatorSet& set, const SemVer& v) {
	for (const Comparator& c : set)
		if (!test(c, v)) return false;
	if (v.pre.empty()) return true;
	// a prerelease only when the range names a prerelease of the same version
	for (const Comparator& c : set)
		if (!c.v.pre.empty() && c.v.major == v.major && c.v.minor == v.minor && c.v.patch == v.patch) return true;
	return false;
}

// ---- json helpers ---------------------------------------------------------------

std::string str(const Json& j, std::string_view key) { return j[key].is_string() ? j[key].as_string() : std::string(); }

std::vector<std::string> strings(const Json& j) {
	std::vector<std::string> out;
	if (!j.is_array()) return out;
	for (const Json& e : j.items())
		if (e.is_string()) out.push_back(e.as_string());
	return out;
}

bool index_id_ok(std::string_view id) {
	if (id.empty() || id.size() > 128) return false;
	for (char c : id)
		if (!(std::islower(static_cast<unsigned char>(c)) || std::isdigit(static_cast<unsigned char>(c)) || c == '-' || c == '.')) return false;
	return id.front() != '.' && id.back() != '.';
}

// ---- the cache ------------------------------------------------------------------

int64_t file_time(const fs::path& path) {
	std::error_code ec;
	const auto t = fs::last_write_time(path, ec);
	if (ec) return 0;
	// file_clock's epoch is not the unix one everywhere; only equality matters here (an opaque validator)
	return static_cast<int64_t>(std::chrono::duration_cast<std::chrono::seconds>(t.time_since_epoch()).count());
}

std::string header(const std::vector<std::pair<std::string, std::string>>& headers, std::string_view name) {
	for (const auto& [n, v] : headers) {
		if (n.size() != name.size()) continue;
		bool same = true;
		for (size_t i = 0; i < n.size() && same; ++i)
			same = std::tolower(static_cast<unsigned char>(n[i])) == std::tolower(static_cast<unsigned char>(name[i]));
		if (same) return v;
	}
	return {};
}

std::string curl_quote(std::string_view text) {
	std::string out = "\"";
	for (char c : text) {
		switch (c) {
		case '\\': out += "\\\\"; break;
		case '"': out += "\\\""; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default: out += c;
		}
	}
	return out + "\"";
}

constexpr std::string_view kMarker = "\n--odin-plugins-status:";

} // namespace

// ---------------------------------------------------------------------------
//  SemVer
// ---------------------------------------------------------------------------

std::optional<SemVer> SemVer::parse(std::string_view text) {
	const auto p = parse_partial(text);
	if (!p || p->major < 0 || p->minor < 0 || p->patch < 0) return std::nullopt;
	if (!text.empty() && trim(text).front() == '=') return std::nullopt;
	return full(*p);
}

int SemVer::compare(const SemVer& o) const {
	if (major != o.major) return major < o.major ? -1 : 1;
	if (minor != o.minor) return minor < o.minor ? -1 : 1;
	if (patch != o.patch) return patch < o.patch ? -1 : 1;
	if (pre == o.pre) return 0;
	if (pre.empty()) return 1;
	if (o.pre.empty()) return -1;
	const auto a = split(pre, '.'), b = split(o.pre, '.');
	for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
		const bool na = all_digits(a[i]), nb = all_digits(b[i]);
		if (na && nb) {
			const long long x = std::atoll(std::string(a[i]).c_str()), y = std::atoll(std::string(b[i]).c_str());
			if (x != y) return x < y ? -1 : 1;
		} else if (na != nb) {
			return na ? -1 : 1;
		} else if (a[i] != b[i]) {
			return a[i] < b[i] ? -1 : 1;
		}
	}
	if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
	return 0;
}

std::string SemVer::str() const { return std::format("{}.{}.{}", major, minor, patch) + (pre.empty() ? std::string() : "-" + pre); }

bool satisfies(std::string_view range, const SemVer& version) {
	const auto sets = parse_range(range);
	if (!sets) return false;
	for (const ComparatorSet& set : *sets)
		if (test_set(set, version)) return true;
	return false;
}

bool satisfies(std::string_view range, std::string_view version) {
	const auto v = SemVer::parse(version);
	return v && satisfies(range, *v);
}

bool valid_api_range(std::string_view range) { return parse_range(range).has_value(); }

// ---------------------------------------------------------------------------
//  Index
// ---------------------------------------------------------------------------

std::optional<Index> Index::parse(std::string_view json, std::string* error) {
	const auto j = Json::parse(json);
	if (!j || !j->is_object()) {
		if (error) *error = "the index is not JSON";
		return std::nullopt;
	}
	Index index;
	index.version = (*j)["version"].as_int(1);
	if (index.version != 1) {
		if (error) *error = std::format("index version {} is newer than this editor understands", index.version);
		return std::nullopt;
	}
	if (!(*j)["plugins"].is_array()) {
		if (error) *error = "the index has no plugins list";
		return std::nullopt;
	}
	std::set<std::string> seen;
	for (const Json& p : (*j)["plugins"].items()) {
		IndexPlugin plugin;
		plugin.id = str(p, "id");
		if (!index_id_ok(plugin.id) || !seen.insert(plugin.id).second) continue;
		plugin.name = str(p, "name");
		if (plugin.name.empty()) plugin.name = plugin.id;
		plugin.description = str(p, "description");
		plugin.publisher = str(p, "publisher");
		if (plugin.publisher.empty()) plugin.publisher = plugin.id.substr(0, plugin.id.find('.'));
		plugin.repo = str(p, "repo");
		plugin.icon = str(p, "icon");
		plugin.tags = strings(p["tags"]);
		for (const Json& v : p["versions"].items()) {
			IndexVersion iv;
			iv.version = str(v, "version");
			if (!SemVer::parse(iv.version)) continue;
			if (v["odin"].is_string()) iv.odin = v["odin"].as_string();
			iv.url = str(v, "url");
			iv.sha256 = str(v, "sha256");
			iv.signature = str(v, "signature");
			iv.publisher_key = str(v, "publisherKey");
			if (iv.url.empty() || iv.sha256.size() != 64) continue;
			plugin.versions.push_back(std::move(iv));
		}
		std::stable_sort(plugin.versions.begin(), plugin.versions.end(),
			[](const IndexVersion& a, const IndexVersion& b) { return *SemVer::parse(b.version) < *SemVer::parse(a.version); });
		index.plugins.push_back(std::move(plugin));
	}
	for (const Json& r : (*j)["revoked"].items()) {
		Revocation rev;
		rev.id = str(r, "id");
		if (rev.id.empty()) continue;
		rev.versions = strings(r["versions"]);
		rev.reason = str(r, "reason");
		index.revoked.push_back(std::move(rev));
	}
	return index;
}

const IndexPlugin* Index::find(std::string_view id) const {
	for (const IndexPlugin& p : plugins)
		if (p.id == id) return &p;
	return nullptr;
}

std::optional<std::string> Index::revoked_reason(std::string_view id, std::string_view version) const {
	const auto v = SemVer::parse(version);
	for (const Revocation& r : revoked) {
		if (r.id != id) continue;
		bool hit = r.versions.empty();
		for (const std::string& rv : r.versions) {
			if (rv == "*" || rv == version) hit = true;
			else if (const auto parsed = SemVer::parse(rv); parsed && v && *parsed == *v) hit = true;
			else if (v && !SemVer::parse(rv) && valid_api_range(rv) && satisfies(rv, *v)) hit = true; // "<1.0.3"
		}
		if (hit) return r.reason.empty() ? std::string("revoked by the index") : r.reason;
	}
	return std::nullopt;
}

std::string resolve_url(std::string_view base, std::string_view url) {
	if (url.empty() || url.find("://") != std::string_view::npos || base.empty()) return std::string(url);
	std::string_view b = base;
	if (url.front() == '/') {
		// the root of base's host (file:// has none: the path itself)
		const size_t scheme = b.find("://");
		if (scheme == std::string_view::npos || b.starts_with("file://")) return (b.starts_with("file://") ? "file://" : "") + std::string(url);
		const size_t slash = b.find('/', scheme + 3);
		return std::string(b.substr(0, slash)) + std::string(url);
	}
	if (const size_t q = b.find_first_of("?#"); q != std::string_view::npos) b = b.substr(0, q);
	const size_t slash = b.rfind('/');
	std::string out = slash == std::string_view::npos ? std::string() : std::string(b.substr(0, slash + 1));
	std::string_view rest = url;
	while (rest.starts_with("./")) rest.remove_prefix(2);
	while (rest.starts_with("../") && out.size() > 1) {
		rest.remove_prefix(3);
		const size_t up = out.rfind('/', out.size() - 2);
		if (up == std::string::npos || out.find("://") + 2 >= up) break;
		out.resize(up + 1);
	}
	return out + std::string(rest);
}

void Index::resolve_urls(std::string_view index_url) {
	auto web = [](std::string_view u) { return u.starts_with("https://") || u.starts_with("http://"); };
	// an index from the web only names web addresses: never this computer's files or a network share
	auto resolved = [&](const std::string& url) {
		std::string out = resolve_url(index_url, url);
		return web(index_url) && !web(out) ? std::string() : out;
	};
	for (IndexPlugin& p : plugins) {
		p.icon = resolved(p.icon);
		for (IndexVersion& v : p.versions) v.url = resolved(v.url);
		std::erase_if(p.versions, [](const IndexVersion& v) { return v.url.empty(); });
	}
}

const IndexVersion* resolve(const Index& index, const IndexPlugin& plugin, std::string_view api) {
	const auto api_v = SemVer::parse(api);
	for (const IndexVersion& v : plugin.versions) { // newest first
		if (api_v && !satisfies(v.odin, *api_v)) continue;
		if (index.revoked_reason(plugin.id, v.version)) continue;
		const auto sv = SemVer::parse(v.version);
		if (sv && !sv->pre.empty()) continue; // prereleases: only by name
		return &v;
	}
	return nullptr;
}

const IndexVersion* find_version(const IndexPlugin& plugin, std::string_view version) {
	for (const IndexVersion& v : plugin.versions)
		if (v.version == version) return &v;
	return nullptr;
}

std::vector<size_t> search(const Index& index, std::string_view query) {
	std::vector<size_t> out;
	const fuzzy::Pattern pattern(trim(query));
	if (pattern.empty()) {
		for (size_t i = 0; i < index.plugins.size(); ++i) out.push_back(i);
		std::stable_sort(out.begin(), out.end(), [&](size_t a, size_t b) {
			std::string x = index.plugins[a].name, y = index.plugins[b].name;
			for (char& c : x) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			for (char& c : y) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
			return x < y;
		});
		return out;
	}
	std::vector<fuzzy::Hit> hits;
	for (size_t i = 0; i < index.plugins.size(); ++i) {
		const IndexPlugin& p = index.plugins[i];
		// the name first: a match there ranks above one in the description
		std::string text = p.name + " " + p.id + " " + p.publisher;
		for (const std::string& t : p.tags) text += " #" + t;
		const auto head = pattern.hit(text, static_cast<uint32_t>(i));
		const auto all = head ? head : pattern.hit(text + " " + p.description, static_cast<uint32_t>(i));
		if (!all) continue;
		fuzzy::Hit h = *all;
		if (!head) h.score /= 2;
		hits.push_back(h);
	}
	std::stable_sort(hits.begin(), hits.end(), [](const fuzzy::Hit& a, const fuzzy::Hit& b) { return fuzzy::better(a, b); });
	for (const fuzzy::Hit& h : hits) out.push_back(h.index);
	return out;
}

std::vector<Update> updates(const Index& index, const std::map<std::string, std::string>& installed, std::string_view api) {
	std::vector<Update> out;
	for (const auto& [id, version] : installed) {
		const IndexPlugin* p = index.find(id);
		if (!p) continue;
		const IndexVersion* best = resolve(index, *p, api);
		const auto have = SemVer::parse(version);
		const auto next = best ? SemVer::parse(best->version) : std::nullopt;
		if (have && next && *have < *next) out.push_back({ id, version, best->version });
	}
	return out;
}

std::vector<Revoked> revoked_installed(const Index& index, const std::map<std::string, std::string>& installed) {
	std::vector<Revoked> out;
	for (const auto& [id, version] : installed)
		if (const auto why = index.revoked_reason(id, version)) out.push_back({ id, version, *why });
	return out;
}

// ---------------------------------------------------------------------------
//  fetching
// ---------------------------------------------------------------------------

std::string file_url_path(std::string_view url) {
	if (!url.starts_with("file://")) return {};
	std::string path(url.substr(7));
	if (path.starts_with("localhost/")) path = path.substr(9);
	// file:///C:/x -> C:/x
	if (path.size() >= 3 && path[0] == '/' && std::isalpha(static_cast<unsigned char>(path[1])) && path[2] == ':') path = path.substr(1);
	// %20 and friends
	std::string out;
	for (size_t i = 0; i < path.size(); ++i) {
		if (path[i] == '%' && i + 2 < path.size() && std::isxdigit(static_cast<unsigned char>(path[i + 1])) && std::isxdigit(static_cast<unsigned char>(path[i + 2]))) {
			out += static_cast<char>(std::strtol(path.substr(i + 1, 2).c_str(), nullptr, 16));
			i += 2;
		} else {
			out += path[i];
		}
	}
	return out;
}

FetchResponse default_fetch(const FetchRequest& request) {
	FetchResponse out;
	const bool web = request.url.starts_with("https://") || request.url.starts_with("http://");
	if (!web) {
		std::string path = file_url_path(request.url);
		if (path.empty() && !request.url.starts_with("file://")) path = request.url;
		const fs::path p(path);
		std::error_code ec;
		if (path.empty() || !fs::is_regular_file(p, ec)) {
			out.status = 404;
			out.error = "no such file: " + path;
			return out;
		}
		const std::string stamp = std::to_string(file_time(p));
		if (header(request.headers, "If-Modified-Since") == stamp) {
			out.status = 304;
			out.headers["last-modified"] = stamp;
			return out;
		}
		if (request.max_bytes > 0 && static_cast<long long>(fs::file_size(p, ec)) > request.max_bytes) {
			out.status = 413;
			out.error = "the file is too big";
			return out;
		}
		if (!files::read(p, out.body)) {
			out.error = "cannot read " + path;
			return out;
		}
		out.status = 200;
		out.headers["last-modified"] = stamp;
		return out;
	}
	// curl, its config on stdin (as account/http does), the headers into a file of their own
	static std::atomic<unsigned> counter{ 0 };
	std::error_code ec;
	const fs::path header_file = fs::temp_directory_path(ec) /
		std::format("odin-plugins-{}-{}.headers", static_cast<long long>(std::chrono::steady_clock::now().time_since_epoch().count()), counter++);
	std::string c;
	c += "url = " + curl_quote(request.url) + "\n";
	for (const auto& [name, value] : request.headers) c += "header = " + curl_quote(name + ": " + value) + "\n";
	c += "header = \"User-Agent: odin-editor\"\n";
	c += std::format("max-time = {}\n", request.timeout_seconds);
	c += "connect-timeout = 10\n";
	c += "location\nmax-redirs = 5\n";
	if (request.max_bytes > 0) c += std::format("max-filesize = {}\n", request.max_bytes);
	c += "proto = \"=https,http\"\n";
	c += "silent\nshow-error\n";
	c += "dump-header = " + curl_quote(files::generic(header_file)) + "\n";
	c += "write-out = " + curl_quote(std::string(kMarker) + "%{http_code}") + "\n";
#ifdef _WIN32
	std::string curl = Process::which("curl");
	if (curl.empty()) {
		const char* root = std::getenv("SystemRoot");
		curl = std::string(root ? root : "C:\\Windows") + "\\System32\\curl.exe";
	}
#else
	const std::string curl = "curl";
#endif
	const ProcessResult r = Process::run({ curl, "--config", "-" }, files::home(), c);
	std::string raw_headers;
	files::read(header_file, raw_headers);
	fs::remove(header_file, ec);
	if (!r.started) {
		out.error = "curl could not be started (is it installed?)";
		return out;
	}
	const size_t mark = r.out.rfind(kMarker);
	if (mark == std::string::npos) {
		out.error = r.err.empty() ? std::format("curl exited with {}", r.exit_code) : r.err;
		return out;
	}
	out.status = std::atoi(r.out.c_str() + mark + kMarker.size());
	out.body = r.out.substr(0, mark);
	// the last block of headers (after redirects)
	size_t block = 0;
	for (size_t at = raw_headers.find("HTTP/"); at != std::string::npos; at = raw_headers.find("\nHTTP/", at + 1)) block = at;
	std::string_view rest = std::string_view(raw_headers).substr(block);
	while (!rest.empty()) {
		const size_t nl = rest.find('\n');
		const std::string_view line = trim(rest.substr(0, nl));
		rest = nl == std::string_view::npos ? std::string_view() : rest.substr(nl + 1);
		const size_t colon = line.find(':');
		if (colon == std::string_view::npos) continue;
		std::string name(trim(line.substr(0, colon)));
		for (char& ch : name) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
		out.headers[name] = std::string(trim(line.substr(colon + 1)));
	}
	if (out.status == 0 || !r.err.empty()) {
		std::string e = r.err;
		while (!e.empty() && (e.back() == '\n' || e.back() == '\r')) e.pop_back();
		if (out.status == 0) out.error = e.empty() ? std::format("no answer (curl exited with {})", r.exit_code) : e;
	}
	return out;
}

fs::path default_cache_dir() { return files::config_dir() / "cache" / "plugins-index"; }

LoadResult cached_index(const std::string& url, const fs::path& cache_dir) {
	LoadResult out;
	std::string meta_text, body;
	const auto meta = files::read(cache_dir / "meta.json", meta_text) ? Json::parse(meta_text) : std::nullopt;
	if (!meta || (*meta)["url"].as_string() != url || !files::read(cache_dir / "index.json", body)) return out;
	std::string error;
	out.index = Index::parse(body, &error);
	if (out.index) out.index->resolve_urls(url);
	out.from_cache = true;
	out.fetched_at = static_cast<int64_t>((*meta)["fetched_at"].as_number());
	if (!out.index) out.error = error;
	return out;
}

LoadResult load_index(const std::string& url, const fs::path& cache_dir, const Fetcher& fetch, int64_t now) {
	std::string meta_text;
	const auto meta = files::read(cache_dir / "meta.json", meta_text) ? Json::parse(meta_text) : std::nullopt;
	const bool same = meta && (*meta)["url"].as_string() == url && fs::exists(cache_dir / "index.json");
	FetchRequest request;
	request.url = url;
	request.max_bytes = 16ll << 20;
	request.timeout_seconds = 20;
	if (same) {
		if (const std::string etag = (*meta)["etag"].as_string(); !etag.empty()) request.headers.push_back({ "If-None-Match", etag });
		if (const std::string lm = (*meta)["last_modified"].as_string(); !lm.empty()) request.headers.push_back({ "If-Modified-Since", lm });
	}
	const FetchResponse r = fetch ? fetch(request) : default_fetch(request);
	auto write_meta = [&](const FetchResponse& resp) {
		Json m = Json::object();
		m.set("url", Json(url));
		const auto etag = resp.headers.find("etag");
		const auto lm = resp.headers.find("last-modified");
		m.set("etag", Json(etag != resp.headers.end() ? etag->second : std::string()));
		m.set("last_modified", Json(lm != resp.headers.end() ? lm->second : std::string()));
		m.set("fetched_at", Json(static_cast<long long>(now)));
		std::error_code ec;
		fs::create_directories(cache_dir, ec);
		files::write(cache_dir / "meta.json", m.dump() + "\n");
	};
	if (r.status == 304 && same) {
		LoadResult out = cached_index(url, cache_dir);
		if (out.index) {
			FetchResponse kept = r;
			// keep the validators we had when the 304 did not repeat them
			if (!kept.headers.count("etag")) kept.headers["etag"] = (*meta)["etag"].as_string();
			if (!kept.headers.count("last-modified")) kept.headers["last-modified"] = (*meta)["last_modified"].as_string();
			write_meta(kept);
			out.fetched_at = now;
			return out;
		}
	}
	if (r.ok()) {
		std::string error;
		auto index = Index::parse(r.body, &error);
		if (index) {
			index->resolve_urls(url);
			std::error_code ec;
			fs::create_directories(cache_dir, ec);
			files::write(cache_dir / "index.json", r.body);
			write_meta(r);
			LoadResult out;
			out.index = std::move(index);
			out.fetched_at = now;
			return out;
		}
		LoadResult out = cached_index(url, cache_dir);
		out.offline = true;
		out.error = "the index is not valid: " + error;
		return out;
	}
	LoadResult out = cached_index(url, cache_dir);
	out.offline = true;
	out.error = !r.error.empty() ? r.error : std::format("the index answered {}", r.status);
	return out;
}

// ---------------------------------------------------------------------------
//  settings, recommendations
// ---------------------------------------------------------------------------

namespace {

// a TOML string value ("..." or '...'), "" otherwise
std::string toml_string(std::string_view raw) {
	raw = trim(raw);
	if (raw.size() < 2) return {};
	const char q = raw.front();
	if (q != '"' && q != '\'') return {};
	std::string out;
	for (size_t i = 1; i < raw.size(); ++i) {
		if (raw[i] == q) return out;
		if (q == '"' && raw[i] == '\\' && i + 1 < raw.size()) {
			const char n = raw[++i];
			out += n == 'n' ? '\n' : n == 't' ? '\t' : n;
			continue;
		}
		out += raw[i];
	}
	return {};
}

} // namespace

std::string index_setting(std::string_view text) {
	std::string section;
	while (!text.empty()) {
		const size_t nl = text.find('\n');
		std::string_view line = trim(text.substr(0, nl));
		text = nl == std::string_view::npos ? std::string_view() : text.substr(nl + 1);
		if (line.empty() || line.front() == '#') continue;
		if (line.front() == '[') {
			const size_t close = line.find(']');
			section = std::string(trim(line.substr(line.starts_with("[[") ? 2 : 1, close == std::string_view::npos ? std::string_view::npos : close - 1)));
			continue;
		}
		const size_t eq = line.find('=');
		if (eq == std::string_view::npos) continue;
		const std::string_view key = trim(line.substr(0, eq));
		if ((section == "plugins" && key == "index") || (section.empty() && key == "plugins.index")) return toml_string(line.substr(eq + 1));
	}
	return {};
}

std::vector<std::string> recommended_for(const std::vector<fs::path>& roots) {
	std::vector<std::string> out;
	for (const fs::path& root : roots) {
		std::string text;
		if (!files::read(root / ".odin" / "plugins.toml", text)) continue;
		for (std::string& id : parse_recommendations(text))
			if (std::find(out.begin(), out.end(), id) == out.end()) out.push_back(std::move(id));
	}
	return out;
}

} // namespace ed::plugins
