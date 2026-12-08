#include "core/scrub.hpp"

#include <array>
#include <cctype>
#include <vector>

namespace ed::scrub {

namespace {

std::string& home_storage() {
	static std::string h;
	return h;
}
// other spellings of the home (its real path: /private/tmp/... for /tmp/..., a symlinked home)
std::vector<std::string>& aliases() {
	static std::vector<std::string> a;
	return a;
}

bool alnum(char c) { return std::isalnum(static_cast<unsigned char>(c)) != 0; }
bool token_char(char c) { return alnum(c) || c == '_' || c == '-'; }
char lower(char c) { return static_cast<char>(std::tolower(static_cast<unsigned char>(c))); }

bool iequals(std::string_view a, std::string_view b) {
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); ++i)
		if (lower(a[i]) != lower(b[i])) return false;
	return true;
}

bool iends_with(std::string_view s, std::string_view end) { return s.size() >= end.size() && iequals(s.substr(s.size() - end.size()), end); }

// a character that cannot be part of a user name in a path
bool name_end(char c) {
	return c == '/' || c == '\\' || c == '"' || c == '\'' || c == ':' || c == ')' || c == '(' || c == '<' || c == '>' || c == ',' ||
		c == ';' || c == '`' || std::isspace(static_cast<unsigned char>(c));
}

// `home` (either slash) replaced by "~" where it is a whole path prefix
std::string replace_home(std::string_view text, std::string_view home) {
	while (home.size() > 1 && (home.back() == '/' || home.back() == '\\')) home.remove_suffix(1);
	if (home.size() < 2) return std::string(text);
	std::string out;
	out.reserve(text.size());
	size_t i = 0;
	while (i < text.size()) {
		bool match = i + home.size() <= text.size();
		for (size_t k = 0; match && k < home.size(); ++k) {
			const char a = text[i + k], b = home[k];
			const bool slash_a = a == '/' || a == '\\', slash_b = b == '/' || b == '\\';
			if (slash_a && slash_b) continue;
#ifdef _WIN32
			if (lower(a) != lower(b)) match = false;
#else
			if (a != b && !(k < 2 && lower(a) == lower(b) && home.size() > 1 && home[1] == ':')) match = false;
#endif
		}
		// a whole folder: /Users/bob, not /Users/bobby
		if (match && i + home.size() < text.size() && !name_end(text[i + home.size()])) match = false;
		if (match) {
			out += '~';
			i += home.size();
		} else {
			out += text[i++];
		}
	}
	return out;
}

// "/Users/<name>", "/home/<name>", "C:\Users\<name>", "C:/Users/<name>" -> "~"
std::string replace_generic_homes(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	size_t i = 0;
	while (i < text.size()) {
		size_t prefix = 0;
		const char before = i == 0 ? '\0' : text[i - 1];
		const bool boundary = i == 0 || !alnum(before);
		if (boundary && text[i] == '/') {
			if (text.substr(i, 7) == "/Users/") prefix = 7;
			else if (text.substr(i, 6) == "/home/") prefix = 6;
		} else if (boundary && i + 9 <= text.size() && std::isalpha(static_cast<unsigned char>(text[i])) && text[i + 1] == ':' &&
			(text[i + 2] == '\\' || text[i + 2] == '/') && iequals(text.substr(i + 3, 5), "users") && (text[i + 8] == '\\' || text[i + 8] == '/')) {
			prefix = 9;
		}
		if (prefix) {
			size_t end = i + prefix;
			while (end < text.size() && !name_end(text[end])) ++end;
			const std::string_view name = text.substr(i + prefix, end - i - prefix);
			if (!name.empty() && name != "~" && name != "Shared" && name != "Public" && name != "Default") {
				out += '~';
				i = end;
				continue;
			}
		}
		out += text[i++];
	}
	return out;
}

struct Prefix {
	std::string_view text;
	size_t min_tail;
	bool dots; // JWT: header.payload.signature
};

constexpr std::array<Prefix, 20> kPrefixes = { {
	{ "github_pat_", 20, false }, { "glpat-", 16, false }, { "gldt-", 16, false }, { "glptt-", 16, false }, { "glrt-", 16, false },
	{ "glsoat-", 16, false }, { "ghp_", 20, false }, { "gho_", 20, false }, { "ghu_", 20, false }, { "ghs_", 20, false },
	{ "ghr_", 20, false }, { "sk-ant-", 16, false }, { "sk-", 20, false }, { "xoxb-", 10, false }, { "xoxp-", 10, false },
	{ "xoxa-", 10, false }, { "xoxs-", 10, false }, { "AKIA", 16, false }, { "AIza", 30, false }, { "eyJ", 20, true },
} };

// the ends of a key whose value is a secret ("GITLAB_TOKEN", "api_key", "password")
constexpr std::array<std::string_view, 15> kSecretKeys = { "token", "secret", "password", "passwd", "pwd", "apikey", "api_key",
	"api-key", "access_key", "private_key", "authorization", "auth", "credentials", "cookie", "session_key" };

