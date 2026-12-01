#include "remote/target.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed::remote {

namespace {

std::string_view trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return s;
}

bool iequals(std::string_view a, std::string_view b) {
	return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](char x, char y) {
		return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
	});
}

// a host name, an alias, a user, a distribution: no spaces, no quotes, and never an option
// ("-oProxyCommand=..." handed to ssh as a host would run a command)
bool safe_word(std::string_view s) {
	if (s.empty() || s.front() == '-') return false;
	return std::all_of(s.begin(), s.end(), [](char c) {
		const auto u = static_cast<unsigned char>(c);
		return u > 0x20 && u != 0x7F && c != '/' && c != '\\' && c != '"' && c != '\'' && c != '`' && c != '$' && c != ';' && c != '&' &&
			c != '|' && c != '<' && c != '>' && c != '(' && c != ')' && c != '*' && c != '?';
	});
}

constexpr std::string_view kSsh = "ssh:", kWsl = "wsl:", kCtr = "ctr:";

// the authority of an SSH target, as in its key ("alice@example.com:2222", "[::1]:22")
std::string ssh_authority(const Target& t) {
	std::string k;
	if (!t.user.empty()) k += t.user + "@";
	k += t.host.find(':') != std::string::npos ? "[" + t.host + "]" : t.host;
	if (t.port > 0) k += ":" + std::to_string(t.port);
	return k;
}

} // namespace

std::string Target::key() const {
	switch (kind) {
	case Kind::Local: return {};
	case Kind::Wsl: return "wsl://" + distro;
	case Kind::Ssh: return "ssh://" + ssh_authority(*this);
	case Kind::Container: return "ctr://" + container + (host.empty() ? std::string() : "@" + ssh_authority(*this));
	}
	return {};
}

std::string Target::badge() const {
	switch (kind) {
	case Kind::Local: return "Local";
	case Kind::Ssh: return "SSH";
	case Kind::Wsl: return "WSL";
	case Kind::Container: return "Container";
	}
	return {};
}

Target Target::docker_host() const {
	Target t;
	if (kind != Kind::Container || host.empty()) return t;
	t.kind = Kind::Ssh;
	t.host = host;
	t.user = user;
	t.port = port;
	return t;
}

std::string Target::label() const {
	switch (kind) {
	case Kind::Local: return "Local";
	case Kind::Wsl: return "WSL: " + distro;
	case Kind::Ssh: {
		std::string l = "SSH: ";
		if (!user.empty()) l += user + "@";
		l += host;
		if (port > 0) l += ":" + std::to_string(port);
		return l;
	}
	case Kind::Container: return "Container: " + container + (host.empty() ? std::string() : " on " + host);
	}
	return {};
}

std::string Target::ssh_destination() const { return user.empty() ? host : user + "@" + host; }

