// Unit tests of features/ripgrep (Search in Files and the bots' search with the bundled rg): rg's --json
// read (base64 "bytes", context, several files), the options mapped to its command line, the globs made from
// the exclude list and the search scope, the roots it runs in, the dirty-buffer merge, the outcome of a run.
// With an rg at hand (ODIN_RG, else PATH; scripts/fetch_ripgrep.sh native <dir> gets the pinned one) the real
// program searches a temporary tree and its results are compared with the built-in engine's; without one
// those checks are skipped.
#include "features/index_search.hpp"
#include "features/ripgrep.hpp"
#include "features/text_search.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace {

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

namespace fs = std::filesystem;
using namespace ed;
using ripgrep::Event;

bool has(const std::vector<std::string>& list, const std::string& item) { return std::find(list.begin(), list.end(), item) != list.end(); }

void test_base64() {
	CHECK(ripgrep::decode_base64("aP9sbG8gaGVsbG8K") == std::string("h\xffllo hello\n"));
	CHECK(ripgrep::decode_base64("").empty());
	CHECK(ripgrep::decode_base64("YQ==") == "a");
	CHECK(ripgrep::decode_base64("YWI=") == "ab");
	CHECK(ripgrep::decode_base64("YWJj") == "abc");
}

void test_parse() {
	auto begin = ripgrep::parse_event(R"({"type":"begin","data":{"path":{"text":"./src/a.txt"}}})");
	CHECK(begin && begin->type == Event::Type::Begin && begin->path == "src/a.txt");
	auto match = ripgrep::parse_event(
		R"({"type":"match","data":{"path":{"text":"./src/a.txt"},"lines":{"text":"foo Hello hello\r\n"},"line_number":2,"absolute_offset":12,"submatches":[{"match":{"text":"Hello"},"start":4,"end":9},{"match":{"text":"hello"},"start":10,"end":15}]}})");
	CHECK(match && match->type == Event::Type::Match && match->line_number == 2 && match->lines == "foo Hello hello\r\n");
	CHECK(match && match->submatches.size() == 2 && match->submatches[1].start == 10 && match->submatches[1].end == 15);
	// a line that is not UTF-8: base64 "bytes"; so is a file name that is not
	auto bytes = ripgrep::parse_event(
		R"({"type":"match","data":{"path":{"bytes":"Li9i/2QudHh0"},"lines":{"bytes":"aP9sbG8gaGVsbG8K"},"line_number":1,"absolute_offset":0,"submatches":[{"match":{"text":"hello"},"start":6,"end":11}]}})");
	CHECK(bytes && bytes->lines == std::string("h\xffllo hello\n") && bytes->path == std::string("b\xff" "d.txt"));
	auto context = ripgrep::parse_event(R"({"type":"context","data":{"path":{"text":"a.c"},"lines":{"text":"int x;\n"},"line_number":7,"absolute_offset":3,"submatches":[]}})");
	CHECK(context && context->type == Event::Type::Context && context->line_number == 7 && context->submatches.empty());
	auto end = ripgrep::parse_event(R"({"type":"end","data":{"path":{"text":"./a.c"},"binary_offset":null,"stats":{"matches":1}}})");
	CHECK(end && end->type == Event::Type::End && end->path == "a.c");
	auto summary = ripgrep::parse_event(R"({"data":{"elapsed_total":{"secs":0},"stats":{"matches":5}},"type":"summary"})");
	CHECK(summary && summary->type == Event::Type::Summary);
	CHECK(!ripgrep::parse_event("rg: not json"));
}

void test_line_buffer() {
	ripgrep::LineBuffer b;
	std::vector<std::string> lines;
	auto on = [&](std::string_view l) { lines.emplace_back(l); };
	b.feed("{\"a\":1}\n{\"b\"", on);
	b.feed(":2}\n{\"c\":3}\n{\"d", on);
	b.feed("\":4}", on);
	b.finish(on);
	CHECK(lines.size() == 4 && lines[0] == "{\"a\":1}" && lines[1] == "{\"b\":2}" && lines[2] == "{\"c\":3}" && lines[3] == "{\"d\":4}");
}

