// Languages from files (src/editor/language_files, docs/plans/plugins.md P6): the TOML reader, the
// grammar format, VS Code's language-configuration.json, and the registry against Raven (headless):
// a plugin's language registered, coloring a line, found by file name and extension, removed again,
// a built-in it hid restored, two owners of one name stacked.
#include "core/files.hpp"
#include "editor/language_files.hpp"

#include <Raven.h>

#include <cstdio>
#include <cstring>
#include <string>

namespace {

namespace fs = std::filesystem;
using namespace ed;

int g_failures = 0;
int g_checks = 0;

#define CHECK(condition)                                                                       \
	do {                                                                                       \
		++g_checks;                                                                            \
		if (!(condition)) {                                                                    \
			++g_failures;                                                                      \
			std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #condition); \
		}                                                                                      \
	} while (0)

void test_toml() {
	std::string error;
	auto t = langfiles::parse_toml(R"(# a comment
id = "acme.tools"   # trailing comment
version = '1.2.0'
count = 1_000
ratio = 0.5
on = true
hex = 0xff
date = 1979-05-27
list = [ "a", 'b',
  # a comment in an array
  "c", ]
nested = [[1, 2], [3]]
native = { "macos-arm64" = "bin/tool", linux-x86_64 = "bin/tool" }
text = """
line one
line "two"\
   joined"""
raw = '''C:\path\no-escape'''
esc = "tab\there \u00e9 \"q\""
a.b.c = 1

[contributes]
languages = [{ id = "dockerfile", extensions = [".dockerfile"] }]

[settings."compose.file"]
type = "string"

[[run]]
name = "one"
[[run]]
name = "two"
[run.extra]
x = 1
)",
		&error);
	CHECK(t.has_value());
	if (!t) {
		std::fprintf(stderr, "toml: %s\n", error.c_str());
		return;
	}
	const Json& j = *t;
	CHECK(j["id"].as_string() == "acme.tools");
	CHECK(j["version"].as_string() == "1.2.0");
	CHECK(j["count"].as_int() == 1000);
	CHECK(j["ratio"].as_number() == 0.5);
	CHECK(j["on"].as_bool());
	CHECK(j["hex"].as_int() == 255);
	CHECK(j["date"].as_string() == "1979-05-27");
	CHECK(j["list"].size() == 3 && j["list"][2].as_string() == "c");
	CHECK(j["nested"][0][1].as_int() == 2 && j["nested"][1][0].as_int() == 3);
	CHECK(j["native"]["macos-arm64"].as_string() == "bin/tool");
	CHECK(j["native"]["linux-x86_64"].as_string() == "bin/tool");
	CHECK(j["text"].as_string() == "line one\nline \"two\"joined");
	CHECK(j["raw"].as_string() == "C:\\path\\no-escape");
	CHECK(j["esc"].as_string() == "tab\there \xC3\xA9 \"q\"");
	CHECK(j["a"]["b"]["c"].as_int() == 1);
	CHECK(j["contributes"]["languages"][0]["id"].as_string() == "dockerfile");
	CHECK(j["settings"]["compose.file"]["type"].as_string() == "string");
	CHECK(j["run"].size() == 2 && j["run"][1]["name"].as_string() == "two");
	CHECK(j["run"][1]["extra"]["x"].as_int() == 1);

	// errors say where
	CHECK(!langfiles::parse_toml("a = \"open\nb = 1", &error).has_value());
	CHECK(error.find("line 1") != std::string::npos);
	CHECK(!langfiles::parse_toml("ok = 1\nbad = [1, 2", &error).has_value());
	CHECK(!langfiles::parse_toml("ok = 1\n= 2\n", &error).has_value() && error.find("line 2") != std::string::npos);
	CHECK(!langfiles::parse_toml("x = 1 y = 2", &error).has_value());
	CHECK(langfiles::parse_toml("", &error).has_value());
}

void test_jsonc() {
	const std::string text = langfiles::strip_jsonc(R"({
		// a comment
		"a": "keeps // this", /* block */ "b": [1, 2,],
		"c": { "d": "x\"/*y*/", },
	})");
	auto j = Json::parse(text);
	CHECK(j.has_value());
	if (j) {
		CHECK((*j)["a"].as_string() == "keeps // this");
		CHECK((*j)["b"].size() == 2);
		CHECK((*j)["c"]["d"].as_string() == "x\"/*y*/");
	}
}