std::optional<Target> Target::parse(std::string_view text) {
	text = trim(text);
	Target t;
	if (text.empty()) return std::nullopt;
	if (iequals(text, "local")) return t;
	if (text.size() > 4 && iequals(text.substr(0, 4), kWsl)) {
		std::string_view d = text.substr(4);
		while (!d.empty() && d.front() == '/') d.remove_prefix(1);
		d = d.substr(0, d.find('/'));
		if (!safe_word(d)) return std::nullopt;
		t.kind = Kind::Wsl;
		t.distro = std::string(d);
		return t;
	}
	if (text.size() > 4 && iequals(text.substr(0, 4), kCtr)) {
		// ctr://<container>[@<ssh authority>]
		std::string_view a = text.substr(4);
		while (!a.empty() && a.front() == '/') a.remove_prefix(1);
		a = a.substr(0, a.find('/'));
		const size_t at = a.find('@');
		const std::string_view name = a.substr(0, at);
		if (!safe_word(name) || name.find(':') != std::string_view::npos) return std::nullopt;
		if (at != std::string_view::npos) {
			std::optional<Target> via = parse(a.substr(at + 1));
			if (!via || via->kind != Kind::Ssh) return std::nullopt;
			t = *via;
		}
		t.kind = Kind::Container;
		t.container = std::string(name);
		return t;
	}
	if (text.size() > 4 && iequals(text.substr(0, 4), kSsh)) {
		text.remove_prefix(4);
		while (!text.empty() && text.front() == '/') text.remove_prefix(1);
		text = text.substr(0, text.find('/'));
	}
	t.kind = Kind::Ssh;
	if (const size_t at = text.rfind('@'); at != std::string_view::npos) {
		t.user = std::string(text.substr(0, at));
		text.remove_prefix(at + 1);
		if (!safe_word(t.user) || t.user.find('@') != std::string::npos) return std::nullopt;
	}
	std::string_view host = text, port;
	if (!text.empty() && text.front() == '[') { // [::1]:22
		const size_t close = text.find(']');
		if (close == std::string_view::npos) return std::nullopt;
		host = text.substr(1, close - 1);
		const std::string_view rest = text.substr(close + 1);
		if (!rest.empty()) {
			if (rest.front() != ':') return std::nullopt;
			port = rest.substr(1);
		}
	} else if (const size_t colon = text.find(':'); colon != std::string_view::npos) {
		if (text.find(':', colon + 1) == std::string_view::npos) {
			host = text.substr(0, colon);
			port = text.substr(colon + 1);
		}
	}
	if (!port.empty()) {
		int p = 0;
		for (char c : port) {
			if (!std::isdigit(static_cast<unsigned char>(c))) return std::nullopt;
			p = p * 10 + (c - '0');
			if (p > 65535) return std::nullopt;
		}
		if (p == 0) return std::nullopt;
		t.port = p;
	}
	if (!safe_word(host) && !(host.find(':') != std::string_view::npos && std::all_of(host.begin(), host.end(), [](char c) {
			return std::isxdigit(static_cast<unsigned char>(c)) || c == ':' || c == '.';
		})))
		return std::nullopt;
	if (host.empty() || host.front() == '-') return std::nullopt;
	t.host = std::string(host);
	return t;
}

// ---- URIs -------------------------------------------------------------------------------------

bool is_uri(std::string_view path) {
	if (path.size() < 5) return false;
	const std::string_view scheme = path.substr(0, 4);
	return (iequals(scheme, kSsh) || iequals(scheme, kWsl) || iequals(scheme, kCtr)) && (path[4] == '/' || path[4] == '\\');
}

bool is_remote_path(const fs::path& path) {
	const auto& native = path.native();
	if (native.size() < 5) return false;
	return is_uri(files::generic(path));
}

std::string normalize_posix(std::string_view path) {
	std::vector<std::string_view> parts;
	size_t start = 0;
	while (start <= path.size()) {
		size_t end = path.find('/', start);
		if (end == std::string_view::npos) end = path.size();
		const std::string_view part = path.substr(start, end - start);
		if (part == "..") {
			if (!parts.empty()) parts.pop_back();
		} else if (!part.empty() && part != ".") {
			parts.push_back(part);
		}
		start = end + 1;
	}
	std::string out;
	for (const auto& p : parts) {
		out += '/';
		out += p;
	}
	return out.empty() ? "/" : out;
}

std::string parent_posix(std::string_view path) {
	const std::string n = normalize_posix(path);
	const size_t slash = n.rfind('/');
	return slash == 0 || slash == std::string::npos ? "/" : n.substr(0, slash);
}

std::string join_posix(std::string_view folder, std::string_view name) {
	if (!name.empty() && name.front() == '/') return normalize_posix(name);
	std::string f(folder);
	if (f.empty() || f.back() != '/') f += '/';
	return normalize_posix(f + std::string(name));
}

std::optional<Split> split(std::string_view uri) {
	if (!is_uri(uri)) return std::nullopt;
	std::string text(uri);
	std::replace(text.begin(), text.end(), '\\', '/');
	std::string_view rest = std::string_view(text).substr(4);
	while (!rest.empty() && rest.front() == '/') rest.remove_prefix(1);
	const size_t slash = rest.find('/');
	const std::string_view authority = rest.substr(0, slash);
	const std::string_view path = slash == std::string_view::npos ? std::string_view("/") : rest.substr(slash);
	std::optional<Target> target = Target::parse(std::string(text.substr(0, 4)) + "//" + std::string(authority));
	if (!target || target->local()) return std::nullopt;
	return Split{ std::move(*target), normalize_posix(path) };
}

std::optional<Split> split_path(const fs::path& uri) { return split(files::generic(uri)); }

std::string join(const Target& target, std::string_view remote_path) {
	if (target.local()) return std::string(remote_path);
	const std::string p = normalize_posix(remote_path);
	return target.key() + (p == "/" ? std::string("/") : p);
}