void test_hits() {
	Event e;
	e.type = Event::Type::Match;
	e.line_number = 3;
	e.lines = "    foo Hello hello\r\n";
	e.submatches = { { 8, 13 }, { 14, 14 }, { 14, 19 } };
	std::vector<text_search::Hit> hits;
	ripgrep::add_hits(e, hits, 1000);
	CHECK(hits.size() == 2); // the empty match skipped
	CHECK(hits[0].line == 2 && hits[0].column == 8 && hits[0].length == 5 && hits[0].preview == "foo Hello hello");
	CHECK(hits[1].column == 14 && hits[1].length == 5);
	hits.clear();
	ripgrep::add_hits(e, hits, 1);
	CHECK(hits.size() == 1);
	// what the built-in engine gives for the same line
	const auto builtin = text_search::search("\n\n    foo Hello hello\r\n", Matcher("hello", {}));
	CHECK(builtin.size() == 2 && builtin[0].line == 2 && builtin[0].column == 8 && builtin[0].preview == hits[0].preview);
}

void test_arguments() {
	ripgrep::Request r;
	r.pattern = "-foo";
	auto a = ripgrep::arguments(r);
	CHECK(has(a, "--json") && has(a, "--no-config") && has(a, "--hidden") && has(a, "--follow") && has(a, "--encoding=none"));
	CHECK(has(a, "--ignore-case") && has(a, "--fixed-strings") && !has(a, "--word-regexp") && !has(a, "--no-ignore"));
	CHECK(a.size() >= 2 && a[a.size() - 2] == "--regexp=-foo" && a.back() == ".");
	r.options.match_case = true;
	r.options.regex = true;
	r.options.whole_word = true;
	r.context = 2;
	r.max_count = 1000;
	r.max_filesize = 4096;
	r.respect_gitignore = false;
	r.include_types = { "*.c", "*.h" };
	r.globs = { "!build/" };
	a = ripgrep::arguments(r);
	CHECK(has(a, "--case-sensitive") && !has(a, "--ignore-case") && !has(a, "--fixed-strings") && has(a, "--word-regexp"));
	CHECK(has(a, "--context=2") && has(a, "--max-count=1000") && has(a, "--max-filesize=4096") && has(a, "--no-ignore"));
	CHECK(has(a, "--type-add=odininclude:*.c") && has(a, "--type-add=odininclude:*.h") && has(a, "--type=odininclude") && has(a, "--glob=!build/"));
}

void test_globs() {
	auto g = ripgrep::globs("", {}, "");
	CHECK(has(g, "!.git/") && has(g, "!node_modules/") && has(g, "!build/"));
	g = ripgrep::globs("vendor, *.min.js, gen/out, a{b}", {}, "");
	CHECK(has(g, "!vendor") && !has(g, "!*.min.js") && !has(g, "!gen/out") && !has(g, "!a{b}"));
	// the search scope's excluded folders, anchored to the folder rg runs in
	g = ripgrep::globs("", { "src/gen", "docs", "api/legacy", "/abs/x" }, "");
	CHECK(has(g, "!/src/gen/") && has(g, "!/docs/") && has(g, "!/api/legacy/") && !has(g, "!//abs/x/"));
	g = ripgrep::globs("", { "api/legacy", "web/old", "api" }, "api/");
	CHECK(has(g, "!/legacy/") && !has(g, "!/old/") && !has(g, "!//"));

	CHECK((ripgrep::include_types("*.c, *.h") == std::vector<std::string>{ "*.c", "*.h" }));
	CHECK(ripgrep::include_types("src/**").empty());
	CHECK(ripgrep::include_types("*.c, Makefile").empty()); // a plain name also takes a folder of that name: filtered instead
	CHECK(ripgrep::include_types("").empty());
}

void test_roots() {
	using ripgrep::SearchRoot;
	std::vector<std::string> left;
	auto r = ripgrep::plan_roots({ { "/w", "" } }, { "src/a.c", "src/b/c.c", "README" }, &left);
	CHECK(r.size() == 1 && r[0].dir == fs::path("/w") && r[0].prefix.empty() && left.empty());
	// a place scope / "only these": the deepest folder holding them all
	r = ripgrep::plan_roots({ { "/w", "" } }, { "src/x/a.c", "src/x/b/c.c", "src/xy/d.c" });
	CHECK(r.size() == 1 && r[0].dir == fs::path("/w") / "src" && r[0].prefix == "src/");
	r = ripgrep::plan_roots({ { "/w", "" } }, { "src/x/a.c", "src/x/b/c.c" });
	CHECK(r.size() == 1 && r[0].prefix == "src/x/" && ripgrep::index_path(r[0], "./b/c.c") == "src/x/b/c.c");
	// several roots, a project outside them (absolute index paths), a path of none
	left.clear();
	r = ripgrep::plan_roots({ { "/p/api", "api/" }, { "/q/web", "web/" }, { "/tmp/wt", "/tmp/wt/" } },
		{ "api/a.go", "api/sub/b.go", "/tmp/wt/x.c", "other/z" }, &left);
	CHECK(r.size() == 2 && r[0].prefix == "api/" && r[1].prefix == "/tmp/wt/" && r[1].dir == fs::path("/tmp/wt"));
	CHECK(left == std::vector<std::string>{ "other/z" });
	CHECK(ripgrep::index_path(r[0], "sub/b.go") == "api/sub/b.go");
	// one root: an absolute index path is not below it
	left.clear();
	r = ripgrep::plan_roots({ { "/w", "" } }, { "/elsewhere/a.c" }, &left);
	CHECK(r.empty() && left.size() == 1);
}

