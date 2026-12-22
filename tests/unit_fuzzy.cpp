// Unit tests of core/fuzzy (the port of fzf's matching and ranking): fzf's own cases of
// src/algo/algo_test.go (scores, start / end, both directions, V1 and V2, the exact / prefix / suffix /
// equal matches, normalization, long strings, positions independent of reused buffers), the
// extended-search syntax and smart case of src/pattern.go, UTF-8 (code points, byte positions), the
// tiebreaks of src/result.go and the ranking of file paths the pickers rely on.
#include "core/fuzzy.hpp"

#include <algorithm>
#include <climits>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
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

namespace fz = ed::fuzzy;
using fz::Algo;

// algo.go's constants (default scheme)
constexpr int scoreMatch = 16;
constexpr int scoreGapStart = -3;
constexpr int scoreGapExtension = -1;
constexpr int bonusBoundary = scoreMatch / 2;
constexpr int bonusNonWord = scoreMatch / 2;
constexpr int bonusCamel123 = bonusBoundary + scoreGapExtension;
constexpr int bonusConsecutive = -(scoreGapStart + scoreGapExtension);
constexpr int bonusFirstCharMultiplier = 2;
constexpr int bonusBoundaryWhite = bonusBoundary + 2;
constexpr int bonusBoundaryDelimiter = bonusBoundary + 1;

// algo_test.go assertMatch2
void assert_match(Algo algo, bool case_sensitive, bool normalize, bool forward, std::string_view input, std::string_view pattern_text,
	int sidx, int eidx, int score, int line) {
	std::u32string pattern = fz::decode(pattern_text);
	if (!case_sensitive) {
		for (char32_t& c : pattern) c = fz::to_lower(c);
	}
	std::vector<int> pos;
	const fz::Result res = fz::run(algo, fz::Scheme::Default, case_sensitive, normalize, forward, input, pattern, &pos);
	int start, end;
	if (pos.empty()) {
		start = res.start;
		end = res.end;
	} else {
		std::sort(pos.begin(), pos.end());
		start = pos.front();
		end = pos.back() + 1;
	}
	++g_checks;
	if (start != sidx || end != eidx || res.score != score) {
		++g_failures;
		std::fprintf(stderr, "unit_fuzzy.cpp:%d: algo %d cs=%d fwd=%d \"%.*s\" / \"%.*s\": got %d..%d score %d, want %d..%d score %d\n", line,
			static_cast<int>(algo), case_sensitive, forward, static_cast<int>(std::min<size_t>(input.size(), 60)), input.data(),
			static_cast<int>(pattern_text.size()), pattern_text.data(), start, end, res.score, sidx, eidx, score);
	}
}

#define ASSERT_MATCH(algo, cs, fwd, input, pattern, sidx, eidx, score) assert_match(algo, cs, false, fwd, input, pattern, sidx, eidx, score, __LINE__)
#define ASSERT_MATCH2(algo, cs, norm, fwd, input, pattern, sidx, eidx, score) \
	assert_match(algo, cs, norm, fwd, input, pattern, sidx, eidx, score, __LINE__)