std::string key_of(std::string_view uri) {
	const std::optional<Split> s = split(uri);
	return s ? s->target.key() : std::string();
}

std::string canonical(std::string_view path) {
	const std::optional<Split> s = split(path);
	return s ? join(s->target, s->path) : std::string(path);
}

// ---- ~/.ssh/config, WSL, platforms -------------------------------------------------------------

std::vector<std::string> ssh_config_hosts(std::string_view text, const fs::path& base) {
	std::vector<std::string> out;
	auto add = [&](std::string_view host) {
		if (host.empty() || host.find_first_of("*?!") != std::string_view::npos || !safe_word(host)) return;
		if (std::find(out.begin(), out.end(), host) == out.end()) out.emplace_back(host);
	};
	auto words = [](std::string_view rest) {
		std::vector<std::string> list;
		size_t i = 0;
		while (i < rest.size()) {
			while (i < rest.size() && (std::isspace(static_cast<unsigned char>(rest[i])) || rest[i] == '=')) ++i;
			if (i >= rest.size()) break;
			std::string word;
			if (rest[i] == '"') {
				const size_t end = rest.find('"', i + 1);
				word = std::string(rest.substr(i + 1, end == std::string_view::npos ? std::string_view::npos : end - i - 1));
				i = end == std::string_view::npos ? rest.size() : end + 1;
			} else {
				const size_t start = i;
				while (i < rest.size() && !std::isspace(static_cast<unsigned char>(rest[i]))) ++i;
				word = std::string(rest.substr(start, i - start));
			}
			list.push_back(std::move(word));
		}
		return list;
	};
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string_view::npos) end = text.size();
		std::string_view line = trim(text.substr(start, end - start));
		start = end + 1;
		if (line.empty() || line.front() == '#') continue;
		size_t k = 0;
		while (k < line.size() && !std::isspace(static_cast<unsigned char>(line[k])) && line[k] != '=') ++k;
		const std::string_view keyword = line.substr(0, k);
		const std::string_view rest = line.substr(k);
		if (iequals(keyword, "Host")) {
			for (const std::string& w : words(rest)) add(w);
		} else if (iequals(keyword, "Include") && !base.empty()) {
			for (const std::string& w : words(rest)) {
				fs::path p = w.rfind("~/", 0) == 0 ? files::home() / w.substr(2) : fs::path(w);
				if (p.is_relative()) p = base / p;
				std::vector<fs::path> files_to_read;
				std::error_code error;
				if (const std::string name = p.filename().string(); name.find('*') != std::string::npos) {
					// "config.d/*": every file of that folder (other patterns are not expanded)
					if (name == "*")
						for (fs::directory_iterator it(p.parent_path(), error), e; !error && it != e; it.increment(error))
							if (it->is_regular_file(error)) files_to_read.push_back(it->path());
					std::sort(files_to_read.begin(), files_to_read.end());
				} else {
					files_to_read.push_back(p);
				}
				for (const fs::path& f : files_to_read) {
					std::string included;
					if (!files::read(f, included)) continue;
					for (const std::string& h : ssh_config_hosts(included, {})) add(h);
				}
			}
		}
	}
	return out;
}

std::vector<std::string> parse_wsl_list(std::string_view raw) {
	std::string text;
	// UTF-16LE (what wsl.exe writes to a pipe): every other byte is 0 for ASCII names
	const bool utf16 = raw.size() >= 2 && (raw.find('\0') != std::string_view::npos);
	if (utf16) {
		for (size_t i = 0; i + 1 < raw.size(); i += 2) {
			const unsigned v = static_cast<unsigned char>(raw[i]) | (static_cast<unsigned>(static_cast<unsigned char>(raw[i + 1])) << 8);
			if (v == 0xFEFF || v == 0) continue;
			if (v < 0x80) text += static_cast<char>(v);
			else if (v < 0x800) {
				text += static_cast<char>(0xC0 | (v >> 6));
				text += static_cast<char>(0x80 | (v & 0x3F));
			} else {
				text += static_cast<char>(0xE0 | (v >> 12));
				text += static_cast<char>(0x80 | ((v >> 6) & 0x3F));
				text += static_cast<char>(0x80 | (v & 0x3F));
			}
		}
	} else {
		text = std::string(raw);
		if (text.rfind("\xEF\xBB\xBF", 0) == 0) text.erase(0, 3);
	}
	std::vector<std::string> out;
	size_t start = 0;
	while (start < text.size()) {
		size_t end = text.find('\n', start);
		if (end == std::string::npos) end = text.size();
		const std::string_view name = trim(std::string_view(text).substr(start, end - start));
		start = end + 1;
		// Docker Desktop's own distributions are not places to work in
		if (name.empty() || name.rfind("docker-desktop", 0) == 0 || !safe_word(name)) continue;
		if (std::find(out.begin(), out.end(), name) == out.end()) out.emplace_back(name);
	}
	return out;
}