void test_classify() {
	using ripgrep::Outcome;
	CHECK(ripgrep::classify(0, "", true) == Outcome::Done);
	CHECK(ripgrep::classify(1, "", false) == Outcome::Done);
	CHECK(ripgrep::classify(2, "rg: regex parse error:\n    (?:(?=a))\n       ^^^\nerror: look-around ... is not supported\n", false) == Outcome::RegexError);
	CHECK(ripgrep::classify(2, "rg: ./secret: Permission denied (os error 13)\n", true) == Outcome::Done);
	CHECK(ripgrep::classify(2, "rg: ./secret: Permission denied (os error 13)\n", false) == Outcome::Done);
	CHECK(ripgrep::classify(2, "error: unexpected argument '--frobnicate' found\n", false) == Outcome::Failed);
	CHECK(ripgrep::classify(-1, "", false) == Outcome::Failed);
}

void test_merge() {
	std::vector<text_search::FileHits> from_rg = { { "a.c", { { 0, 0, 3, "foo" } } }, { "dirty.c", { { 4, 0, 3, "foo on disk" } } } };
	std::unordered_map<std::string, std::string> overrides = { { "dirty.c", "bar\nfoo foo in the buffer\n" }, { "other.c", "foo\n" },
		{ "unwanted.c", "foo\n" } };
	const std::unordered_set<std::string> wanted = { "a.c", "dirty.c", "other.c" };
	auto merged = ripgrep::merge_overrides(from_rg, overrides, Matcher("foo", {}), &wanted);
	CHECK(merged.size() == 3);
	CHECK(merged[0].path == "a.c");
	CHECK(merged[1].path == "dirty.c" && merged[1].hits.size() == 2 && merged[1].hits[0].line == 1 && merged[1].hits[1].column == 4);
	CHECK(merged[2].path == "other.c");
	// no buffer hit: the file's disk hits are dropped all the same
	overrides = { { "dirty.c", "nothing here\n" } };
	merged = ripgrep::merge_overrides(from_rg, overrides, Matcher("foo", {}), nullptr);
	CHECK(merged.size() == 1 && merged[0].path == "a.c");
}

void test_locate(const fs::path& tmp) {
	CHECK(ripgrep::locate_in(tmp, "none", true).empty());
	CHECK(ripgrep::locate_in(tmp, "off", true).empty());
	CHECK(ripgrep::locate_in(tmp, (tmp / "missing").string().c_str(), true).empty());
	const fs::path dir = tmp / "bin";
	fs::create_directories(dir);
#ifdef _WIN32
	const fs::path fake = dir / "rg.exe";
#else
	const fs::path fake = dir / "rg";
#endif
	CHECK(ripgrep::locate_in(dir, nullptr, false).empty());
	files::write(fake, "x");
	CHECK(ripgrep::locate_in(dir, nullptr, false) == fake.string()); // the bundled one beside the executable
	CHECK(ripgrep::locate_in(dir, fake.string().c_str(), false) == fake.string());
}

// ---------------------------------------------------------------------------
//  The real rg against the built-in engine
// ---------------------------------------------------------------------------

using HitKey = std::tuple<std::string, int, int, int>;

std::set<HitKey> keys_of(const std::vector<text_search::FileHits>& files) {
	std::set<HitKey> out;
	for (const auto& f : files)
		for (const auto& h : f.hits) out.insert({ f.path, h.line, h.column, h.length });
	return out;
}