void test_fuzzy_match() {
	for (Algo fn : { Algo::V1, Algo::V2 }) {
		for (bool forward : { true, false }) {
			ASSERT_MATCH(fn, false, forward, "fooBarbaz1", "oBZ", 2, 9, scoreMatch * 3 + bonusCamel123 + scoreGapStart + scoreGapExtension * 3);
			ASSERT_MATCH(fn, false, forward, "foo bar baz", "fbb", 0, 9,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite * 2 + 2 * scoreGapStart + 4 * scoreGapExtension);
			ASSERT_MATCH(fn, false, forward, "/AutomatorDocument.icns", "rdoc", 9, 13, scoreMatch * 4 + bonusCamel123 + bonusConsecutive * 2);
			ASSERT_MATCH(fn, false, forward, "/man1/zshcompctl.1", "zshc", 6, 10,
				scoreMatch * 4 + bonusBoundaryDelimiter * bonusFirstCharMultiplier + bonusBoundaryDelimiter * 3);
			ASSERT_MATCH(fn, false, forward, "/.oh-my-zsh/cache", "zshc", 8, 13,
				scoreMatch * 4 + bonusBoundary * bonusFirstCharMultiplier + bonusBoundary * 2 + scoreGapStart + bonusBoundaryDelimiter);
			// a non-word character at the start of the input is a strong boundary
			ASSERT_MATCH(fn, false, forward, ".vimrc", ".vimrc", 0, 6, scoreMatch * 6 + bonusBoundaryWhite * (bonusFirstCharMultiplier + 5));
			// a non-word character right after a delimiter inherits the delimiter boundary
			ASSERT_MATCH(fn, false, forward, "/.vimrc", ".vimrc", 1, 7, scoreMatch * 6 + bonusBoundaryDelimiter * (bonusFirstCharMultiplier + 5));
			// a non-word character in the middle of a word stays at bonusNonWord
			ASSERT_MATCH(fn, false, forward, "a.vimrc", ".vimrc", 1, 7, scoreMatch * 6 + bonusBoundary * (bonusFirstCharMultiplier + 5));
			ASSERT_MATCH(fn, false, forward, "ab0123 456", "12356", 3, 10, scoreMatch * 5 + bonusConsecutive * 3 + scoreGapStart + scoreGapExtension);
			ASSERT_MATCH(fn, false, forward, "abc123 456", "12356", 3, 10,
				scoreMatch * 5 + bonusCamel123 * bonusFirstCharMultiplier + bonusCamel123 * 2 + bonusConsecutive + scoreGapStart + scoreGapExtension);
			ASSERT_MATCH(fn, false, forward, "foo/bar/baz", "fbb", 0, 9,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryDelimiter * 2 + 2 * scoreGapStart + 4 * scoreGapExtension);
			ASSERT_MATCH(fn, false, forward, "fooBarBaz", "fbb", 0, 7,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusCamel123 * 2 + 2 * scoreGapStart + 2 * scoreGapExtension);
			ASSERT_MATCH(fn, false, forward, "foo barbaz", "fbb", 0, 8,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite + scoreGapStart * 2 + scoreGapExtension * 3);
			ASSERT_MATCH(fn, false, forward, "fooBar Baz", "foob", 0, 4, scoreMatch * 4 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite * 3);
			ASSERT_MATCH(fn, false, forward, "xFoo-Bar Baz", "foo-b", 1, 6,
				scoreMatch * 5 + bonusCamel123 * bonusFirstCharMultiplier + bonusCamel123 * 2 + bonusNonWord + bonusBoundary);

			ASSERT_MATCH(fn, true, forward, "fooBarbaz", "oBz", 2, 9, scoreMatch * 3 + bonusCamel123 + scoreGapStart + scoreGapExtension * 3);
			ASSERT_MATCH(fn, true, forward, "Foo/Bar/Baz", "FBB", 0, 9,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryDelimiter * 2 + scoreGapStart * 2 + scoreGapExtension * 4);
			ASSERT_MATCH(fn, true, forward, "FooBarBaz", "FBB", 0, 7,
				scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusCamel123 * 2 + scoreGapStart * 2 + scoreGapExtension * 2);
			ASSERT_MATCH(fn, true, forward, "FooBar Baz", "FooB", 0, 4,
				scoreMatch * 4 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite * 2 + std::max(bonusCamel123, bonusBoundaryWhite));

			// consecutive bonus updated
			ASSERT_MATCH(fn, true, forward, "foo-bar", "o-ba", 2, 6, scoreMatch * 4 + bonusBoundary * 3);

			// no match
			ASSERT_MATCH(fn, true, forward, "fooBarbaz", "oBZ", -1, -1, 0);
			ASSERT_MATCH(fn, true, forward, "Foo Bar Baz", "fbb", -1, -1, 0);
			ASSERT_MATCH(fn, true, forward, "fooBarbaz", "fooBarbazz", -1, -1, 0);
		}
	}
}

void test_fuzzy_match_backward() {
	ASSERT_MATCH(Algo::V1, false, true, "foobar fb", "fb", 0, 4,
		scoreMatch * 2 + bonusBoundaryWhite * bonusFirstCharMultiplier + scoreGapStart + scoreGapExtension);
	ASSERT_MATCH(Algo::V1, false, false, "foobar fb", "fb", 7, 9, scoreMatch * 2 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite);
}

