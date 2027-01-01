#include "browser/links.hpp"

#include <algorithm>
#include <cctype>
#include <regex>

namespace ed::browser {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

// host and port of an http(s) URL
bool split_url(std::string_view url, std::string& scheme, std::string& host, int& port, size_t& path_at) {
	const size_t sep = url.find("://");
	if (sep == std::string_view::npos) return false;
	scheme = lower(url.substr(0, sep));
	if (scheme != "http" && scheme != "https") return false;
	size_t start = sep + 3;
	size_t end = url.find_first_of("/?#", start);
	if (end == std::string_view::npos) end = url.size();
	std::string_view authority = url.substr(start, end - start);
	if (const size_t at = authority.rfind('@'); at != std::string_view::npos) authority = authority.substr(at + 1);
	port = scheme == "https" ? 443 : 80;
	if (!authority.empty() && authority.front() == '[') {
		const size_t close = authority.find(']');
		if (close == std::string_view::npos) return false;
		host = lower(authority.substr(1, close - 1));
		if (close + 2 < authority.size() + 1 && close + 1 < authority.size() && authority[close + 1] == ':') port = std::atoi(std::string(authority.substr(close + 2)).c_str());
	} else if (const size_t colon = authority.rfind(':'); colon != std::string_view::npos) {
		host = lower(authority.substr(0, colon));
		port = std::atoi(std::string(authority.substr(colon + 1)).c_str());
	} else {
		host = lower(authority);
	}
	path_at = end;
	return !host.empty();
}

LinkHandler& handler() {
	static LinkHandler h;
	return h;
}

std::string strip_for_match(std::string_view url) {
	std::string s = lower(url);
	for (const char* p : { "https://", "http://" })
		if (s.starts_with(p)) s = s.substr(std::char_traits<char>::length(p));
	if (s.starts_with("www.")) s = s.substr(4);
	return s;
}

} // namespace

LinkMode link_mode_from(std::string_view name) {
	if (name == "internal") return LinkMode::Internal;
	if (name == "external") return LinkMode::External;
	return LinkMode::Auto;
}

const char* link_mode_name(LinkMode mode) {
	switch (mode) {
	case LinkMode::Internal: return "internal";
	case LinkMode::External: return "external";
	default: return "auto";
	}
}

bool is_web_url(std::string_view url) {
	const std::string l = lower(url.substr(0, 8));
	return l.starts_with("http://") || l.starts_with("https://");
}

bool is_local_url(std::string_view url) {
	std::string scheme, host;
	int port = 0;
	size_t path = 0;
	if (!split_url(url, scheme, host, port, path)) return false;
	return host == "localhost" || host == "127.0.0.1" || host == "::1" || host == "0.0.0.0" || host.ends_with(".localhost");
}

int local_port(std::string_view url) {
	std::string scheme, host;
	int port = 0;
	size_t path = 0;
	if (!is_local_url(url) || !split_url(url, scheme, host, port, path)) return 0;
	return port;
}

LinkTarget route_link(std::string_view url, LinkMode mode, bool mod_click) {
	if (!is_web_url(url)) return LinkTarget::External;
	bool inside = mode == LinkMode::Internal || (mode == LinkMode::Auto && is_local_url(url));
	if (mod_click) inside = !inside;
	return inside ? LinkTarget::Internal : LinkTarget::External;
}

std::vector<std::string> default_external_sites() { return { "claude.ai", "claude.site" }; }

std::string normalize_site(std::string_view text) {
	std::string s = lower(text);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(0, 1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
	if (const size_t sep = s.find("://"); sep != std::string::npos) s = s.substr(sep + 3);
	if (const size_t end = s.find_first_of("/?#"); end != std::string::npos) s.resize(end);
	if (const size_t at = s.rfind('@'); at != std::string::npos) s = s.substr(at + 1);
	if (const size_t colon = s.find(':'); colon != std::string::npos) s.resize(colon);
	for (const char* prefix : { "*.", ".", "www." })
		if (s.starts_with(prefix)) s = s.substr(std::char_traits<char>::length(prefix));
	while (s.ends_with('.')) s.pop_back();
	for (char c : s)
		if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '.') return {};
	return s;
}

std::string url_host(std::string_view url) {
	std::string scheme, host;
	int port = 0;
	size_t path = 0;
	return split_url(url, scheme, host, port, path) ? host : std::string();
}

bool matches_site(std::string_view url, const std::vector<std::string>& sites) {
	const std::string host = url_host(url);
	if (host.empty()) return false;
	for (const std::string& raw : sites) {
		const std::string site = normalize_site(raw);
		if (site.empty()) continue;
		if (host == site || (host.size() > site.size() && host.ends_with(site) && host[host.size() - site.size() - 1] == '.')) return true;
	}
	return false;
}

bool is_public_artifact(std::string_view url) {
	std::string scheme, host;
	int port = 0;
	size_t path = 0;
	if (!split_url(url, scheme, host, port, path) || path >= url.size()) return false;
	const std::string_view rest = url.substr(path);
	if (host == "claude.ai" || host == "www.claude.ai") return rest.starts_with("/public/artifacts/");
	if (host == "claude.site" || host.ends_with(".claude.site")) return rest.starts_with("/artifacts/");
	return false;
}