std::vector<text_search::FileHits> builtin(const fs::path& root, const std::string& query, SearchOptions options) {
	text_search::TreeQuery q;
	q.root = root;
	q.matcher = Matcher(query, options);
	q.skip_dir = [](std::string_view name) { return name == ".git" || name == "build" || name == "node_modules"; };
	std::vector<text_search::FileHits> out;
	std::atomic<bool> cancelled{ false };
	text_search::search_tree(q, cancelled, [&](std::vector<text_search::FileHits>&& batch) {
		for (auto& f : batch) out.push_back(std::move(f));
	});
	return out;
}

std::vector<text_search::FileHits> with_rg(const std::string& rg, const fs::path& root, const std::string& query, SearchOptions options,
	bool respect_gitignore, ripgrep::Outcome* outcome = nullptr, std::string_view exclude = {}) {
	ripgrep::Request r;
	r.pattern = query;
	r.options = options;
	r.max_count = text_search::kMaxHitsPerFile;
	r.respect_gitignore = respect_gitignore;
	r.globs = ripgrep::globs(exclude, {}, "");
	std::vector<text_search::FileHits> out;
	text_search::FileHits current;
	const ripgrep::Result result = ripgrep::run(rg, ripgrep::arguments(r), root, nullptr, [&](const Event& e) {
		if (e.type == Event::Type::Begin) current = { e.path, {} };
		else if (e.type == Event::Type::Match) ripgrep::add_hits(e, current.hits, text_search::kMaxHitsPerFile);
		else if (e.type == Event::Type::End && !current.hits.empty()) out.push_back(std::move(current));
		return true;
	});
	if (outcome) *outcome = result.outcome;
	return out;
}