std::string platform_id(std::string_view s, std::string_view m) {
	s = trim(s);
	m = trim(m);
	std::string os, arch;
	if (iequals(s, "Linux")) os = "linux";
	else if (iequals(s, "Darwin")) os = "darwin";
	else if (iequals(s, "FreeBSD")) os = "freebsd";
	if (iequals(m, "x86_64") || iequals(m, "amd64")) arch = "x86_64";
	else if (iequals(m, "aarch64") || iequals(m, "arm64")) arch = "arm64";
	if (os.empty() || arch.empty()) return {};
	return os + "-" + arch;
}

std::string local_platform_id() {
#if defined(__APPLE__)
	const char* os = "darwin";
#elif defined(__linux__)
	const char* os = "linux";
#elif defined(_WIN32)
	const char* os = "windows";
#else
	const char* os = "unknown";
#endif
#if defined(__x86_64__) || defined(_M_X64)
	const char* arch = "x86_64";
#elif defined(__aarch64__) || defined(_M_ARM64)
	const char* arch = "arm64";
#else
	const char* arch = "unknown";
#endif
	return std::string(os) + "-" + arch;
}

// ---- recent hosts -----------------------------------------------------------------------------

const RecentHost* RecentHosts::find(std::string_view key) const {
	for (const RecentHost& h : hosts_)
		if (h.target == key) return &h;
	return nullptr;
}

void RecentHosts::touch(const Target& target, std::string_view folder, int64_t now) {
	if (target.local()) return;
	const std::string key = target.key();
	RecentHost entry;
	if (auto it = std::find_if(hosts_.begin(), hosts_.end(), [&](const RecentHost& h) { return h.target == key; }); it != hosts_.end()) {
		entry = std::move(*it);
		hosts_.erase(it);
	}
	entry.target = key;
	entry.last = now;
	if (!folder.empty()) {
		const std::string f = normalize_posix(folder);
		std::erase(entry.folders, f);
		entry.folders.insert(entry.folders.begin(), f);
		if (entry.folders.size() > kMaxFolders) entry.folders.resize(kMaxFolders);
	}
	hosts_.insert(hosts_.begin(), std::move(entry));
	if (hosts_.size() > kMaxHosts) hosts_.resize(kMaxHosts);
}

void RecentHosts::forget(std::string_view key) {
	std::erase_if(hosts_, [&](const RecentHost& h) { return h.target == key; });
}

Json RecentHosts::to_json() const {
	Json hosts = Json::array();
	for (const RecentHost& h : hosts_) {
		Json folders = Json::array();
		for (const std::string& f : h.folders) folders.push(Json(f));
		hosts.push(Json::object({ { "target", h.target }, { "last", static_cast<long long>(h.last) }, { "folders", std::move(folders) } }));
	}
	return Json::object({ { "hosts", std::move(hosts) } });
}

RecentHosts RecentHosts::from_json(const Json& json) {
	RecentHosts out;
	for (const Json& h : json["hosts"].items()) {
		const std::optional<Target> t = Target::parse(h["target"].as_string());
		if (!t || t->local()) continue;
		RecentHost r;
		r.target = t->key();
		r.last = static_cast<int64_t>(h["last"].as_number());
		for (const Json& f : h["folders"].items())
			if (f.is_string() && !f.as_string().empty()) r.folders.push_back(normalize_posix(f.as_string()));
		if (!out.find(r.target)) out.hosts_.push_back(std::move(r));
	}
	return out;
}

bool RecentHosts::load(const fs::path& file) {
	std::string text;
	if (!files::read(file, text)) return false;
	const std::optional<Json> json = Json::parse(text);
	if (!json) return false;
	*this = from_json(*json);
	return true;
}

bool RecentHosts::save(const fs::path& file) const {
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	return files::write(file, to_json().dump() + "\n");
}

} // namespace ed::remote