void test_exact_match_naive() {
	for (bool dir : { true, false }) {
		ASSERT_MATCH(Algo::Exact, true, dir, "fooBarbaz", "oBA", -1, -1, 0);
		ASSERT_MATCH(Algo::Exact, true, dir, "fooBarbaz", "fooBarbazz", -1, -1, 0);
		ASSERT_MATCH(Algo::Exact, false, dir, "fooBarbaz", "oBA", 2, 5, scoreMatch * 3 + bonusCamel123 + bonusConsecutive);
		ASSERT_MATCH(Algo::Exact, false, dir, "/AutomatorDocument.icns", "rdoc", 9, 13, scoreMatch * 4 + bonusCamel123 + bonusConsecutive * 2);
		ASSERT_MATCH(Algo::Exact, false, dir, "/man1/zshcompctl.1", "zshc", 6, 10, scoreMatch * 4 + bonusBoundaryDelimiter * (bonusFirstCharMultiplier + 3));
		ASSERT_MATCH(Algo::Exact, false, dir, "/.oh-my-zsh/cache", "zsh/c", 8, 13,
			scoreMatch * 5 + bonusBoundary * (bonusFirstCharMultiplier + 3) + bonusBoundaryDelimiter);
	}
	ASSERT_MATCH(Algo::Exact, false, true, "foobar foob", "oo", 1, 3, scoreMatch * 2 + bonusConsecutive);
	ASSERT_MATCH(Algo::Exact, false, false, "foobar foob", "oo", 8, 10, scoreMatch * 2 + bonusConsecutive);
}

void test_prefix_suffix_equal() {
	const int score = scoreMatch * 3 + bonusBoundaryWhite * bonusFirstCharMultiplier + bonusBoundaryWhite * 2;
	for (bool dir : { true, false }) {
		ASSERT_MATCH(Algo::Prefix, true, dir, "fooBarbaz", "Foo", -1, -1, 0);
		ASSERT_MATCH(Algo::Prefix, false, dir, "fooBarBaz", "baz", -1, -1, 0);
		ASSERT_MATCH(Algo::Prefix, false, dir, "fooBarbaz", "Foo", 0, 3, score);
		ASSERT_MATCH(Algo::Prefix, false, dir, "foOBarBaZ", "foo", 0, 3, score);
		ASSERT_MATCH(Algo::Prefix, false, dir, "f-oBarbaz", "f-o", 0, 3, score);
		ASSERT_MATCH(Algo::Prefix, false, dir, " fooBar", "foo", 1, 4, score);
		ASSERT_MATCH(Algo::Prefix, false, dir, " fooBar", " fo", 0, 3, score);
		ASSERT_MATCH(Algo::Prefix, false, dir, "     fo", "foo", -1, -1, 0);

		ASSERT_MATCH(Algo::Suffix, true, dir, "fooBarbaz", "Baz", -1, -1, 0);
		ASSERT_MATCH(Algo::Suffix, false, dir, "fooBarbaz", "Foo", -1, -1, 0);
		ASSERT_MATCH(Algo::Suffix, false, dir, "fooBarbaz", "baz", 6, 9, scoreMatch * 3 + bonusConsecutive * 2);
		ASSERT_MATCH(Algo::Suffix, false, dir, "fooBarBaZ", "baz", 6, 9, (scoreMatch + bonusCamel123) * 3 + bonusCamel123 * (bonusFirstCharMultiplier - 1));
		// trailing white space stripped
		ASSERT_MATCH(Algo::Suffix, false, dir, "fooBarbaz ", "baz", 6, 9, scoreMatch * 3 + bonusConsecutive * 2);
		// only when the pattern doesn't end with a space
		ASSERT_MATCH(Algo::Suffix, false, dir, "fooBarbaz ", "baz ", 6, 10, scoreMatch * 4 + bonusConsecutive * 2 + bonusBoundaryWhite);
	}
	// empty pattern
	for (bool dir : { true, false }) {
		ASSERT_MATCH(Algo::V1, true, dir, "foobar", "", 0, 0, 0);
		ASSERT_MATCH(Algo::V2, true, dir, "foobar", "", 0, 0, 0);
		ASSERT_MATCH(Algo::Exact, true, dir, "foobar", "", 0, 0, 0);
		ASSERT_MATCH(Algo::Prefix, true, dir, "foobar", "", 0, 0, 0);
		ASSERT_MATCH(Algo::Suffix, true, dir, "foobar", "", 6, 6, 0);
	}
}