void test_real_rg(const fs::path& tmp) {
	std::string rg = ripgrep::locate_in({}, std::getenv("ODIN_RG"), true);
	if (rg.empty()) {
		std::printf("unit_ripgrep: no rg (ODIN_RG / PATH): the checks against the real program are skipped\n");
		return;
	}
	std::printf("unit_ripgrep: real rg %s\n", rg.c_str());
	const fs::path root = tmp / "tree";
	fs::create_directories(root / "src" / "deep");
	fs::create_directories(root / "build");
	fs::create_directories(root / ".hidden");
	fs::create_directories(root / "vendor");
	files::write(root / "src" / "a.c", "int hello = 1;\nHELLO world hello_there\n  say(hello); helloworld\r\nfoo.bar foo-bar\n");
	files::write(root / "src" / "deep" / "b.txt", "nothing\nhello hello hello\n\nend Hello.\n");
	files::write(root / ".hidden" / "c.txt", "hello hidden\n");
	files::write(root / "build" / "skip.txt", "hello in build\n");
	files::write(root / "vendor" / "v.txt", "hello vendor\n");
	files::write(root / "src" / "bin.dat", std::string("hello\0binary\n", 13));
	files::write(root / "src" / "latin1.txt", std::string("caf\xe9 hello\n"));
	files::write(root / "notes.log", "hello log\n");

	struct Case {
		std::string query;
		SearchOptions options;
	};
	const std::vector<Case> cases = {
		{ "hello", {} },
		{ "hello", { true, false, false } },
		{ "hello", { false, true, false } },
		{ "HELLO", { true, true, false } },
		{ "hel+o\\b", { false, false, true } },
		{ "foo.bar", {} },
		{ "foo.bar", { false, false, true } },
		{ "[a-z]+-bar", { true, false, true } },
	};
	for (const Case& c : cases) {
		const auto a = keys_of(builtin(root, c.query, c.options));
		ripgrep::Outcome outcome{};
		const auto b = keys_of(with_rg(rg, root, c.query, c.options, false, &outcome));
		CHECK(outcome == ripgrep::Outcome::Done);
		CHECK(!a.empty());
		if (a != b) {
			std::fprintf(stderr, "query %s (case %d word %d regex %d): built-in %zu hits, rg %zu\n", c.query.c_str(), c.options.match_case,
				c.options.whole_word, c.options.regex, a.size(), b.size());
			for (const auto& [p, l, col, len] : a)
				if (!b.count({ p, l, col, len })) std::fprintf(stderr, "  only built-in: %s:%d:%d+%d\n", p.c_str(), l, col, len);
			for (const auto& [p, l, col, len] : b)
				if (!a.count({ p, l, col, len })) std::fprintf(stderr, "  only rg: %s:%d:%d+%d\n", p.c_str(), l, col, len);
		}
		CHECK(a == b);
	}
	// the exclude list's plain names
	auto v = keys_of(with_rg(rg, root, "hello", {}, false, nullptr, "vendor"));
	CHECK(std::none_of(v.begin(), v.end(), [](const HitKey& k) { return std::get<0>(k).starts_with("vendor/"); }));
	CHECK(std::any_of(v.begin(), v.end(), [](const HitKey& k) { return std::get<0>(k) == "src/a.c"; }));

	// .gitignore respected (in a repository), or not
	fs::create_directories(root / ".git");
	files::write(root / ".gitignore", "*.log\n");
	auto ignored = keys_of(with_rg(rg, root, "hello", {}, true));
	CHECK(std::none_of(ignored.begin(), ignored.end(), [](const HitKey& k) { return std::get<0>(k) == "notes.log"; }));
	CHECK(std::any_of(ignored.begin(), ignored.end(), [](const HitKey& k) { return std::get<0>(k) == ".hidden/c.txt"; }));
	auto all = keys_of(with_rg(rg, root, "hello", {}, false));
	CHECK(std::any_of(all.begin(), all.end(), [](const HitKey& k) { return std::get<0>(k) == "notes.log"; }));

	// a pattern of std::regex rg refuses (look-ahead): RegexError, the caller falls back
	ripgrep::Outcome outcome{};
	with_rg(rg, root, "hel(?=lo)", { false, false, true }, false, &outcome);
	CHECK(outcome == ripgrep::Outcome::RegexError);
	// a stop asked by the caller (a limit), and a cancel
	ripgrep::Request r;
	r.pattern = "hello";
	int events = 0;
	auto stopped = ripgrep::run(rg, ripgrep::arguments(r), root, nullptr, [&](const Event&) { return ++events < 2; });
	CHECK(stopped.outcome == ripgrep::Outcome::Stopped);
	std::atomic<bool> cancelled{ true };
	auto cancel = ripgrep::run(rg, ripgrep::arguments(r), root, &cancelled, [&](const Event&) { return true; });
	CHECK(cancel.outcome == ripgrep::Outcome::Cancelled);
	// a program that is not there
	auto missing = ripgrep::run((tmp / "no-rg").string(), ripgrep::arguments(r), root, nullptr, [&](const Event&) { return true; });
	CHECK(missing.outcome == ripgrep::Outcome::Failed);

	// the bots' search: the same output with rg as without it
	fs::remove(root / ".gitignore");
	std::vector<index_search::File> list;
	for (const char* p : { "src/a.c", "src/deep/b.txt", ".hidden/c.txt", "src/latin1.txt", "notes.log" })
		list.push_back({ p, p, root / p });
	for (int context : { 0, 1, 2 }) {
		for (bool regex : { false, true }) {
			index_search::Query q;
			q.text = regex ? "hel+o" : "hello";
			q.regex = regex;
			q.context = context;
			const std::string plain = index_search::grep(list, q);
			q.rg = rg;
			q.roots = { { root, "" } };
			q.respect_gitignore = false;
			const std::string fast = index_search::grep(list, q);
			if (plain != fast) std::fprintf(stderr, "grep differs (context %d):\n--- built-in\n%s\n--- rg\n%s\n", context, plain.c_str(), fast.c_str());
			CHECK(plain == fast);
		}
	}
	// a glob and a folder, a bad regex, a pattern rg refuses: answered as before
	{
		index_search::Query q;
		q.text = "hello";
		q.glob = "*.txt";
		q.under = "src";
		const std::string plain = index_search::grep(list, q);
		q.rg = rg;
		q.roots = { { root, "" } };
		CHECK(index_search::grep(list, q) == plain);
		q.glob.clear();
		q.under.clear();
		q.text = "hel(?=lo)";
		q.regex = true;
		const std::string lookahead = index_search::grep(list, q);
		CHECK(lookahead.find("src/a.c:1:") != std::string::npos);
		q.text = "(unclosed";
		CHECK(index_search::grep(list, q).starts_with("Bad regular expression"));
	}
}

} // namespace

int main() {
	const fs::path tmp = fs::temp_directory_path() /
		("odin_unit_ripgrep_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	fs::remove_all(tmp);
	fs::create_directories(tmp);
	test_base64();
	test_parse();
	test_line_buffer();
	test_hits();
	test_arguments();
	test_globs();
	test_roots();
	test_classify();
	test_merge();
	test_locate(tmp);
	test_real_rg(tmp);
	std::error_code ec;
	fs::remove_all(tmp, ec);
	std::printf("unit_ripgrep: %d checks, %d failures\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
