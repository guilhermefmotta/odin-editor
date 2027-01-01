// graphify's detect() (graphify/detect.py): the corpus under a root. Skips the folders graphify
// always skips (VCS, virtualenvs, dependencies, build output, caches), its large generated files and
// likely secrets, honours .gitignore and .graphifyignore (gitignore syntax: globs, **, anchors,
// trailing '/', '!' negation) in every folder; like the plan asks, vendored folders (vendor/,
// third_party/, Pods/) are skipped too, sorts files into code / documents / papers /
// images, counts words and gives graphify's corpus verdict.
//
// Differences: PDFs and Office files are not converted to count their words (0); the "out" and
// "coverage" folders are skipped only when they hold build or report artefacts graphify also looks
// for (index.html / *.map / lcov.info).
#include "graph/graph.hpp"

#include <algorithm>
#include <cstring>
#include <fstream>
#include <set>
#include <system_error>

namespace ed::graph {
namespace {

namespace fs = std::filesystem;

const std::set<std::string, std::less<>> kCodeExt = { ".py", ".ts", ".tsx", ".mts", ".cts", ".js", ".jsx", ".mjs", ".cjs",
	".ejs", ".ets", ".go", ".rs", ".vb", ".liquid", ".css", ".cbl", ".cob", ".cobol", ".cpy", ".java", ".groovy", ".gradle",
	".cpp", ".cc", ".cxx", ".c", ".h", ".hpp", ".cu", ".cuh", ".metal", ".ino", ".rb", ".rake", ".swift", ".kt", ".kts", ".cs",
	".scala", ".php", ".lua", ".luau", ".toc", ".zig", ".ps1", ".psm1", ".psd1", ".ex", ".exs", ".m", ".mm", ".ml", ".mli",
	".jl", ".vue", ".svelte", ".astro", ".dart", ".v", ".sv", ".svh", ".vh", ".sql", ".r", ".f", ".f90", ".f95", ".f03",
	".f08", ".pas", ".pp", ".dpr", ".dpk", ".lpr", ".inc", ".dfm", ".lfm", ".lpk", ".sh", ".bash", ".zsh", ".json", ".yaml",
	".yml", ".tf", ".tfvars", ".hcl", ".sln", ".slnx", ".csproj", ".fsproj", ".vbproj", ".xaml", ".razor", ".cshtml", ".cls",
	".trigger", ".lisp", ".cl", ".lsp", ".asd", ".robot", ".resource", ".sol", ".erl", ".hrl", ".escript", ".hh", ".hxx" };
const std::set<std::string, std::less<>> kDocExt = { ".md", ".mdx", ".qmd", ".skill", ".txt", ".rst", ".html", ".j2", ".jinja",
	".jinja2", ".tpl" };
const std::set<std::string, std::less<>> kImageExt = { ".png", ".jpg", ".jpeg", ".gif", ".webp", ".svg" };

const std::set<std::string, std::less<>> kSkipDirs = { "venv", ".venv", "node_modules", "__pycache__", ".git", "dist",
	"build", "target", "site-packages", "lib64", ".pytest_cache", ".mypy_cache", ".ruff_cache", ".tox", ".nox", ".eggs",
	"graphify-out", "lcov-report", "visual-tests", "visual-test", "__snapshots__", "storybook-static", "dist-protected",
	".next", ".nuxt", ".turbo", ".angular", ".idea", ".cache", ".parcel-cache", ".svelte-kit", ".terraform", ".serverless",
	".graphify", ".obsidian", ".smart-env", ".worktrees", ".hg", ".svn", "vendor", "third_party", "Pods", "DerivedData",
	".gradle", ".dart_tool", "bower_components" };
const std::set<std::string, std::less<>> kSkipFiles = { "package-lock.json", "yarn.lock", "pnpm-lock.yaml", "Cargo.lock",
	"poetry.lock", "Gemfile.lock", "composer.lock", "go.sum", "go.work.sum", ".graphifyinclude" };

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

bool sensitive(const std::string& name) {
	std::string n = lower(name);
	if (n == ".env" || n.rfind(".env.", 0) == 0) return n != ".env.example" && n != ".env.sample" && n != ".env.template";
	for (const char* ext : { ".pem", ".key", ".p12", ".pfx", ".keystore", ".jks" })
		if (n.size() > std::strlen(ext) && n.compare(n.size() - std::strlen(ext), std::strlen(ext), ext) == 0) return true;
	if (n.rfind("id_rsa", 0) == 0 || n.rfind("id_ed25519", 0) == 0 || n.rfind("id_ecdsa", 0) == 0) return true;
	return n == "credentials.json" || n == ".netrc" || n == ".npmrc" || n == ".pypirc" || n == "secrets.json" ||
		n == "service-account.json";
}

// gitignore glob on one path segment sequence ('/'-separated), with ** across segments
bool glob(std::string_view p, std::string_view s) {
	size_t pi = 0, si = 0, star_p = std::string_view::npos, star_s = 0;
	while (si < s.size()) {
		if (pi + 1 < p.size() && p[pi] == '*' && p[pi + 1] == '*') {
			// ** matches anything, slashes included; "**/" also matches nothing
			pi += 2;
			if (pi < p.size() && p[pi] == '/') ++pi;
			if (pi == p.size()) return true;
			for (size_t k = si; k <= s.size(); ++k)
				if ((k == si || s[k - 1] == '/') && glob(p.substr(pi), s.substr(k))) return true;
			return false;
		}
		if (pi < p.size() && (p[pi] == '?' ? s[si] != '/' : p[pi] == s[si]) && p[pi] != '*' && p[pi] != '[') {
			++pi, ++si;
			continue;
		}
		if (pi < p.size() && p[pi] == '[') {
			size_t close = p.find(']', pi + 1);
			if (close != std::string_view::npos) {
				std::string_view set = p.substr(pi + 1, close - pi - 1);
				bool neg = !set.empty() && (set[0] == '!' || set[0] == '^');
				if (neg) set.remove_prefix(1);
				bool hit = false;
				for (size_t k = 0; k < set.size(); ++k) {
					if (k + 2 < set.size() && set[k + 1] == '-') {
						if (s[si] >= set[k] && s[si] <= set[k + 2]) hit = true;
						k += 2;
					} else if (set[k] == s[si]) hit = true;
				}
				if (hit != neg && s[si] != '/') {
					pi = close + 1;
					++si;
					continue;
				}
			}
		}
		if (pi < p.size() && p[pi] == '*') {
			star_p = pi++;
			star_s = si;
			continue;
		}
		if (star_p != std::string_view::npos && s[star_s] != '/') {
			pi = star_p + 1;
			si = ++star_s;
			continue;
		}
		return false;
	}
	while (pi < p.size() && p[pi] == '*') ++pi;
	return pi == p.size();
}

struct Rule {
	std::string anchor;   // the folder the ignore file sits in ("" = root)
	std::string above;    // an ancestor's rule: the scan root's path relative to that ancestor
	std::string pattern;
	bool negate = false, dir_only = false, anchored = false;
};

void load_rules(const fs::path& dir, const std::string& rel_dir, bool gitignore, std::vector<Rule>& rules) {
	for (const char* name : { ".gitignore", ".graphifyignore" }) {
		if (!gitignore && std::string_view(name) == ".gitignore") continue;
		std::ifstream in(dir / name);
		std::string line;
		while (std::getline(in, line)) {
			while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
			if (line.empty() || line[0] == '#') continue;
			Rule r;
			r.anchor = rel_dir;
			if (line[0] == '!') r.negate = true, line.erase(0, 1);
			if (!line.empty() && line[0] == '\\') line.erase(0, 1);
			if (!line.empty() && line.back() == '/') r.dir_only = true, line.pop_back();
			if (!line.empty() && line[0] == '/') r.anchored = true, line.erase(0, 1);
			if (line.find('/') != std::string::npos) r.anchored = true;
			if (line.empty()) continue;
			r.pattern = line;
			rules.push_back(std::move(r));
		}
	}
}

// the last matching rule decides (gitignore)
bool ignored(const std::vector<Rule>& rules, const std::string& rel, bool is_dir) {
	bool result = false;
	for (auto& r : rules) {
		if (r.dir_only && !is_dir) continue;
		std::string joined;
		std::string_view path = rel;
		if (!r.above.empty()) joined = r.above + "/" + rel, path = joined;
		if (!r.anchor.empty()) {
			if (rel.size() <= r.anchor.size() || rel.compare(0, r.anchor.size(), r.anchor) != 0 || rel[r.anchor.size()] != '/') continue;
			path.remove_prefix(r.anchor.size() + 1);
		}
		bool hit;
		if (r.anchored) hit = glob(r.pattern, path);
		else {
			size_t slash = path.rfind('/');
			hit = glob(r.pattern, slash == std::string_view::npos ? path : path.substr(slash + 1));
		}
		if (hit) result = !r.negate;
	}
	return result;
}

size_t count_words(const fs::path& file) {
	std::ifstream in(file, std::ios::binary);
	if (!in) return 0;
	size_t words = 0;
	bool inword = false;
	char buf[65536];
	while (in.read(buf, sizeof buf) || in.gcount() > 0) {
		std::streamsize n = in.gcount();
		for (std::streamsize i = 0; i < n; ++i) {
			char c = buf[i];
			bool space = c == ' ' || c == '\n' || c == '\t' || c == '\r' || c == '\f' || c == '\v';
			if (!space && !inword) ++words;
			inword = !space;
		}
		if (!in) break;
	}
	return words;
}

std::string format_count(size_t n) {
	std::string s = std::to_string(n), out;
	int k = 0;
	for (size_t i = s.size(); i-- > 0;) {
		out.insert(out.begin(), s[i]);
		if (++k % 3 == 0 && i > 0) out.insert(out.begin(), ',');
	}
	return out;
}

} // namespace

Corpus detect(const fs::path& root, const DetectOptions& options) {
	Corpus c;
	c.root = root;
	std::vector<Rule> rules;
	// the ancestors' ignore files (a scan of a subfolder still honours the repository's)
	{
		std::vector<fs::path> chain;
		std::error_code ec;
		fs::path abs = fs::absolute(root, ec);
		for (fs::path p = abs.parent_path(); !p.empty() && p != p.parent_path(); p = p.parent_path()) {
			chain.push_back(p);
			if (fs::exists(p / ".git", ec)) break;
		}
		// an ancestor's rules match the path as seen from where its ignore file sits (git semantics)
		for (auto it = chain.rbegin(); it != chain.rend(); ++it) {
			std::vector<Rule> up;
			load_rules(*it, "", options.respect_gitignore, up);
			auto u8 = fs::relative(abs, *it, ec).generic_u8string();
			std::string above(reinterpret_cast<const char*>(u8.data()), u8.size());
			for (auto& r : up) {
				r.above = above;
				rules.push_back(std::move(r));
			}
		}
	}
	for (auto& pattern : options.exclude) {
		Rule r;
		r.pattern = pattern;
		if (!r.pattern.empty() && r.pattern.back() == '/') r.dir_only = true, r.pattern.pop_back();
		r.anchored = r.pattern.find('/') != std::string::npos;
		if (!r.pattern.empty() && r.pattern[0] == '/') r.pattern.erase(0, 1);
		rules.push_back(std::move(r));
	}
	struct Item { fs::path path; std::string rel; };
	std::vector<Item> stack{ { root, "" } };
	load_rules(root, "", options.respect_gitignore, rules);
	std::vector<std::string> all;
	while (!stack.empty()) {
		Item dir = std::move(stack.back());
		stack.pop_back();
		// this folder's own ignore files, anchored where they sit
		if (!dir.rel.empty()) load_rules(dir.path, dir.rel, options.respect_gitignore, rules);
		std::error_code ec;
		std::vector<fs::directory_entry> entries;
		for (fs::directory_iterator it(dir.path, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
			 it.increment(ec))
			entries.push_back(*it);
		std::sort(entries.begin(), entries.end(), [](auto& a, auto& b) { return a.path().filename() > b.path().filename(); });
		for (auto& e : entries) {
			auto u8 = e.path().filename().u8string();
			std::string name(reinterpret_cast<const char*>(u8.data()), u8.size());
			std::string rel = dir.rel.empty() ? name : dir.rel + "/" + name;
			std::error_code sec;
			bool is_link = e.is_symlink(sec);
			bool is_dir = e.is_directory(sec) && !is_link;
			if (is_dir) {
				if (kSkipDirs.count(name) || (name.size() > 9 && name.compare(name.size() - 9, 9, ".egg-info") == 0)) continue;
				if (fs::exists(e.path() / "pyvenv.cfg", sec)) continue; // env/, .env/, *_env virtualenvs
				if ((name == "out" || name == "coverage") &&
					(fs::exists(e.path() / "lcov.info", sec) || fs::exists(e.path() / "index.html", sec) ||
						fs::exists(e.path() / "coverage-final.json", sec)))
					continue;
				if (ignored(rules, rel, true)) continue;
				stack.push_back({ e.path(), rel });
				continue;
			}
			if (!e.is_regular_file(sec)) continue;
			if (kSkipFiles.count(name) || sensitive(name)) continue;
			if (ignored(rules, rel, false)) continue;
			if (options.include && !options.include(rel)) continue;
			all.push_back(rel);
		}
		if (all.size() >= options.max_files) break;
	}
	std::sort(all.begin(), all.end());
	if (all.size() > options.max_files) all.resize(options.max_files);
	for (auto& rel : all) {
		std::string name = rel.substr(rel.rfind('/') == std::string::npos ? 0 : rel.rfind('/') + 1);
		size_t dot = name.rfind('.');
		std::string ext = dot == std::string::npos || dot == 0 ? std::string() : lower(name.substr(dot));
		bool code = kCodeExt.count(ext) > 0 || (ext.empty() && !language_of(rel).empty());
		if (code) c.code.push_back(rel);
		else if (kDocExt.count(ext)) c.documents.push_back(rel);
		else if (ext == ".pdf") c.papers.push_back(rel);
		else if (kImageExt.count(ext)) c.images.push_back(rel);
		else continue;
		if (!kImageExt.count(ext) || ext == ".svg")
			if (ext != ".pdf") c.total_words += count_words(root / fs::path(std::u8string(reinterpret_cast<const char8_t*>(rel.data()), rel.size())));
	}
	c.total_files = c.code.size() + c.documents.size() + c.papers.size() + c.images.size();
	if (c.total_words < 50000)
		c.warning = "Corpus is ~" + format_count(c.total_words) + " words - fits in a single context window. You may not need a graph.";
	else if (c.total_words >= 500000 || c.total_files >= 500)
		c.warning = "Large corpus: " + std::to_string(c.total_files) + " files \xC2\xB7 ~" + format_count(c.total_words) +
			" words. Semantic extraction will be expensive (many Claude tokens). Consider running on a subfolder.";
	return c;
}

} // namespace ed::graph