void test_normalize() {
	for (Algo fn : { Algo::V1, Algo::V2, Algo::Prefix, Algo::Exact }) ASSERT_MATCH2(fn, false, true, true, "Só Danço Samba", "So", 0, 2, 62);
	for (Algo fn : { Algo::V1, Algo::V2 }) ASSERT_MATCH2(fn, false, true, true, "Só Danço Samba", "sodc", 0, 7, 97);
	for (Algo fn : { Algo::V1, Algo::V2, Algo::Prefix, Algo::Suffix, Algo::Exact, Algo::Equal })
		ASSERT_MATCH2(fn, false, true, true, "Danço", "danco", 0, 5, 140);
	// without normalization the accented letter does not match
	ASSERT_MATCH2(Algo::V2, false, false, true, "Danço", "danco", -1, -1, 0);
}

void test_long_strings() {
	// fzf's TestLongString (V2 falls back to V1 above its 100k-cell slab, with the same score)
	std::string bytes(UINT16_MAX * 2, 'x');
	bytes[UINT16_MAX] = 'z';
	ASSERT_MATCH(Algo::V2, true, true, bytes, "zx", UINT16_MAX, UINT16_MAX + 2, scoreMatch * 2 + bonusConsecutive);
	// TestLongStringWithNormalize
	const std::string text = std::string(30000, 'x') + " Min\xC3\xADmal example";
	ASSERT_MATCH2(Algo::V1, false, true, false, text, "minim", 30001, 30006, 140);
}

void test_positions_reused_buffers() {
	// fzf's TestResultPositionsWithReusedSlab: ties in the backtrace do not depend on a previous match's data
	const std::u32string pattern = U"co/";
	std::vector<int> fresh, reused, dirty;
	fz::run(Algo::V2, fz::Scheme::Default, false, false, true, "core_color/view/server.txt", pattern, &fresh);
	fz::run(Algo::V2, fz::Scheme::Default, false, false, true, "completion/keybinding/client/handler/writer_index.txt", pattern, &dirty);
	fz::run(Algo::V2, fz::Scheme::Default, false, false, true, "core_color/view/server.txt", pattern, &reused);
	CHECK(!fresh.empty());
	CHECK(fresh == reused);
}

// V1 and V2 agree on whether there is a match; V2 gives the same score and end with or without the
// positions, and one position per character of the pattern (V2's score can be below V1's: a tie of
// match and gap resets the gap to its start penalty, as in fzf)
void test_v1_v2_consistency() {
	const char* words[] = { "src", "main", "core", "config", "parser", "render", "server", "client", "index", "handler", "util", "list" };
	const char* exts[] = { ".go", ".rb", ".py", ".md", ".c", ".txt" };
	uint32_t seed = 12345;
	auto next = [&](int n) {
		seed = seed * 1664525u + 1013904223u;
		return static_cast<int>((seed >> 8) % static_cast<uint32_t>(n));
	};
	const char* pats[] = { "co", "ab", "sr", "a/", "_c", "re", "er", "smc", "cfg", "srvh", "lst.", "mainc" };
	int checked = 0;
	bool ok = true;
	for (int i = 0; i < 2000; ++i) {
		std::string s;
		const int depth = 2 + next(4);
		for (int d = 0; d < depth; ++d) {
			if (d > 0) s += '/';
			s += words[next(12)];
			if (next(5) == 0) s += std::string("_") + words[next(12)];
		}
		s += exts[next(6)];
		for (const char* p : pats) {
			const std::u32string pattern = fz::decode(p);
			for (bool fwd : { true, false }) {
				const fz::Result v1 = fz::run(Algo::V1, fz::Scheme::Default, false, false, fwd, s, pattern);
				std::vector<int> pos;
				const fz::Result v2 = fz::run(Algo::V2, fz::Scheme::Default, false, false, fwd, s, pattern, &pos);
				const fz::Result v2n = fz::run(Algo::V2, fz::Scheme::Default, false, false, fwd, s, pattern);
				ok = ok && (v1.start >= 0) == (v2.start >= 0) && v2.score == v2n.score && v2.end == v2n.end;
				if (v2.start >= 0) ok = ok && pos.size() == pattern.size() && v2.end <= static_cast<int>(s.size());
				++checked;
			}
		}
	}
	CHECK(ok);
	CHECK(checked > 0);
}

