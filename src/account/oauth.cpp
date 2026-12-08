#include "account/oauth.hpp"

#include "account/crypto.hpp"

#include <cctype>
#include <format>

namespace ed::account {

namespace {

bool unreserved(unsigned char c) {
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~';
}

int hex_value(char c) {
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

std::string html_escape(std::string_view text) {
	std::string out;
	for (char c : text) {
		switch (c) {
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '&': out += "&amp;"; break;
		case '"': out += "&quot;"; break;
		default: out += c;
		}
	}
	return out;
}

} // namespace

std::string url_encode(std::string_view text) {
	static constexpr char digits[] = "0123456789ABCDEF";
	std::string out;
	for (unsigned char c : text) {
		if (unreserved(c)) out += static_cast<char>(c);
		else {
			out += '%';
			out += digits[c >> 4];
			out += digits[c & 15];
		}
	}
	return out;
}

std::string url_decode(std::string_view text) {
	std::string out;
	for (size_t i = 0; i < text.size(); ++i) {
		const char c = text[i];
		if (c == '+') out += ' ';
		else if (c == '%' && i + 2 < text.size() && hex_value(text[i + 1]) >= 0 && hex_value(text[i + 2]) >= 0) {
			out += static_cast<char>(hex_value(text[i + 1]) * 16 + hex_value(text[i + 2]));
			i += 2;
		} else out += c;
	}
	return out;
}

std::map<std::string, std::string> parse_query(std::string_view query) {
	std::map<std::string, std::string> out;
	if (!query.empty() && query.front() == '?') query.remove_prefix(1);
	if (const size_t hash = query.find('#'); hash != std::string_view::npos) query = query.substr(0, hash);
	while (!query.empty()) {
		const size_t amp = query.find('&');
		const std::string_view pair = query.substr(0, amp);
		query = amp == std::string_view::npos ? std::string_view() : query.substr(amp + 1);
		if (pair.empty()) continue;
		const size_t eq = pair.find('=');
		std::string key = url_decode(pair.substr(0, eq));
		std::string value = eq == std::string_view::npos ? std::string() : url_decode(pair.substr(eq + 1));
		out.emplace(std::move(key), std::move(value)); // the first one wins
	}
	return out;
}

std::string build_query(const std::map<std::string, std::string>& params) {
	std::string out;
	for (const auto& [k, v] : params) {
		if (!out.empty()) out += '&';
		out += url_encode(k) + "=" + url_encode(v);
	}
	return out;
}

std::string s256_challenge(std::string_view verifier) {
	const auto h = sha256(verifier);
	return base64url_encode(std::string_view(reinterpret_cast<const char*>(h.data()), h.size()));
}

bool valid_verifier(std::string_view verifier) {
	if (verifier.size() < 43 || verifier.size() > 128) return false;
	for (unsigned char c : verifier)
		if (!unreserved(c)) return false;
	return true;
}

Pkce make_pkce() {
	Pkce p;
	p.verifier = random_token(64); // 86 characters
	p.challenge = s256_challenge(p.verifier);
	p.state = random_token(24);
	return p;
}

std::string authorization_url(std::string_view endpoint, std::string_view client_id, std::string_view redirect_uri, std::string_view scope,
	const Pkce& pkce, const std::map<std::string, std::string>& extra) {
	std::map<std::string, std::string> q = extra;
	q["response_type"] = "code";
	q["client_id"] = std::string(client_id);
	q["redirect_uri"] = std::string(redirect_uri);
	if (!scope.empty()) q["scope"] = std::string(scope);
	q["state"] = pkce.state;
	q["code_challenge"] = pkce.challenge;
	q["code_challenge_method"] = "S256";
	return std::string(endpoint) + (std::string_view(endpoint).find('?') == std::string_view::npos ? "?" : "&") + build_query(q);
}

std::optional<Callback> parse_loopback_request(std::string_view request) {
	const size_t eol = request.find_first_of("\r\n");
	const std::string_view line = request.substr(0, eol);
	if (!line.starts_with("GET ")) return std::nullopt;
	const size_t end = line.find(' ', 4);
	if (end == std::string_view::npos) return std::nullopt;
	if (!line.substr(end + 1).starts_with("HTTP/1.")) return std::nullopt;
	const std::string_view target = line.substr(4, end - 4);
	if (target.empty() || target.front() != '/') return std::nullopt;
	Callback c;
	const size_t q = target.find('?');
	c.path = std::string(target.substr(0, q));
	if (q != std::string_view::npos) c.params = parse_query(target.substr(q + 1));
	return c;
}

std::optional<Callback> parse_app_url(std::string_view url, std::string_view scheme) {
	const std::string prefix = std::string(scheme) + "://";
	if (url.size() < prefix.size()) return std::nullopt;
	for (size_t i = 0; i < prefix.size(); ++i)
		if (std::tolower(static_cast<unsigned char>(url[i])) != prefix[i]) return std::nullopt;
	std::string_view rest = url.substr(prefix.size());
	const size_t q = rest.find('?');
	std::string path(rest.substr(0, q));
	while (!path.empty() && path.back() == '/') path.pop_back();
	if (path != "auth" && !path.starts_with("auth/")) return std::nullopt;
	Callback c;
	c.path = path;
	if (q != std::string_view::npos) c.params = parse_query(rest.substr(q + 1));
	return c;
}

bool callback_matches(const Callback& callback, std::string_view expected_state) {
	if (!callback.error().empty() || expected_state.empty()) return false;
	const std::string got = callback.state();
	if (got.size() != expected_state.size()) return false;
	unsigned char diff = 0;
	for (size_t i = 0; i < got.size(); ++i) diff |= static_cast<unsigned char>(got[i] ^ expected_state[i]);
	return diff == 0;
}

std::string email_link_code(std::string_view link) {
	std::string current(link);
	for (int depth = 0; depth < 4; ++depth) {
		const size_t q = current.find('?');
		if (q == std::string::npos) return {};
		const auto params = parse_query(std::string_view(current).substr(q + 1));
		if (const auto it = params.find("oobCode"); it != params.end() && !it->second.empty()) {
			// a link to the reset / verify pages carries an oobCode too: only a sign-in one counts
			const auto mode = params.find("mode");
			if (mode == params.end() || mode->second == "signIn") return it->second;
			return {};
		}
		std::string nested;
		for (const char* key : { "link", "continueUrl", "deep_link_id" })
			if (const auto it = params.find(key); it != params.end() && it->second.find('?') != std::string::npos) {
				nested = it->second;
				break;
			}
		if (nested.empty()) return {};
		current = std::move(nested);
	}
	return {};
}

std::string loopback_response(bool ok, std::string_view message) {
	const std::string body = std::format(
		"<!doctype html><html><head><meta charset=\"utf-8\"><title>Odin</title><style>"
		"body{{font:15px -apple-system,BlinkMacSystemFont,'Segoe UI',sans-serif;display:flex;align-items:center;justify-content:center;"
		"height:90vh;color:#1d1d1f;background:#f5f5f7}}@media(prefers-color-scheme:dark){{body{{color:#f5f5f7;background:#1c1c1e}}}}"
		"div{{text-align:center;max-width:420px}}h1{{font-size:20px;font-weight:600}}</style></head><body><div><h1>{}</h1><p>{}</p></div></body></html>",
		ok ? "Signed in to Odin" : "Sign-in did not complete", html_escape(message));
	return std::format("HTTP/1.1 {}\r\nContent-Type: text/html; charset=utf-8\r\nContent-Length: {}\r\nCache-Control: no-store\r\n"
					   "Referrer-Policy: no-referrer\r\nConnection: close\r\n\r\n{}",
		ok ? "200 OK" : "400 Bad Request", body.size(), body);
}

} // namespace ed::account