bool value_end(char c) {
	return std::isspace(static_cast<unsigned char>(c)) || c == '"' || c == '\'' || c == '&' || c == ',' || c == ';' || c == '}' || c == ')' ||
		c == ']' || c == '`';
}

std::string redact_tokens(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	size_t i = 0;
	while (i < text.size()) {
		const bool boundary = i == 0 || !token_char(text[i - 1]);
		if (boundary && alnum(text[i])) {
			// a known token prefix
			bool done = false;
			for (const Prefix& p : kPrefixes) {
				if (text.substr(i, p.text.size()) != p.text) continue;
				size_t end = i + p.text.size();
				while (end < text.size() && (token_char(text[end]) || (p.dots && text[end] == '.'))) ++end;
				if (end - i - p.text.size() < p.min_tail) continue;
				out += p.text;
				out += "[redacted]";
				i = end;
				done = true;
				break;
			}
			if (done) continue;
			// a word: "Bearer x", or a key whose value follows (key=value, key: value, "key": "value")
			size_t end = i;
			while (end < text.size() && token_char(text[end])) ++end;
			const std::string_view word = text.substr(i, end - i);
			if (iequals(word, "bearer") || iequals(word, "basic")) {
				size_t v = end;
				while (v < text.size() && text[v] == ' ') ++v;
				size_t ve = v;
				while (ve < text.size() && !value_end(text[ve])) ++ve;
				if (v > end && ve - v >= 8) {
					out += word;
					out += " [redacted]";
					i = ve;
					continue;
				}
			}
			bool secret_key = false;
			for (std::string_view k : kSecretKeys)
				if (iends_with(word, k)) secret_key = true;
			if (secret_key) {
				size_t v = end;
				if (v < text.size() && (text[v] == '"' || text[v] == '\'')) ++v;
				while (v < text.size() && text[v] == ' ') ++v;
				if (v < text.size() && (text[v] == '=' || text[v] == ':')) {
					++v;
					while (v < text.size() && text[v] == ' ') ++v;
					size_t vs = v;
					if (vs < text.size() && (text[vs] == '"' || text[vs] == '\'')) ++vs;
					size_t ve = vs;
					while (ve < text.size() && !value_end(text[ve])) ++ve;
					// "Authorization: Bearer x": the scheme and its token
					if (iequals(text.substr(vs, ve - vs), "bearer") || iequals(text.substr(vs, ve - vs), "basic")) {
						while (ve < text.size() && text[ve] == ' ') ++ve;
						while (ve < text.size() && !value_end(text[ve])) ++ve;
					}
					const std::string_view value = text.substr(vs, ve - vs);
					if (!value.empty() && value != "[redacted]" && value != "null" && value != "true" && value != "false") {
						out += text.substr(i, vs - i);
						out += "[redacted]";
						i = ve;
						continue;
					}
				}
			}
			out += word;
			i = end;
			continue;
		}
		out += text[i++];
	}
	return out;
}

bool email_local(char c) { return alnum(c) || c == '.' || c == '_' || c == '%' || c == '+' || c == '-'; }
bool email_domain(char c) { return alnum(c) || c == '.' || c == '-'; }

std::string redact_emails(std::string_view text) {
	if (text.find('@') == std::string_view::npos) return std::string(text);
	std::string out;
	out.reserve(text.size());
	size_t copied = 0;
	for (size_t at = text.find('@'); at != std::string_view::npos; at = text.find('@', at + 1)) {
		if (at < copied) continue;
		size_t start = at;
		while (start > copied && email_local(text[start - 1])) --start;
		size_t end = at + 1;
		while (end < text.size() && email_domain(text[end])) ++end;
		while (end > at + 1 && (text[end - 1] == '.' || text[end - 1] == '-')) --end; // "a@b.com." ends a sentence
		if (start == at || end == at + 1) continue;
		const std::string_view domain = text.substr(at + 1, end - at - 1);
		const size_t dot = domain.rfind('.');
		if (dot == std::string_view::npos || dot == 0 || domain.size() - dot - 1 < 2) continue;
		bool alpha_tld = true;
		for (char c : domain.substr(dot + 1))
			if (!std::isalpha(static_cast<unsigned char>(c))) alpha_tld = false;
		if (!alpha_tld) continue;
		out += text.substr(copied, start - copied);
		out += "<email>";
		copied = end;
	}
	out += text.substr(copied);
	return out;
}

} // namespace

void set_home(std::string home) {
	home_storage() = std::move(home);
	aliases().clear();
}
void add_home_alias(std::string alias) {
	if (!alias.empty() && alias != home_storage()) aliases().push_back(std::move(alias));
}
const std::string& home() { return home_storage(); }

std::string paths(std::string_view text, std::string_view home) {
	const bool stored = home.empty();
	if (stored) home = home_storage();
	std::string out = home.empty() ? std::string(text) : replace_home(text, home);
	if (stored)
		for (const std::string& alias : aliases()) out = replace_home(out, alias);
	return replace_generic_homes(out);
}

std::string secrets(std::string_view text) { return redact_emails(redact_tokens(text)); }

std::string all(std::string_view text, std::string_view home) { return secrets(paths(text, home)); }

} // namespace ed::scrub