// ---------------------------------------------------------------------------
//  Pattern: extended search, smart case, UTF-8
// ---------------------------------------------------------------------------

void test_pattern_syntax() {
	using Type = fz::Pattern::Type;
	{
		const fz::Pattern p("foo 'bar ^baz qux$ !nope ^eq$ 'bound'");
		const auto& sets = p.sets();
		CHECK(sets.size() == 7);
		if (sets.size() == 7) {
			CHECK(sets[0][0].type == Type::Fuzzy && sets[0][0].text == U"foo");
			CHECK(sets[1][0].type == Type::Exact && sets[1][0].text == U"bar");
			CHECK(sets[2][0].type == Type::Prefix && sets[2][0].text == U"baz");
			CHECK(sets[3][0].type == Type::Suffix && sets[3][0].text == U"qux");
			CHECK(sets[4][0].type == Type::Exact && sets[4][0].inverse && sets[4][0].text == U"nope");
			CHECK(sets[5][0].type == Type::Equal && sets[5][0].text == U"eq");
			CHECK(sets[6][0].type == Type::ExactBoundary && sets[6][0].text == U"bound");
		}
	}
	{
		// OR, "\ " a literal space, !' an inverse fuzzy term, spaces around
		const fz::Pattern p("  a | b  c\\ d !'xy ");
		const auto& sets = p.sets();
		CHECK(sets.size() == 3);
		if (sets.size() == 3) {
			CHECK(sets[0].size() == 2 && sets[0][0].text == U"a" && sets[0][1].text == U"b");
			CHECK(sets[1].size() == 1 && sets[1][0].text == U"c d");
			CHECK(sets[2][0].inverse && sets[2][0].type == Type::Fuzzy);
		}
	}
	CHECK(fz::Pattern("").empty());
	CHECK(fz::Pattern("   ").empty());
	// smart case: a term with an uppercase letter is case-sensitive, the others not
	{
		const fz::Pattern p("Foo bar");
		CHECK(p.sets()[0][0].case_sensitive && !p.sets()[1][0].case_sensitive);
		CHECK(p.score("Foo/BAR").has_value());
		CHECK(!p.score("foo/bar").has_value());
	}

	// AND of the terms, any order
	CHECK(fz::score("agent view", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("view agent", "src/session/agent_view.cpp").has_value());
	CHECK(!fz::score("agent zzz", "src/session/agent_view.cpp").has_value());
	// exact, prefix, suffix, negation, OR
	CHECK(!fz::score("'agvi", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("'nt_vi", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("^src", "src/session/agent_view.cpp").has_value());
	CHECK(!fz::score("^session", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score(".cpp$", "src/session/agent_view.cpp").has_value());
	CHECK(!fz::score(".hpp$", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("agent !hpp", "src/session/agent_view.cpp").has_value());
	CHECK(!fz::score("agent !cpp", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("zzz | view", "src/session/agent_view.cpp").has_value());
	CHECK(fz::score("^src/session/agent_view.cpp$", "src/session/agent_view.cpp").has_value());
	// the score of several terms is their sum
	const int a = *fz::score("agent", "src/session/agent_view.cpp");
	const int b = *fz::score("view", "src/session/agent_view.cpp");
	CHECK(*fz::score("agent view", "src/session/agent_view.cpp") == a + b);
	// the empty query matches everything with 0
	CHECK(fz::score("", "anything") == 0);
}

void test_positions_utf8() {
	std::vector<int> pos;
	// ASCII: byte offsets
	CHECK(fz::score("fbb", "foo bar baz", fz::Scheme::Default, &pos).has_value());
	CHECK((pos == std::vector<int>{ 0, 4, 8 }));
	// UTF-8: code points matched, positions in bytes (é is 2 bytes)
	const std::string text = "caf\xC3\xA9_m\xC3\xBCller.txt"; // café_müller.txt
	CHECK(fz::score("cml", text, fz::Scheme::Default, &pos).has_value());
	CHECK((pos == std::vector<int>{ 0, 6, 9 }));
	// diacritics: "e" finds "é", "u" finds "ü"; an accented query is exact about it
	CHECK(fz::score("cafe", text, fz::Scheme::Default, &pos).has_value());
	CHECK((pos == std::vector<int>{ 0, 1, 2, 3 }));
	CHECK(fz::score("muller", text).has_value());
	CHECK(fz::score("m\xC3\xBCller", text).has_value());
	CHECK(!fz::score("m\xC3\xBCller", "muller.txt").has_value());
	// smart case on non-ASCII letters: É is uppercase
	CHECK(fz::score("\xC3\xA9t\xC3\xA9", "\xC3\x89T\xC3\x89").has_value());
	CHECK(!fz::score("\xC3\x89T\xC3\x89", "\xC3\xA9t\xC3\xA9").has_value());
	// Cyrillic / CJK (no breakage on multibyte text)
	CHECK(fz::score("\xD0\xBF\xD1\x80\xD0\xB8", "\xD0\x9F\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82").has_value()); // при / Привет
	CHECK(fz::score("\xE6\x97\xA5\xE8\xAA\x9E", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E.md", fz::Scheme::Default, &pos).has_value()); // 日語 / 日本語.md
	CHECK((pos == std::vector<int>{ 0, 6 }));
	// invalid UTF-8 does not crash, nor match what is not there
	CHECK(!fz::score("abc", std::string("\xFF\xFE\xC3", 3)).has_value());
	CHECK(fz::score("ab", std::string("a\xFF" "b", 3)).has_value());
}

// ---------------------------------------------------------------------------
//  Ranking
// ---------------------------------------------------------------------------

std::vector<std::string> ranked(std::string_view query, const std::vector<std::string>& items, fz::Scheme scheme, size_t limit = 10) {
	const fz::Pattern p(query, scheme);
	std::vector<fz::Hit> hits;
	for (size_t i = 0; i < items.size(); ++i) {
		if (auto h = p.hit(items[i], static_cast<uint32_t>(i))) hits.push_back(*h);
	}
	fz::keep_best(hits, limit);
	std::vector<std::string> out;
	for (const fz::Hit& h : hits) out.push_back(items[h.index]);
	return out;
}

void test_tiebreaks() {
	// equal scores: Default by length then order; Path by the distance to the file name first
	{
		const fz::Hit a{ 50, 0, 10, 3 }, b{ 50, 0, 12, 1 };
		CHECK(fz::better(a, b));
		const fz::Hit c{ 50, 0, 10, 1 };
		CHECK(fz::better(c, a));
		const fz::Hit d{ 51, 0, 99, 9 };
		CHECK(fz::better(d, a));
	}
	{
		// fzf --scheme=path: "foo" starts the file name in a/foo.c, starts a folder in foo/a.c
		const auto r = ranked("foo", { "foo/zzz.c", "a/foo.c" }, fz::Scheme::Path);
		CHECK(r.size() == 2 && r[0] == "a/foo.c");
	}
	{
		// the empty pattern: everything, in the original order
		const auto r = ranked("", { "b", "aaaa", "c" }, fz::Scheme::Path);
		CHECK((r == std::vector<std::string>{ "b", "aaaa", "c" }));
	}
	{
		const auto r = ranked("abc", { "xx abc yy", "abc" }, fz::Scheme::Default);
		CHECK(r.size() == 2 && r[0] == "abc");
	}
}

const std::vector<std::string>& sample_paths() {
	static const std::vector<std::string> paths = {
		"CMakeLists.txt",
		"README.md",
		"docs/features.md",
		"src/app/editor_app.cpp",
		"src/app/editor_app.hpp",
		"src/app/editor_bridge.cpp",
		"src/app/odin_main.cpp",
		"src/app/main.cpp",
		"src/app/settings_modal.cpp",
		"src/core/config.cpp",
		"src/core/fuzzy.cpp",
		"src/core/fuzzy.hpp",
		"src/features/index_search.cpp",
		"src/features/palette.cpp",
		"src/session/agent_view.cpp",
		"src/session/agent_view.hpp",
		"src/session/agent_view_engine.cpp",
		"src/session/agent_session.cpp",
		"src/session/mention_picker.cpp",
		"src/session/resume_picker.cpp",
		"src/workspace/workspace.cpp",
		"src/workspace/workspace.hpp",
		"src/workspace/workspace_list.cpp",
		"src/workspace/workspace_start.cpp",
		"src/workspace/workspaces_panel.cpp",
		"src/workspace/scope_reach.cpp",
		"third_party/raven/src/widgets/view.c",
		"tests/unit_workspaces.cpp",
		"tests/unit_fuzzy.cpp",
		"ui/panels/workspace_start.xml",
	};
	return paths;
}

void test_path_ranking() {
	const auto& paths = sample_paths();
	auto first = [&](std::string_view q) {
		const auto r = ranked(q, paths, fz::Scheme::Path, 1);
		return r.empty() ? std::string() : r.front();
	};
	CHECK(first("odin") == "src/app/odin_main.cpp");
	// as fzf --scheme=path: the "s" of "_start" is a word start, so workspace_start.cpp comes first,
	// workspace.cpp right after it (the scorer before ranked them the same way)
	{
		const auto r = ranked("wscpp", paths, fz::Scheme::Path, 2);
		CHECK(r.size() == 2 && r[0] == "src/workspace/workspace_start.cpp" && r[1] == "src/workspace/workspace.cpp");
		CHECK(first("workspacecpp") == "src/workspace/workspace.cpp");
	}
	CHECK(first("agview") == "src/session/agent_view.cpp");
	CHECK(first("agent view") == "src/session/agent_view.cpp");
	CHECK(first("fuzzy") == "src/core/fuzzy.cpp");
	CHECK(first("fuzhpp") == "src/core/fuzzy.hpp");
	CHECK(first("edapp") == "src/app/editor_app.cpp");
	CHECK(first("resume") == "src/session/resume_picker.cpp");
	CHECK(first("main") == "src/app/main.cpp");
	// the same score: the shorter path first (fzf's length tiebreak)
	{
		const auto r = ranked("wsstart", paths, fz::Scheme::Path, 2);
		CHECK(r.size() == 2 && r[0] == "ui/panels/workspace_start.xml" && r[1] == "src/workspace/workspace_start.cpp");
		CHECK(first("wsstart cpp") == "src/workspace/workspace_start.cpp");
	}
	CHECK(first("cmake") == "CMakeLists.txt");
	CHECK(first("featmd") == "docs/features.md");
	CHECK(first("uwork") == "tests/unit_workspaces.cpp");
	// the file name's match wins over one spread over the folders
	const auto r = ranked("view", paths, fz::Scheme::Path, 3);
	CHECK(r.size() == 3 && r[0] == "third_party/raven/src/widgets/view.c");
	CHECK(ranked("qqq", paths, fz::Scheme::Path).empty());
}

void test_default_ranking() {
	// commands of the palette
	const std::vector<std::string> titles = { "File: Open File", "View: Toggle Terminal", "Go to Symbol in File", "Git: Open Changes",
		"Toggle Explorer", "Format Document", "File: Save", "Terminal: New Terminal" };
	CHECK(ranked("tt", titles, fz::Scheme::Default, 1).front() == "View: Toggle Terminal");
	CHECK(ranked("save", titles, fz::Scheme::Default, 1).front() == "File: Save");
	CHECK(ranked("newterm", titles, fz::Scheme::Default, 1).front() == "Terminal: New Terminal");
	CHECK(ranked("fmt", titles, fz::Scheme::Default, 1).front() == "Format Document");
}

} // namespace

int main() {
	test_fuzzy_match();
	test_fuzzy_match_backward();
	test_exact_match_naive();
	test_prefix_suffix_equal();
	test_normalize();
	test_long_strings();
	test_positions_reused_buffers();
	test_v1_v2_consistency();
	test_pattern_syntax();
	test_positions_utf8();
	test_tiebreaks();
	test_path_ranking();
	test_default_ranking();
	std::fprintf(stderr, "unit_fuzzy: %d checks, %d failed\n", g_checks, g_failures);
	return g_failures == 0 ? 0 : 1;
}
