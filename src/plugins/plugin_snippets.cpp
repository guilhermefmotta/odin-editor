#include "plugins/plugin_snippets.hpp"

#include "core/json.hpp"
#include "core/vscode_theme.hpp"

#include <algorithm>
#include <cctype>

namespace ed::plugins {

namespace {

std::string lower(std::string_view s) {
	std::string out(s);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::vector<std::string> split_list(std::string_view text) {
	std::vector<std::string> out;
	size_t start = 0;
	while (start <= text.size()) {
		const size_t comma = text.find(',', start);
		std::string_view part = text.substr(start, comma == std::string_view::npos ? std::string_view::npos : comma - start);
		while (!part.empty() && part.front() == ' ') part.remove_prefix(1);
		while (!part.empty() && part.back() == ' ') part.remove_suffix(1);
		if (!part.empty()) out.emplace_back(part);
		if (comma == std::string_view::npos) break;
		start = comma + 1;
	}
	return out;
}

// VS Code's language ids -> the file extensions of their files, and the editor's names for them
struct LanguageInfo {
	const char* id;
	const char* extensions; // ';'-separated
	const char* names;      // ';'-separated, lower case
};
const LanguageInfo kLanguages[] = {
	{ "c", "c;h", "c" },
	{ "cpp", "cpp;cc;cxx;hpp;hh;hxx;h;ipp;inl", "c++;cpp" },
	{ "csharp", "cs", "c#;csharp" },
	{ "go", "go", "go" },
	{ "rust", "rs", "rust" },
	{ "python", "py;pyw;pyi", "python" },
	{ "javascript", "js;mjs;cjs", "javascript" },
	{ "javascriptreact", "jsx", "javascript;jsx" },
	{ "typescript", "ts;mts;cts", "typescript" },
	{ "typescriptreact", "tsx", "typescript;tsx" },
	{ "java", "java", "java" },
	{ "kotlin", "kt;kts", "kotlin" },
	{ "swift", "swift", "swift" },
	{ "dart", "dart", "dart" },
	{ "php", "php;phtml", "php" },
	{ "ruby", "rb;rake;gemspec", "ruby" },
	{ "lua", "lua", "lua" },
	{ "shellscript", "sh;bash;zsh", "shell;bash" },
	{ "powershell", "ps1;psm1", "powershell" },
	{ "bat", "bat;cmd", "batch" },
	{ "sql", "sql", "sql" },
	{ "toml", "toml", "toml" },
	{ "yaml", "yml;yaml", "yaml" },
	{ "json", "json", "json" },
	{ "jsonc", "jsonc", "json" },
	{ "markdown", "md;markdown", "markdown" },
	{ "html", "html;htm", "html" },
	{ "css", "css", "css" },
	{ "scss", "scss", "scss" },
	{ "xml", "xml", "xml" },
	{ "odin", "odin", "odin" },
	{ "zig", "zig", "zig" },
	{ "glsl", "glsl;vert;frag;comp", "glsl" },
	{ "dockerfile", "dockerfile", "dockerfile" },
	{ "makefile", "mk", "makefile" },
};

bool in_list(std::string_view list, std::string_view item) {
	size_t start = 0;
	while (start <= list.size()) {
		const size_t semi = list.find(';', start);
		if (list.substr(start, semi == std::string_view::npos ? std::string_view::npos : semi - start) == item) return true;
		if (semi == std::string_view::npos) break;
		start = semi + 1;
	}
	return false;
}

class Expander {
public:
	Expander(std::string_view body, const std::function<std::string(std::string_view)>& variable) : s_(body), variable_(variable) {}

	Expansion run() {
		std::string text = until(std::string_view::npos);
		Expansion e;
		e.text = std::move(text);
		e.caret = final_ != std::string::npos ? final_ : first_ != std::string::npos ? first_ : e.text.size();
		return e;
	}

private:
	std::string_view s_;
	size_t i_ = 0;
	const std::function<std::string(std::string_view)>& variable_;
	size_t final_ = std::string::npos; // where $0 is
	size_t first_ = std::string::npos; // where the lowest tabstop is
	int first_n_ = 1 << 30;
	size_t base_ = 0; // the output's offset of the text being built (nested placeholders)

	void tabstop(int n, size_t at) {
		if (n == 0) {
			if (final_ == std::string::npos) final_ = at;
		} else if (n < first_n_) {
			first_n_ = n;
			first_ = at;
		}
	}

	// the text up to `stop` ('}' inside a placeholder; npos the end)
	std::string until(size_t stop_char) {
		std::string out;
		while (i_ < s_.size()) {
			const char c = s_[i_];
			if (stop_char != std::string_view::npos && c == static_cast<char>(stop_char)) return out;
			if (c == '\\' && i_ + 1 < s_.size() && (s_[i_ + 1] == '$' || s_[i_ + 1] == '}' || s_[i_ + 1] == '\\' || s_[i_ + 1] == ',' || s_[i_ + 1] == '|')) {
				out += s_[i_ + 1];
				i_ += 2;
				continue;
			}
			if (c == '$') {
				dollar(out);
				continue;
			}
			out += c;
			++i_;
		}
		return out;
	}

	static bool var_char(char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; }

	void dollar(std::string& out) {
		++i_; // '$'
		if (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) {
			int n = 0;
			while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) n = n * 10 + (s_[i_++] - '0');
			tabstop(n, base_ + out.size());
			return;
		}
		if (i_ < s_.size() && (std::isalpha(static_cast<unsigned char>(s_[i_])) || s_[i_] == '_')) {
			const size_t start = i_;
			while (i_ < s_.size() && var_char(s_[i_])) ++i_;
			out += value_of(s_.substr(start, i_ - start), {});
			return;
		}
		if (i_ < s_.size() && s_[i_] == '{') {
			++i_;
			braced(out);
			return;
		}
		out += '$'; // a lone dollar
	}

	void braced(std::string& out) {
		if (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) {
			int n = 0;
			while (i_ < s_.size() && std::isdigit(static_cast<unsigned char>(s_[i_]))) n = n * 10 + (s_[i_++] - '0');
			const size_t at = base_ + out.size();
			tabstop(n, at);
			if (i_ < s_.size() && s_[i_] == ':') {
				++i_;
				const size_t saved = base_;
				base_ = at;
				out += until('}');
				base_ = saved;
			} else if (i_ < s_.size() && s_[i_] == '|') {
				// a choice: its first option
				++i_;
				std::string first;
				bool done = false;
				while (i_ < s_.size() && !(s_[i_] == '|' && i_ + 1 < s_.size() && s_[i_ + 1] == '}')) {
					if (s_[i_] == '\\' && i_ + 1 < s_.size()) {
						if (!done) first += s_[i_ + 1];
						i_ += 2;
						continue;
					}
					if (s_[i_] == ',') done = true;
					else if (!done) first += s_[i_];
					++i_;
				}
				if (i_ < s_.size()) ++i_; // '|'
				out += first;
			}
			skip_to_close();
			return;
		}
		const size_t start = i_;
		while (i_ < s_.size() && var_char(s_[i_])) ++i_;
		const std::string name(s_.substr(start, i_ - start));
		std::string fallback;
		if (i_ < s_.size() && s_[i_] == ':') {
			++i_;
			const size_t saved = base_;
			base_ = base_ + out.size();
			fallback = until('}');
			base_ = saved;
		} else if (i_ < s_.size() && s_[i_] == '/') {
			// a transform (${VAR/regex/format/flags}): the value as it is
			int slashes = 0;
			while (i_ < s_.size() && !(s_[i_] == '}' && slashes >= 3)) {
				if (s_[i_] == '\\') ++i_;
				else if (s_[i_] == '/') ++slashes;
				++i_;
			}
		}
		skip_to_close();
		out += value_of(name, fallback);
	}

	void skip_to_close() {
		while (i_ < s_.size() && s_[i_] != '}') ++i_;
		if (i_ < s_.size()) ++i_;
	}

	std::string value_of(std::string_view name, const std::string& fallback) {
		std::string v = variable_ ? variable_(name) : std::string();
		return v.empty() ? fallback : v;
	}
};

} // namespace

std::vector<Snippet> parse_snippets(std::string_view jsonc, std::string_view language, std::string* error) {
	std::vector<Snippet> out;
	const auto j = vscode_theme::parse_jsonc(jsonc);
	if (!j || !j->is_object()) {
		if (error) *error = "not a snippets file (a JSON object of name -> { prefix, body })";
		return out;
	}
	for (const auto& [name, v] : j->members()) {
		if (!v.is_object()) continue;
		Snippet s;
		s.name = name;
		if (v["prefix"].is_string()) s.prefixes.push_back(v["prefix"].as_string());
		for (const Json& p : v["prefix"].items())
			if (p.is_string()) s.prefixes.push_back(p.as_string());
		if (v["body"].is_string()) s.body = v["body"].as_string();
		else if (v["body"].is_array()) {
			bool first = true;
			for (const Json& line : v["body"].items()) {
				if (!first) s.body += '\n';
				s.body += line.as_string();
				first = false;
			}
		} else {
			continue; // no body: nothing to insert
		}
		s.description = v["description"].as_string();
		if (!language.empty()) s.languages = split_list(language);
		else if (v["scope"].is_string()) s.languages = split_list(v["scope"].as_string());
		out.push_back(std::move(s));
	}
	return out;
}

Expansion expand_snippet(std::string_view body, const std::function<std::string(std::string_view)>& variable) {
	return Expander(body, variable).run();
}

Expansion indent_snippet(Expansion e, std::string_view indent) {
	if (indent.empty()) return e;
	std::string out;
	size_t caret = e.caret;
	for (size_t i = 0; i < e.text.size(); ++i) {
		out += e.text[i];
		if (e.text[i] == '\n') {
			if (i < e.caret) caret += indent.size();
			out += indent;
		}
	}
	e.text = std::move(out);
	e.caret = caret;
	return e;
}

std::vector<std::string> language_extensions(std::string_view language) {
	std::vector<std::string> out;
	const std::string id = lower(language);
	for (const LanguageInfo& l : kLanguages) {
		if (id != l.id) continue;
		std::string_view list = l.extensions;
		while (!list.empty()) {
			const size_t semi = list.find(';');
			out.emplace_back(list.substr(0, semi));
			list = semi == std::string_view::npos ? std::string_view() : list.substr(semi + 1);
		}
	}
	return out;
}

bool snippet_language_matches(const std::vector<std::string>& languages, std::string_view editor_language, std::string_view extension) {
	if (languages.empty()) return true;
	const std::string name = lower(editor_language), ext = lower(extension.starts_with('.') ? extension.substr(1) : extension);
	for (const std::string& raw : languages) {
		const std::string id = lower(raw);
		if (id.empty() || id == "*" || id == "global") return true;
		if (id == name || (!ext.empty() && id == ext)) return true;
		for (const LanguageInfo& l : kLanguages) {
			if (id != l.id) continue;
			if (!ext.empty() && in_list(l.extensions, ext)) return true;
			if (!name.empty() && in_list(l.names, name)) return true;
		}
	}
	return false;
}

} // namespace ed::plugins