LinkTarget route_link(std::string_view url, LinkMode mode, bool mod_click, const std::vector<std::string>& external_sites) {
	if (is_web_url(url) && matches_site(url, external_sites) && !is_public_artifact(url)) return mod_click ? LinkTarget::Internal : LinkTarget::External;
	return route_link(url, mode, mod_click);
}

bool is_challenge_page(std::string_view title, std::string_view url) {
	std::string t = lower(title);
	if (t.starts_with("attention required!") && t.find("cloudflare") != std::string::npos) return true;
	// the title without its dots ("Just a moment..." / "Just a moment…")
	for (bool trimmed = true; trimmed;) {
		trimmed = false;
		for (std::string_view tail : { ".", "\xE2\x80\xA6", "!", " " })
			if (t.ends_with(tail)) {
				t.resize(t.size() - tail.size());
				trimmed = true;
			}
	}
	// Cloudflare's titles (the interstitial, its challenge's heading) and a few translations
	static const char* kTitles[] = { "just a moment", "verify you are human", "checking your browser", "checking if the site connection is secure",
		"um momento", "un momento", "un instant", "einen moment", "\xE8\xAF\xB7\xE7\xA8\x8D\xE5\x80\x99" };
	for (const char* k : kTitles)
		if (t == k) return true;
	const std::string u = lower(url);
	return u.find("__cf_chl_") != std::string::npos || u.find("/cdn-cgi/challenge-platform/") != std::string::npos ||
		u.find("challenges.cloudflare.com") != std::string::npos;
}

std::string dev_server_url(std::string_view line) {
	static const std::regex kUrl(R"(https?://(?:localhost|127\.0\.0\.1|0\.0\.0\.0|\[::1?\]|[a-z0-9-]+\.localhost)(?::\d{2,5})?(?:/[^\s'"<>)\]]*)?)", std::regex::icase);
	static const std::regex kTomcat(R"((?:Tomcat|Netty|Jetty|Undertow|server) started on port\(?s?\)?:?\s*(\d{2,5}))", std::regex::icase);
	const std::string s(line);
	// a network address ("Network: http://192.168...") is not the one to open
	const std::string l = lower(s);
	std::smatch m;
	if (std::regex_search(s, m, kUrl)) {
		std::string url = m[0].str();
		while (!url.empty() && (url.back() == '.' || url.back() == ',' || url.back() == '*')) url.pop_back();
		// 0.0.0.0 is where it listens, localhost is where to go
		if (const size_t at = url.find("0.0.0.0"); at != std::string::npos) url.replace(at, 7, "localhost");
		return url;
	}
	if (std::regex_search(s, m, kTomcat)) return "http://localhost:" + m[1].str();
	(void)l;
	return {};
}

std::string rewrite_forwarded(std::string_view url, const std::vector<std::pair<int, int>>& forwards) {
	std::string scheme, host;
	int port = 0;
	size_t path = 0;
	if (!is_local_url(url) || !split_url(url, scheme, host, port, path)) return std::string(url);
	for (const auto& [remote, local] : forwards) {
		if (remote != port || local <= 0) continue;
		return scheme + "://localhost:" + std::to_string(local) + std::string(url.substr(path));
	}
	return std::string(url);
}

std::string normalize_typed_url(std::string_view text) {
	std::string s(text);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(0, 1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
	if (s.empty()) return "about:blank";
	const std::string l = lower(s);
	if (l.find("://") != std::string::npos || l.starts_with("about:") || l.starts_with("data:") || l.starts_with("file:")) return s;
	static const std::regex kLocal(R"(^(localhost|127\.0\.0\.1|0\.0\.0\.0|\[::1\])(:\d+)?(/.*)?$)", std::regex::icase);
	static const std::regex kPort(R"(^:(\d{2,5})(/.*)?$)");
	if (std::regex_match(s, kLocal)) return "http://" + s;
	if (std::smatch m; std::regex_match(s, m, kPort)) return "http://localhost:" + m[1].str() + m[2].str();
	const bool spaces = s.find(' ') != std::string::npos;
	static const std::regex kHost(R"(^[a-z0-9-]+(\.[a-z0-9-]+)+(:\d+)?(/.*)?$)", std::regex::icase);
	if (!spaces && std::regex_match(s, kHost)) return "https://" + s;
	std::string q;
	for (unsigned char c : s) {
		if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') q.push_back(static_cast<char>(c));
		else if (c == ' ') q.push_back('+');
		else {
			static const char* hex = "0123456789ABCDEF";
			q += '%';
			q += hex[c >> 4];
			q += hex[c & 15];
		}
	}
	return "https://duckduckgo.com/?q=" + q;
}

std::vector<std::string> complete_url(const std::vector<std::string>& history, std::string_view typed, size_t max) {
	std::vector<std::string> prefix, inside;
	const std::string t = strip_for_match(typed);
	if (t.empty()) return {};
	for (const std::string& h : history) {
		const std::string s = strip_for_match(h);
		if (s.starts_with(t)) prefix.push_back(h);
		else if (s.find(t) != std::string::npos) inside.push_back(h);
	}
	for (std::string& h : inside) prefix.push_back(std::move(h));
	if (prefix.size() > max) prefix.resize(max);
	return prefix;
}

void set_link_handler(LinkHandler h) { handler() = std::move(h); }

bool open_link(const std::string& url, bool mod_click) {
	const LinkHandler& h = handler();
	return h && h(url, mod_click);
}

} // namespace ed::browser
