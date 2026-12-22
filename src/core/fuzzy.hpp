// Fuzzy matching and ranking: a C++ port of fzf's scoring (https://github.com/junegunn/fzf,
// src/algo/algo.go, src/pattern.go and the tiebreaks of src/result.go; MIT License, Copyright (c)
// 2013-2026 Junegunn Choi; THIRD_PARTY_NOTICES.md). One module for every picker of the editor: quick
// open, the command palette, the mention picker, find_files for the bots, the session / workspace /
// folder lists, the slash picker, the symbol pickers.
//
// - FuzzyMatchV2: a modified Smith-Waterman (the best alignment under fzf's bonuses: word boundaries
//   after a space / a delimiter / a non-word character, camelCase, letter->digit, the first character
//   worth double, consecutive runs; gaps cost 3 then 1 per character), with FuzzyMatchV1 (greedy, O(n))
//   as the fallback for long texts (n*m above fzf's slab: 100k cells) as fzf does.
// - fzf's extended search: space-separated terms all match (AND), 'exact, ^prefix, suffix$, ^equal$,
//   'boundary', !negation, a | b (OR); "\ " a literal space. Smart case: a term with an uppercase letter
//   is case-sensitive. Latin letters with diacritics match their plain letter ("so" finds "Só").
// - Schemes as fzf's --scheme: Path (file paths: '/' is the only delimiter, a word start after '/'
//   counts the most; ties by the match's distance to the file name, then by length), Default (ties by
//   length), History.
// - UTF-8: matched by code points (ASCII text takes a byte fast path); positions are byte offsets.
//
// Thread safe: a Pattern is immutable once built; its scratch buffers are per thread.
#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <optional>
#include <vector>

namespace ed::fuzzy {

enum class Scheme : uint8_t { Default, Path, History };

// fzf's algo.Result: code point offsets of the match, its score (start/end -1: no match)
struct Result {
	int start = -1;
	int end = -1;
	int score = 0;
};

// fzf's algorithms as they are (for the tests against fzf's own cases): `pattern` is lowercase when
// !case_sensitive and already normalized when normalize; `positions` (optional) gets the code point
// indices, in fzf's order (V2: last first). forward false: fzf's backward matching (its path scheme)
enum class Algo : uint8_t { V1, V2, Exact, ExactBoundary, Prefix, Suffix, Equal };
Result run(Algo algo, Scheme scheme, bool case_sensitive, bool normalize, bool forward, std::string_view text, std::u32string_view pattern,
	std::vector<int>* positions = nullptr);

// the score, then the tiebreaks of fzf's scheme, then the order of the candidates: lower is worse
struct Hit {
	int score = 0;
	uint16_t pathname = 0; // Path: the match's distance to the last '/' (0xFFFF: starts before it)
	uint16_t length = 0;   // code points, surrounding spaces trimmed
	uint32_t index = 0;
};

// fzf's order: higher score; then (Path) a match nearer the file name; then shorter; then earlier
bool better(const Hit& a, const Hit& b);

class Pattern {
public:
	Pattern() = default;
	explicit Pattern(std::string_view query, Scheme scheme = Scheme::Default);

	bool empty() const { return sets_.empty(); }
	Scheme scheme() const { return scheme_; }

	// nullopt: no match. positions: byte offsets of the matched characters in text, ascending
	std::optional<int> score(std::string_view text, std::vector<int>* positions = nullptr) const;
	// with the tiebreaks (the empty pattern: every text, score 0, in index order)
	std::optional<Hit> hit(std::string_view text, uint32_t index, std::vector<int>* positions = nullptr) const;

	enum class Type : uint8_t { Fuzzy, Exact, ExactBoundary, Prefix, Suffix, Equal };
	struct Term {
		Type type = Type::Fuzzy;
		bool inverse = false;
		bool case_sensitive = false;
		bool normalize = false;
		std::u32string text;
	};
	const std::vector<std::vector<Term>>& sets() const { return sets_; }

private:
	struct Outcome;
	bool run(std::string_view text, Outcome& out, std::vector<int>* positions, bool tiebreak) const;

	Scheme scheme_ = Scheme::Default;
	std::vector<std::vector<Term>> sets_; // AND of sets, OR within a set
};

// the best `limit` of hits, in order (partial sort)
void keep_best(std::vector<Hit>& hits, size_t limit);

// one-off: score of a query against one text (builds the pattern; lists of a few hundred items)
std::optional<int> score(std::string_view query, std::string_view text, Scheme scheme = Scheme::Default,
	std::vector<int>* positions = nullptr);

// UTF-8 code points <-> the lowercase used by the matcher (smart case, tests)
std::u32string decode(std::string_view utf8);
char32_t to_lower(char32_t c);

} // namespace ed::fuzzy