void test_grammar() {
	std::string error, text;
	CHECK(files::read(fs::path(SAMPLES_DIR) / "language-dockerfile" / "languages" / "dockerfile.toml", text));
	auto g = langfiles::parse_grammar(text, error);
	CHECK(g.has_value());
	if (!g) return;
	CHECK(g->name == "Dockerfile" && g->id == "dockerfile");
	CHECK(g->ignore_case);
	CHECK(g->filenames.size() == 2 && g->filenames[0] == "Dockerfile");
	CHECK(g->extensions.size() == 1 && g->extensions[0] == "dockerfile");
	CHECK(g->keywords.size() > 15 && g->keywords[0] == "FROM");
	CHECK(g->line_comment.empty()); // from the configuration below
	CHECK(g->string_quotes.size() == 2);

	std::string config;
	CHECK(files::read(fs::path(SAMPLES_DIR) / "language-dockerfile" / "languages" / "language-configuration.json", config));
	CHECK(langfiles::apply_vscode_configuration(*g, config, error));
	CHECK(g->line_comment == "#");
	CHECK(g->brackets.size() == 3 && g->brackets[0].first == "{" && g->brackets[0].second == "}");

	// what the grammar says wins over the configuration
	langfiles::Grammar h;
	h.name = "X";
	h.line_comment = "--";
	CHECK(langfiles::apply_vscode_configuration(h,
		R"J({ "comments": { "lineComment": "//", "blockComment": ["/*", "*/"] }, "autoClosingPairs": [["\"", "\""], ["(", ")"]] })J", error));
	CHECK(h.line_comment == "--" && h.block_comment_start == "/*" && h.block_comment_end == "*/");
	CHECK(h.string_quotes.size() == 1 && h.string_quotes[0] == "\"");
	CHECK(!langfiles::apply_vscode_configuration(h, "not json", error));

	// the full format
	auto full = langfiles::parse_grammar(R"(
name = "Fancy"
extensions = [".fy", "fancy"]
keywords = "let in"
types = ["Int"]
constants = ["yes", "no"]
nested_comments = true
char_literals = true
directive = "#"
annotation = "@"
brackets = [["{", "}"]]
[comments]
line = "//"
block = ["{-", "-}"]
[strings]
quotes = ["\""]
multiline = ["\"\"\""]
)",
		error);
	CHECK(full.has_value());
	if (full) {
		CHECK(full->id == "fancy");
		CHECK(full->extensions.size() == 2 && full->extensions[0] == "fy");
		CHECK(full->keywords.size() == 2);
		CHECK(full->block_comment_start == "{-" && full->block_comment_end == "-}");
		CHECK(full->multiline_strings.size() == 1);
		CHECK(full->brackets.size() == 1);
		CHECK(full->nested_comments && full->char_literals);
	}
	CHECK(!langfiles::parse_grammar("keywords = [\"x\"]", error).has_value()); // no name
	CHECK(!langfiles::parse_grammar("name = \"a;b\"", error).has_value());
	CHECK(!langfiles::parse_grammar("name = \"Q\"\n[strings]\nquotes = [\"ab\"]", error).has_value());
}

RToken token_at(const char* language, const char* line, int byte) {
	RTokenSpan spans[64];
	int count = 0;
	Rsyntax_tokenize_line(language, line, static_cast<int>(std::strlen(line)), 0, spans, 64, &count);
	for (int i = 0; i < count; ++i)
		if (byte >= spans[i].start && byte < spans[i].end) return static_cast<RToken>(spans[i].token);
	return R_TOKEN_TEXT;
}

void test_registry() {
	RInitDesc desc{};
	desc.backend = R_BACKEND_NULL;
	desc.headless = R_TRUE;
	if (!Rinit_ex(&desc)) {
		CHECK(false);
		return;
	}
	const fs::path sample = fs::path(SAMPLES_DIR) / "language-dockerfile";
	std::string manifest_text, error;
	CHECK(files::read(sample / "odin-plugin.toml", manifest_text));
	auto manifest = langfiles::parse_toml(manifest_text, &error);
	CHECK(manifest.has_value());
	if (!manifest) return;

	CHECK(langfiles::language_for_path("/w/Dockerfile") == nullptr);
	std::vector<std::string> errors;
	CHECK(langfiles::register_plugin_languages("odin.dockerfile", sample, (*manifest)["contributes"]["languages"], errors) == 1);
	CHECK(errors.empty());
	for (const std::string& e : errors) std::fprintf(stderr, "  %s\n", e.c_str());
	RLanguageDesc d{};
	CHECK(Rlanguage_get("Dockerfile", &d) && d.line_comment && std::string(d.line_comment) == "#");
	CHECK(langfiles::registered("odin.dockerfile").size() == 1);
	CHECK(langfiles::find("dockerfile") && langfiles::find("DOCKERFILE"));
	CHECK(langfiles::brackets_for("Dockerfile").size() == 3);
	// by file name, by extension, case kept for names
	const char* by_name = langfiles::language_for_path("/w/app/Dockerfile");
	CHECK(by_name && std::string(by_name) == "Dockerfile");
	const char* other = langfiles::language_for_path("/w/Containerfile");
	CHECK(other && std::string(other) == "Dockerfile");
	const char* by_ext = langfiles::language_for_path("/w/web.dockerfile");
	CHECK(by_ext && std::string(by_ext) == "Dockerfile");
	CHECK(langfiles::language_for_path("/w/dockerfile.txt") == nullptr);
	const char* c = langfiles::language_for_path("/w/main.c");
	CHECK(c && std::string(c) == "C");
	// it colors: keywords in any case, a comment, a string
	CHECK(token_at("Dockerfile", "FROM alpine AS build", 0) == R_TOKEN_KEYWORD);
	CHECK(token_at("Dockerfile", "from alpine", 1) == R_TOKEN_KEYWORD);
	CHECK(token_at("Dockerfile", "FROM alpine", 6) == R_TOKEN_TYPE);
	CHECK(token_at("Dockerfile", "# a comment", 3) == R_TOKEN_COMMENT);
	CHECK(token_at("Dockerfile", "RUN echo \"hi\"", 10) == R_TOKEN_STRING);

	// removed: nothing maps to it, nothing is colored
	langfiles::unregister_owner("odin.dockerfile");
	CHECK(langfiles::registered().empty());
	CHECK(langfiles::language_for_path("/w/Dockerfile") == nullptr);
	CHECK(Rlanguage_for_file("/w/web.dockerfile") == nullptr);
	CHECK(token_at("Dockerfile", "FROM alpine", 0) != R_TOKEN_KEYWORD);
	CHECK(langfiles::find("dockerfile") == nullptr);
	// and back (enable after disable)
	CHECK(langfiles::register_plugin_languages("odin.dockerfile", sample, (*manifest)["contributes"]["languages"], errors) == 1);
	CHECK(token_at("Dockerfile", "FROM alpine", 0) == R_TOKEN_KEYWORD);
	langfiles::unregister_owner("odin.dockerfile");

	// a plugin that replaces a built-in: the built-in comes back
	langfiles::Grammar py;
	py.name = "Python";
	py.extensions = { "pyx" };
	py.keywords = { "frobnicate" };
	CHECK(langfiles::register_grammar("acme.py", py, error));
	const char* pyx = Rlanguage_for_file("a.pyx");
	CHECK(pyx && std::string(pyx) == "Python");
	CHECK(Rlanguage_for_file("a.py") == nullptr);
	CHECK(token_at("Python", "frobnicate x", 0) == R_TOKEN_KEYWORD);
	langfiles::unregister_owner("acme.py");
	const char* back = Rlanguage_for_file("a.py");
	CHECK(back && std::string(back) == "Python");
	CHECK(Rlanguage_for_file("a.pyx") == nullptr);
	CHECK(token_at("Python", "def f():", 0) == R_TOKEN_KEYWORD);

	// two owners of one name: the newest wins, the other comes back when it goes
	langfiles::Grammar a, b;
	a.name = b.name = "Foo";
	a.extensions = { "fa" };
	b.extensions = { "fb" };
	CHECK(langfiles::register_grammar("a", a, error));
	CHECK(langfiles::register_grammar("b", b, error));
	CHECK(Rlanguage_for_file("x.fb") != nullptr && Rlanguage_for_file("x.fa") == nullptr);
	langfiles::unregister_owner("b");
	CHECK(Rlanguage_for_file("x.fa") != nullptr && Rlanguage_for_file("x.fb") == nullptr);
	langfiles::unregister_owner("a");
	CHECK(Rlanguage_for_file("x.fa") == nullptr);

	// a manifest entry outside the plugin, a missing grammar, an inline one without a grammar file
	Json bad = Json::array();
	bad.push(Json::object({ { "id", "evil" }, { "grammar", "../../etc/x.toml" } }));
	bad.push(Json::object({ { "id", "gone" }, { "grammar", "languages/missing.toml" } }));
	bad.push(Json::object({ { "id", "inline" }, { "name", "Inline" }, { "extensions", Json::array({ ".inl2" }) } }));
	errors.clear();
	CHECK(langfiles::register_plugin_languages("x", sample, bad, errors) == 1);
	CHECK(errors.size() == 2);
	CHECK(Rlanguage_for_file("a.inl2") != nullptr);
	langfiles::unregister_owner("x");
	Rshutdown();
}

} // namespace

int main() {
	test_toml();
	test_jsonc();
	test_grammar();
	test_registry();
	std::printf("%d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
