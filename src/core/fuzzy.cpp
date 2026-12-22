// Fuzzy matching: a port of fzf's src/algo/algo.go (FuzzyMatchV1, FuzzyMatchV2, ExactMatchNaive,
// ExactMatchBoundary, PrefixMatch, SuffixMatch, EqualMatch), src/algo/normalize.go (the table below),
// the term parsing / AND-OR matching of src/pattern.go and the tiebreaks of src/result.go.
//
// fzf: https://github.com/junegunn/fzf, The MIT License (MIT), Copyright (c) 2013-2026 Junegunn Choi.
// Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
// associated documentation files (the "Software"), to deal in the Software without restriction,
// including without limitation the rights to use, copy, modify, merge, publish, distribute,
// sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions: The above copyright notice and this
// permission notice shall be included in all copies or substantial portions of the Software.
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
// NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
// NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
// OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
// CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
//
// Differences from fzf: forward matching only (fzf's default); no NFD alternative of the query; the
// Unicode classes of non-ASCII characters (lower / upper / letter / number / space) and lowercasing
// come from compact tables of the common scripts (Latin, Greek, Cyrillic, Armenian, CJK, ...) instead
// of Go's unicode package. Scores, positions and order are fzf's otherwise (tests/unit_fuzzy.cpp).
#include "core/fuzzy.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <utility>

namespace ed::fuzzy {

namespace {

// ---------------------------------------------------------------------------
//  Unicode (the part of Go's unicode package fzf relies on, for the common scripts)
// ---------------------------------------------------------------------------

struct Fold {
	char32_t from;
	char32_t to;
};

// src/algo/normalize.go: Latin letters with diacritics (and fullwidth forms) -> ASCII
constexpr Fold kNormalized[] = {
	{0x00C0, 65}, {0x00C1, 65}, {0x00C2, 65}, {0x00C3, 65}, {0x00C4, 65}, {0x00C5, 65}, {0x00C7, 67}, {0x00C8, 69},
	{0x00C9, 69}, {0x00CA, 69}, {0x00CB, 69}, {0x00CC, 73}, {0x00CD, 73}, {0x00CE, 73}, {0x00CF, 73}, {0x00D1, 78},
	{0x00D2, 79}, {0x00D3, 79}, {0x00D4, 79}, {0x00D5, 79}, {0x00D6, 79}, {0x00D8, 79}, {0x00D9, 85}, {0x00DA, 85},
	{0x00DB, 85}, {0x00DC, 85}, {0x00DD, 89}, {0x00DF, 115}, {0x00E0, 97}, {0x00E1, 97}, {0x00E2, 97}, {0x00E3, 97},
	{0x00E4, 97}, {0x00E5, 97}, {0x00E7, 99}, {0x00E8, 101}, {0x00E9, 101}, {0x00EA, 101}, {0x00EB, 101}, {0x00EC, 105},
	{0x00ED, 105}, {0x00EE, 105}, {0x00EF, 105}, {0x00F1, 110}, {0x00F2, 111}, {0x00F3, 111}, {0x00F4, 111}, {0x00F5, 111},
	{0x00F6, 111}, {0x00F8, 111}, {0x00F9, 117}, {0x00FA, 117}, {0x00FB, 117}, {0x00FC, 117}, {0x00FD, 121}, {0x00FF, 121},
	{0x0101, 97}, {0x0103, 97}, {0x0105, 97}, {0x0107, 99}, {0x0109, 99}, {0x010B, 99}, {0x010D, 99}, {0x010F, 100},
	{0x0111, 100}, {0x0113, 101}, {0x0115, 101}, {0x0117, 101}, {0x0119, 101}, {0x011B, 101}, {0x011D, 103}, {0x011F, 103},
	{0x0121, 103}, {0x0123, 103}, {0x0125, 104}, {0x0127, 104}, {0x0129, 105}, {0x012B, 105}, {0x012D, 105}, {0x012F, 105},
	{0x0130, 73}, {0x0131, 105}, {0x0135, 106}, {0x0137, 107}, {0x013A, 108}, {0x013C, 108}, {0x013E, 108}, {0x0140, 108},
	{0x0142, 108}, {0x0144, 110}, {0x0146, 110}, {0x0148, 110}, {0x014D, 111}, {0x014F, 111}, {0x0151, 111}, {0x0155, 114},
	{0x0157, 114}, {0x0159, 114}, {0x015B, 115}, {0x015D, 115}, {0x015F, 115}, {0x0161, 115}, {0x0163, 116}, {0x0165, 116},
	{0x0167, 116}, {0x0169, 117}, {0x016B, 117}, {0x016D, 117}, {0x016F, 117}, {0x0171, 117}, {0x0173, 117}, {0x0175, 119},
	{0x0177, 121}, {0x0178, 89}, {0x017A, 122}, {0x017C, 122}, {0x017E, 122}, {0x017F, 115}, {0x0180, 98}, {0x0181, 66},
	{0x0183, 98}, {0x0186, 79}, {0x0188, 99}, {0x0189, 68}, {0x018A, 68}, {0x018C, 100}, {0x018E, 69}, {0x0190, 69},
	{0x0192, 102}, {0x0193, 71}, {0x0197, 73}, {0x0199, 107}, {0x019A, 108}, {0x019C, 77}, {0x019D, 78}, {0x019E, 110},
	{0x019F, 79}, {0x01A1, 111}, {0x01A5, 112}, {0x01AB, 116}, {0x01AD, 116}, {0x01AE, 84}, {0x01B0, 117}, {0x01B2, 86},
	{0x01B4, 121}, {0x01B6, 122}, {0x01CE, 97}, {0x01D0, 105}, {0x01D2, 111}, {0x01D4, 117}, {0x01DD, 101}, {0x01E5, 103},
	{0x01E7, 103}, {0x01E9, 107}, {0x01EB, 111}, {0x01F0, 106}, {0x01F5, 103}, {0x01F9, 110}, {0x0201, 97}, {0x0203, 97},
	{0x0205, 101}, {0x0207, 101}, {0x0209, 105}, {0x020B, 105}, {0x020D, 111}, {0x020F, 111}, {0x0211, 114}, {0x0213, 114},
	{0x0215, 117}, {0x0217, 117}, {0x0219, 115}, {0x021B, 116}, {0x021F, 104}, {0x0220, 78}, {0x0221, 100}, {0x0225, 122},
	{0x0227, 97}, {0x0229, 101}, {0x022F, 111}, {0x0233, 121}, {0x0234, 108}, {0x0235, 110}, {0x0236, 116}, {0x0237, 106},
	{0x023A, 65}, {0x023B, 67}, {0x023C, 99}, {0x023D, 76}, {0x023E, 84}, {0x023F, 115}, {0x0240, 122}, {0x0243, 66},
	{0x0244, 85}, {0x0245, 86}, {0x0246, 69}, {0x0247, 101}, {0x0248, 74}, {0x0249, 106}, {0x024A, 81}, {0x024B, 113},
	{0x024C, 82}, {0x024D, 114}, {0x024E, 89}, {0x024F, 121}, {0x0250, 97}, {0x0251, 97}, {0x0253, 98}, {0x0254, 111},
	{0x0255, 99}, {0x0256, 100}, {0x0257, 100}, {0x0258, 101}, {0x025B, 101}, {0x025C, 101}, {0x025D, 101}, {0x025E, 101},
	{0x025F, 106}, {0x0260, 103}, {0x0261, 103}, {0x0262, 71}, {0x0265, 104}, {0x0266, 104}, {0x0268, 105}, {0x026A, 73},
	{0x026B, 108}, {0x026C, 108}, {0x026D, 108}, {0x026F, 109}, {0x0270, 109}, {0x0271, 109}, {0x0272, 110}, {0x0273, 110},
	{0x0274, 78}, {0x0275, 111}, {0x0279, 114}, {0x027A, 114}, {0x027B, 114}, {0x027C, 114}, {0x027D, 114}, {0x027E, 114},
	{0x027F, 114}, {0x0280, 82}, {0x0281, 82}, {0x0282, 115}, {0x0287, 116}, {0x0288, 116}, {0x0289, 117}, {0x028B, 118},
	{0x028C, 118}, {0x028D, 119}, {0x028E, 121}, {0x028F, 89}, {0x0290, 122}, {0x0291, 122}, {0x0297, 99}, {0x0299, 66},
	{0x029A, 101}, {0x029B, 71}, {0x029C, 72}, {0x029D, 106}, {0x029E, 107}, {0x029F, 76}, {0x02A0, 113}, {0x02AE, 104},
	{0x0363, 97}, {0x0364, 101}, {0x0365, 105}, {0x0366, 111}, {0x0367, 117}, {0x0368, 99}, {0x0369, 100}, {0x036A, 104},
	{0x036B, 109}, {0x036C, 114}, {0x036D, 116}, {0x036E, 118}, {0x036F, 120}, {0x1D00, 65}, {0x1D03, 66}, {0x1D04, 67},
	{0x1D05, 68}, {0x1D07, 69}, {0x1D08, 101}, {0x1D09, 105}, {0x1D0A, 74}, {0x1D0B, 75}, {0x1D0C, 76}, {0x1D0D, 77},
	{0x1D0E, 78}, {0x1D0F, 79}, {0x1D10, 79}, {0x1D11, 111}, {0x1D12, 111}, {0x1D13, 111}, {0x1D16, 111}, {0x1D17, 111},
	{0x1D18, 80}, {0x1D19, 82}, {0x1D1A, 82}, {0x1D1B, 84}, {0x1D1C, 85}, {0x1D1D, 117}, {0x1D1E, 117}, {0x1D1F, 109},
	{0x1D20, 86}, {0x1D21, 87}, {0x1D22, 90}, {0x1D62, 105}, {0x1D63, 114}, {0x1D64, 117}, {0x1D65, 118}, {0x1E01, 97},
	{0x1E03, 98}, {0x1E05, 98}, {0x1E07, 98}, {0x1E0B, 100}, {0x1E0D, 100}, {0x1E0F, 100}, {0x1E11, 100}, {0x1E13, 100},
	{0x1E19, 101}, {0x1E1B, 101}, {0x1E1F, 102}, {0x1E21, 103}, {0x1E23, 104}, {0x1E25, 104}, {0x1E27, 104}, {0x1E29, 104},
	{0x1E2B, 104}, {0x1E2D, 105}, {0x1E31, 107}, {0x1E33, 107}, {0x1E35, 107}, {0x1E37, 108}, {0x1E3B, 108}, {0x1E3D, 108},
	{0x1E3F, 109}, {0x1E41, 109}, {0x1E43, 109}, {0x1E45, 110}, {0x1E47, 110}, {0x1E49, 110}, {0x1E4B, 110}, {0x1E55, 112},
	{0x1E57, 112}, {0x1E59, 114}, {0x1E5B, 114}, {0x1E5F, 114}, {0x1E61, 115}, {0x1E63, 115}, {0x1E6B, 116}, {0x1E6D, 116},
	{0x1E6F, 116}, {0x1E71, 116}, {0x1E73, 117}, {0x1E75, 117}, {0x1E77, 117}, {0x1E7D, 118}, {0x1E7F, 118}, {0x1E81, 119},
	{0x1E83, 119}, {0x1E85, 119}, {0x1E87, 119}, {0x1E89, 119}, {0x1E8B, 120}, {0x1E8D, 120}, {0x1E8F, 121}, {0x1E91, 122},
	{0x1E93, 122}, {0x1E95, 122}, {0x1E96, 104}, {0x1E97, 116}, {0x1E98, 119}, {0x1E99, 121}, {0x1E9A, 97}, {0x1E9B, 115},
	{0x1EA1, 97}, {0x1EA3, 97}, {0x1EB9, 101}, {0x1EBB, 101}, {0x1EBD, 101}, {0x1EC9, 105}, {0x1ECB, 105}, {0x1ECD, 111},
	{0x1ECF, 111}, {0x1EE5, 117}, {0x1EE7, 117}, {0x1EF3, 121}, {0x1EF5, 121}, {0x1EF7, 121}, {0x1EF9, 121}, {0x2071, 105},
	{0x2095, 104}, {0x2096, 107}, {0x2097, 108}, {0x2098, 109}, {0x2099, 110}, {0x209A, 112}, {0x209B, 115}, {0x209C, 116},
	{0x2184, 99}, {0xFF01, 33}, {0xFF02, 34}, {0xFF03, 35}, {0xFF04, 36}, {0xFF05, 37}, {0xFF06, 38}, {0xFF07, 39},
	{0xFF08, 40}, {0xFF09, 41}, {0xFF0A, 42}, {0xFF0B, 43}, {0xFF0C, 44}, {0xFF0D, 45}, {0xFF0E, 46}, {0xFF0F, 47},
	{0xFF10, 48}, {0xFF11, 49}, {0xFF12, 50}, {0xFF13, 51}, {0xFF14, 52}, {0xFF15, 53}, {0xFF16, 54}, {0xFF17, 55},
	{0xFF18, 56}, {0xFF19, 57}, {0xFF1A, 58}, {0xFF1B, 59}, {0xFF1C, 60}, {0xFF1D, 61}, {0xFF1E, 62}, {0xFF1F, 63},
	{0xFF20, 64}, {0xFF21, 65}, {0xFF22, 66}, {0xFF23, 67}, {0xFF24, 68}, {0xFF25, 69}, {0xFF26, 70}, {0xFF27, 71},
	{0xFF28, 72}, {0xFF29, 73}, {0xFF2A, 74}, {0xFF2B, 75}, {0xFF2C, 76}, {0xFF2D, 77}, {0xFF2E, 78}, {0xFF2F, 79},
	{0xFF30, 80}, {0xFF31, 81}, {0xFF32, 82}, {0xFF33, 83}, {0xFF34, 84}, {0xFF35, 85}, {0xFF36, 86}, {0xFF37, 87},
	{0xFF38, 88}, {0xFF39, 89}, {0xFF3A, 90}, {0xFF3B, 91}, {0xFF3C, 92}, {0xFF3D, 93}, {0xFF3E, 94}, {0xFF3F, 95},
	{0xFF40, 96}, {0xFF41, 97}, {0xFF42, 98}, {0xFF43, 99}, {0xFF44, 100}, {0xFF45, 101}, {0xFF46, 102}, {0xFF47, 103},
	{0xFF48, 104}, {0xFF49, 105}, {0xFF4A, 106}, {0xFF4B, 107}, {0xFF4C, 108}, {0xFF4D, 109}, {0xFF4E, 110}, {0xFF4F, 111},
	{0xFF50, 112}, {0xFF51, 113}, {0xFF52, 114}, {0xFF53, 115}, {0xFF54, 116}, {0xFF55, 117}, {0xFF56, 118}, {0xFF57, 119},
	{0xFF58, 120}, {0xFF59, 121}, {0xFF5A, 122}, {0xFF5B, 123}, {0xFF5C, 124}, {0xFF5D, 125}, {0xFF5E, 126}, {0xFF61, 46},
};

char32_t normalize_rune(char32_t r) {
	if (r < 0x00C0 || r > 0xFF61) return r;
	const auto it = std::lower_bound(std::begin(kNormalized), std::end(kNormalized), r, [](const Fold& f, char32_t c) { return f.from < c; });
	return it != std::end(kNormalized) && it->from == r ? it->to : r;
}

bool in(char32_t c, char32_t lo, char32_t hi) { return c >= lo && c <= hi; }

char32_t lower_of(char32_t c) {
	if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
	if (c < 0x100) return (in(c, 0xC0, 0xDE) && c != 0xD7) ? c + 32 : c;
	if (c < 0x180) {
		if (c == 0x130) return 'i';
		if (c == 0x178) return 0xFF;
		if (in(c, 0x139, 0x148) || in(c, 0x179, 0x17E)) return (c & 1) ? c + 1 : c;
		if (c == 0x138 || c == 0x149 || c == 0x17F) return c;
		return (c & 1) ? c : c + 1;
	}
	if (c < 0x250) {
		if (in(c, 0x1CD, 0x1DC)) return (c & 1) ? c + 1 : c;
		if (in(c, 0x1DE, 0x1EF) || in(c, 0x1F8, 0x21F) || in(c, 0x222, 0x233) || in(c, 0x246, 0x24F)) return (c & 1) ? c : c + 1;
		return c;
	}
	if (in(c, 0x370, 0x3FF)) {
		if (in(c, 0x391, 0x3AB) && c != 0x3A2) return c + 32;
		if (c == 0x386) return 0x3AC;
		if (in(c, 0x388, 0x38A)) return c + 37;
		if (c == 0x38C) return 0x3CC;
		if (c == 0x38E || c == 0x38F) return c + 63;
		return c;
	}
	if (in(c, 0x400, 0x52F)) {
		if (c < 0x410) return c + 80;
		if (c < 0x430) return c + 32;
		if (in(c, 0x460, 0x481) || in(c, 0x48A, 0x4BF) || in(c, 0x4D0, 0x52F)) return (c & 1) ? c : c + 1;
		if (c == 0x4C0) return 0x4CF;
		if (in(c, 0x4C1, 0x4CE)) return (c & 1) ? c + 1 : c;
		return c;
	}
	if (in(c, 0x531, 0x556)) return c + 48;
	if (in(c, 0x10A0, 0x10C5)) return c + 7264; // Georgian
	if (in(c, 0x1E00, 0x1E95) || in(c, 0x1EA0, 0x1EFF)) return (c & 1) ? c : c + 1;
	if (c == 0x1E9E) return 0xDF;
	if (c == 0x212A) return 'k';
	if (c == 0x212B) return 0xE5;
	if (in(c, 0x2160, 0x216F)) return c + 16; // Roman numerals
	if (in(c, 0x24B6, 0x24CF)) return c + 26; // circled letters
	if (in(c, 0xFF21, 0xFF3A)) return c + 32;
	return c;
}

bool is_upper(char32_t c) { return lower_of(c) != c; }

bool is_lower(char32_t c) {
	if (c < 0x80) return c >= 'a' && c <= 'z';
	if (c < 0x100) return c == 0xB5 || (c >= 0xDF && c != 0xF7);
	if (c < 0x250) return !is_upper(c) && !in(c, 0x1BB, 0x1BB) && !in(c, 0x1C0, 0x1C3);
	if (c < 0x2B0) return true; // IPA extensions
	if (in(c, 0x370, 0x3FF)) return in(c, 0x3AC, 0x3CE) || in(c, 0x3D0, 0x3FF);
	if (in(c, 0x400, 0x52F)) return !is_upper(c) && !in(c, 0x482, 0x489);
	if (in(c, 0x560, 0x588)) return true;
	if (in(c, 0x10D0, 0x10FA)) return true;
	if (in(c, 0x1D00, 0x1D2B)) return true;
	if (in(c, 0x1E00, 0x1EFF)) return !is_upper(c);
	if (in(c, 0x1F00, 0x1FFF)) return true; // Greek extended (most of it lowercase)
	if (in(c, 0x2170, 0x217F) || in(c, 0x24D0, 0x24E9)) return true;
	return in(c, 0xFF41, 0xFF5A);
}

bool is_number(char32_t c) {
	if (c < 0x80) return c >= '0' && c <= '9';
	if (c < 0x100) return c == 0xB2 || c == 0xB3 || c == 0xB9 || in(c, 0xBC, 0xBE);
	static constexpr char32_t kRanges[][2] = { { 0x660, 0x669 }, { 0x6F0, 0x6F9 }, { 0x7C0, 0x7C9 }, { 0x966, 0x96F }, { 0x9E6, 0x9EF },
		{ 0xA66, 0xA6F }, { 0xAE6, 0xAEF }, { 0xB66, 0xB6F }, { 0xBE6, 0xBF2 }, { 0xC66, 0xC6F }, { 0xCE6, 0xCEF }, { 0xD66, 0xD6F },
		{ 0xE50, 0xE59 }, { 0xED0, 0xED9 }, { 0xF20, 0xF33 }, { 0x1040, 0x1049 }, { 0x17E0, 0x17E9 }, { 0x1810, 0x1819 },
		{ 0x2070, 0x2070 }, { 0x2074, 0x2079 }, { 0x2080, 0x2089 }, { 0x2150, 0x2189 }, { 0x2460, 0x249B }, { 0x24EA, 0x24FF },
		{ 0x2776, 0x2793 }, { 0x3007, 0x3007 }, { 0x3021, 0x3029 }, { 0x3038, 0x303A }, { 0x3192, 0x3195 }, { 0x3220, 0x3229 },
		{ 0x3248, 0x324F }, { 0x3251, 0x325F }, { 0x3280, 0x3289 }, { 0x32B1, 0x32BF }, { 0xFF10, 0xFF19 }, { 0x1D7CE, 0x1D7FF },
		{ 0x1F100, 0x1F10C } };
	for (const auto& r : kRanges) {
		if (c < r[0]) return false;
		if (c <= r[1]) return true;
	}
	return false;
}

bool is_space(char32_t c) {
	if (c < 0x80) return c == ' ' || (c >= '\t' && c <= '\r');
	return c == 0x85 || c == 0xA0 || c == 0x1680 || in(c, 0x2000, 0x200A) || c == 0x2028 || c == 0x2029 || c == 0x202F || c == 0x205F ||
		c == 0x3000;
}

// a letter without case (CJK, kana, Hangul, Hebrew, Arabic, Thai, Devanagari...): what is not
// punctuation, a symbol, a mark, an emoji or private use
bool is_letter(char32_t c) {
	if (c < 0x100) return c == 0xAA || c == 0xBA || (c >= 0xC0 && c != 0xD7 && c != 0xF7);
	static constexpr char32_t kNonLetters[][2] = { { 0x2C2, 0x2C5 }, { 0x2D2, 0x2DF }, { 0x2E5, 0x2EB }, { 0x2ED, 0x2ED },
		{ 0x2EF, 0x36F }, { 0x375, 0x375 }, { 0x37E, 0x37E }, { 0x384, 0x385 }, { 0x387, 0x387 }, { 0x482, 0x489 }, { 0x55A, 0x55F },
		{ 0x589, 0x5CF }, { 0x5F3, 0x61F }, { 0x64B, 0x66D }, { 0x6D4, 0x6D4 }, { 0x6D6, 0x6ED }, { 0x900, 0x903 }, { 0x93A, 0x93C },
		{ 0x93E, 0x94F }, { 0x951, 0x957 }, { 0x962, 0x970 }, { 0xE31, 0xE31 }, { 0xE34, 0xE3F }, { 0xE47, 0xE4F }, { 0xE5A, 0xE5B },
		{ 0x2000, 0x2BFF }, { 0x2E00, 0x2E7F }, { 0x2E80, 0x2FFF }, { 0x3000, 0x3004 }, { 0x3008, 0x3020 }, { 0x302A, 0x3030 },
		{ 0x303D, 0x303F }, { 0x3099, 0x309C }, { 0x30A0, 0x30A0 }, { 0x30FB, 0x30FB }, { 0x3200, 0x33FF }, { 0xD800, 0xF8FF },
		{ 0xFE00, 0xFE6F }, { 0xFF00, 0xFF20 }, { 0xFF3B, 0xFF40 }, { 0xFF5B, 0xFF65 }, { 0xFFF0, 0xFFFF }, { 0x1F000, 0x1FBFF },
		{ 0xE0000, 0x10FFFF } };
	for (const auto& r : kNonLetters) {
		if (c < r[0]) return true;
		if (c <= r[1]) return false;
	}
	return true;
}

// ---------------------------------------------------------------------------
//  Scoring constants and character classes (algo.go)
// ---------------------------------------------------------------------------

constexpr int16_t kScoreMatch = 16;
constexpr int16_t kScoreGapStart = -3;
constexpr int16_t kScoreGapExtension = -1;
constexpr int16_t kBonusBoundary = kScoreMatch / 2;
constexpr int16_t kBonusNonWord = kScoreMatch / 2;
constexpr int16_t kBonusCamel123 = kBonusBoundary + kScoreGapExtension;
constexpr int16_t kBonusConsecutive = -(kScoreGapStart + kScoreGapExtension);
constexpr int16_t kBonusFirstCharMultiplier = 2;
// fzf's slab (util.Slab, 100k int16): above n*m of that V2 falls back to V1
constexpr int64_t kSlab16Size = 100 * 1024;

enum CharClass : uint8_t { White, NonWord, Delimiter, Lower, Upper, Letter, Number };

struct Tables {
	int16_t boundary_white = kBonusBoundary + 2;
	int16_t boundary_delimiter = kBonusBoundary + 1;
	CharClass initial = White;
	CharClass ascii[128] = {};
	int16_t bonus[Number + 1][Number + 1] = {};

	int16_t bonus_for(CharClass prev, CharClass cls) const {
		if (cls >= NonWord) {
			switch (prev) {
			case White: return boundary_white;
			case Delimiter: return boundary_delimiter;
			case NonWord: return kBonusBoundary;
			default: break;
			}
		}
		if ((prev == Lower && cls == Upper) || (prev != Number && cls == Number)) return kBonusCamel123;
		switch (cls) {
		case NonWord:
		case Delimiter: return kBonusNonWord;
		case White: return boundary_white;
		default: return 0;
		}
	}
};

Tables make_tables(Scheme scheme) {
	Tables t;
	std::string_view delimiters = "/,:;|";
	switch (scheme) {
	case Scheme::Default:
		t.boundary_white = kBonusBoundary + 2;
		t.boundary_delimiter = kBonusBoundary + 1;
		break;
	case Scheme::Path:
		t.boundary_white = kBonusBoundary;
		t.boundary_delimiter = kBonusBoundary + 1;
#ifdef _WIN32
		delimiters = "\\/";
#else
		delimiters = "/";
#endif
		t.initial = Delimiter;
		break;
	case Scheme::History:
		t.boundary_white = kBonusBoundary;
		t.boundary_delimiter = kBonusBoundary;
		break;
	}
	constexpr std::string_view kWhite = " \t\n\v\f\r";
	for (int i = 0; i < 128; ++i) {
		const char c = static_cast<char>(i);
		CharClass cls = NonWord;
		if (c >= 'a' && c <= 'z') cls = Lower;
		else if (c >= 'A' && c <= 'Z') cls = Upper;
		else if (c >= '0' && c <= '9') cls = Number;
		else if (kWhite.find(c) != std::string_view::npos) cls = White;
		else if (delimiters.find(c) != std::string_view::npos) cls = Delimiter;
		t.ascii[i] = cls;
	}
	for (int i = 0; i <= Number; ++i) {
		for (int j = 0; j <= Number; ++j) t.bonus[i][j] = t.bonus_for(static_cast<CharClass>(i), static_cast<CharClass>(j));
	}
	return t;
}

const Tables& tables(Scheme scheme) {
	static const Tables all[3] = { make_tables(Scheme::Default), make_tables(Scheme::Path), make_tables(Scheme::History) };
	return all[static_cast<int>(scheme)];
}

CharClass class_of_non_ascii(char32_t c) {
	if (is_lower(c)) return Lower;
	if (is_upper(c)) return Upper;
	if (is_number(c)) return Number;
	if (is_letter(c)) return Letter;
	if (is_space(c)) return White;
	return NonWord; // the delimiters are ASCII
}

inline CharClass class_of(const Tables& t, char32_t c) { return c < 0x80 ? t.ascii[c] : class_of_non_ascii(c); }

// lowercase (case-insensitive) then normalized: the text side of a comparison in V1 / exact / scoring
inline char32_t fold(char32_t c, bool case_sensitive, bool normalize) {
	if (!case_sensitive) {
		if (c >= 'A' && c <= 'Z') c += 32;
		else if (c >= 0x80) c = lower_of(c);
	}
	if (normalize) c = normalize_rune(c);
	return c;
}

// ---------------------------------------------------------------------------
//  Per-thread buffers (fzf's slab)
// ---------------------------------------------------------------------------

struct Scratch {
	std::vector<int16_t> h0, c0, b, h, c;
	std::vector<int32_t> f;
	std::vector<char32_t> t;
	std::vector<char32_t> runes; // the decoded text (non-ASCII)
	std::vector<int> byte_of;    // rune -> byte offset (+ one past the end)
	std::vector<int> pos;
};

Scratch& scratch() {
	thread_local Scratch s;
	return s;
}

template <class V> typename V::value_type* sized(V& v, size_t n) {
	if (v.size() < n) v.resize(n);
	return v.data();
}

// a text as fzf's util.Chars: bytes (all ASCII) or code points
template <class C> struct Text {
	const C* p;
	int n;
	char32_t operator[](int i) const { return static_cast<char32_t>(p[i]); }
};

using Bytes = Text<unsigned char>;
using Runes = Text<char32_t>;

void push(std::vector<int>* pos, int i) {
	if (pos) pos->push_back(i);
}

// ---------------------------------------------------------------------------
//  Phase 1: the scope of a possible match (asciiFuzzyIndex)
// ---------------------------------------------------------------------------

// a letter of a case-insensitive pattern: both cases at once ((c | 0x20) == b only for b and b - 32)
int index_byte(const Bytes& text, bool case_sensitive, char32_t b, int from) {
	if (!case_sensitive && b >= 'a' && b <= 'z') {
		for (int i = from; i < text.n; ++i) {
			if ((text.p[i] | 0x20) == b) return i;
		}
		return -1;
	}
	if (from >= text.n) return -1;
	const auto* hit = static_cast<const unsigned char*>(std::memchr(text.p + from, static_cast<int>(b), static_cast<size_t>(text.n - from)));
	return hit ? static_cast<int>(hit - text.p) : -1;
}

int last_index_byte(const Bytes& text, bool case_sensitive, char32_t b, int from) {
	const unsigned char mask = !case_sensitive && b >= 'a' && b <= 'z' ? 0x20 : 0;
	for (int i = text.n - 1; i >= from; --i) {
		if ((text.p[i] | mask) == b) return i;
	}
	return -1;
}

std::pair<int, int> fuzzy_index(const Bytes& text, std::u32string_view pattern, bool case_sensitive, bool /*normalize*/) {
	for (char32_t r : pattern) {
		if (r >= 0x80) return { -1, -1 }; // not possible in ASCII text
	}
	int first = 0, idx = 0, last = 0;
	char32_t b = 0;
	for (size_t p = 0; p < pattern.size(); ++p) {
		b = pattern[p];
		idx = index_byte(text, case_sensitive, b, idx);
		if (idx < 0) return { -1, -1 };
		if (p == 0 && idx > 0) first = idx - 1; // step back to find the right bonus point
		last = idx;
		++idx;
	}
	// the last appearance of the last character of the pattern limits the scope
	if (last + 1 < text.n) {
		if (const int end = last_index_byte(text, case_sensitive, b, last + 1); end >= 0) return { first, end + 1 };
	}
	return { first, last + 1 };
}

// code points: the same scan on the folded text (what V2's phase 2 compares), so it never misses
std::pair<int, int> fuzzy_index(const Runes& text, std::u32string_view pattern, bool case_sensitive, bool normalize) {
	int first = 0, idx = 0, last = 0;
	for (size_t p = 0; p < pattern.size(); ++p) {
		const char32_t want = pattern[p];
		while (idx < text.n && fold(text[idx], case_sensitive, normalize) != want) ++idx;
		if (idx >= text.n) return { -1, -1 };
		if (p == 0 && idx > 0) first = idx - 1;
		last = idx;
		++idx;
	}
	const char32_t want = pattern.back();
	for (int i = text.n - 1; i > last; --i) {
		if (fold(text[i], case_sensitive, normalize) == want) return { first, i + 1 };
	}
	return { first, last + 1 };
}

// ---------------------------------------------------------------------------
//  calculateScore: V1's (and the exact matches') score, the same criteria as V2
// ---------------------------------------------------------------------------

template <class T>
int calculate_score(const Tables& tb, bool case_sensitive, bool normalize, const T& text, std::u32string_view pattern, int sidx, int eidx,
	std::vector<int>* pos) {
	size_t pidx = 0;
	int score = 0, consecutive = 0;
	bool in_gap = false;
	int16_t first_bonus = 0;
	CharClass prev = tb.initial;
	if (sidx > 0) prev = class_of(tb, text[sidx - 1]);
	for (int idx = sidx; idx < eidx; ++idx) {
		const char32_t raw = text[idx];
		const CharClass cls = class_of(tb, raw);
		const char32_t c = fold(raw, case_sensitive, normalize);
		if (pidx < pattern.size() && c == pattern[pidx]) {
			push(pos, idx);
			score += kScoreMatch;
			int16_t bonus = tb.bonus[prev][cls];
			if (consecutive == 0) {
				first_bonus = bonus;
			} else {
				if (bonus >= kBonusBoundary && bonus > first_bonus) first_bonus = bonus; // break consecutive chunk
				bonus = std::max({ bonus, first_bonus, kBonusConsecutive });
			}
			score += pidx == 0 ? bonus * kBonusFirstCharMultiplier : bonus;
			in_gap = false;
			++consecutive;
			++pidx;
		} else {
			score += in_gap ? kScoreGapExtension : kScoreGapStart;
			in_gap = true;
			consecutive = 0;
			first_bonus = 0;
		}
		prev = cls;
	}
	return score;
}

// ---------------------------------------------------------------------------
//  FuzzyMatchV1: greedy forward, then backward for a shorter occurrence
// ---------------------------------------------------------------------------

inline int index_at(int index, int max, bool forward) { return forward ? index : max - index - 1; }

template <class T>
Result fuzzy_v1(const Tables& tb, bool case_sensitive, bool normalize, bool forward, const T& text, std::u32string_view pattern,
	std::vector<int>* pos) {
	if (pattern.empty()) return { 0, 0, 0 };
	if (fuzzy_index(text, pattern, case_sensitive, normalize).first < 0) return {};
	const int n = text.n, m = static_cast<int>(pattern.size());
	int pidx = 0, sidx = -1, eidx = -1;
	for (int index = 0; index < n; ++index) {
		if (fold(text[index_at(index, n, forward)], case_sensitive, normalize) == pattern[static_cast<size_t>(index_at(pidx, m, forward))]) {
			if (sidx < 0) sidx = index;
			if (++pidx == m) {
				eidx = index + 1;
				break;
			}
		}
	}
	if (sidx < 0 || eidx < 0) return {};
	--pidx;
	for (int index = eidx - 1; index >= sidx; --index) {
		if (fold(text[index_at(index, n, forward)], case_sensitive, normalize) == pattern[static_cast<size_t>(index_at(pidx, m, forward))]) {
			if (--pidx < 0) {
				sidx = index;
				break;
			}
		}
	}
	if (!forward) {
		const int s = sidx;
		sidx = n - eidx;
		eidx = n - s;
	}
	const int score = calculate_score(tb, case_sensitive, normalize, text, pattern, sidx, eidx, pos);
	return { sidx, eidx, score };
}

// ---------------------------------------------------------------------------
//  FuzzyMatchV2: the optimal alignment (modified Smith-Waterman)
// ---------------------------------------------------------------------------

template <class T>
Result fuzzy_v2(const Tables& tb, bool case_sensitive, bool normalize, bool forward, const T& input, std::u32string_view pattern,
	std::vector<int>* pos) {
	const int M = static_cast<int>(pattern.size());
	if (M == 0) return { 0, 0, 0 };
	int N = input.n;
	if (M > N) return {};
	// O(nm) can be prohibitively expensive for a long text: the greedy algorithm instead
	if (static_cast<int64_t>(N) * M > kSlab16Size || M > 1000) return fuzzy_v1(tb, case_sensitive, normalize, forward, input, pattern, pos);

	// Phase 1. the scope
	const auto [min_idx, max_idx] = fuzzy_index(input, pattern, case_sensitive, normalize);
	if (min_idx < 0) return {};
	N = max_idx - min_idx;

	Scratch& s = scratch();
	int16_t* H0 = sized(s.h0, static_cast<size_t>(N));
	int16_t* C0 = sized(s.c0, static_cast<size_t>(N));
	int16_t* B = sized(s.b, static_cast<size_t>(N)); // bonus point for each position
	int32_t* F = sized(s.f, static_cast<size_t>(M)); // the first occurrence of each character of the pattern
	char32_t* Tt = sized(s.t, static_cast<size_t>(N));

	// Phase 2. the bonus of each point, the first row
	int16_t max_score = 0;
	int max_score_pos = 0;
	int pidx = 0, last_idx = 0;
	const char32_t pchar0 = pattern[0];
	char32_t pchar = pattern[0];
	int16_t prev_h0 = 0;
	CharClass prev_class = tb.initial;
	bool in_gap = false;
	for (int off = 0; off < N; ++off) {
		char32_t c = input[min_idx + off];
		CharClass cls;
		if (c < 0x80) {
			cls = tb.ascii[c];
			if (!case_sensitive && cls == Upper) c += 32;
		} else {
			cls = class_of_non_ascii(c);
			if (!case_sensitive && cls == Upper) c = lower_of(c);
			if (normalize) c = normalize_rune(c);
		}
		Tt[off] = c;
		const int16_t bonus = tb.bonus[prev_class][cls];
		B[off] = bonus;
		prev_class = cls;

		if (c == pchar) {
			if (pidx < M) {
				F[pidx] = off;
				++pidx;
				pchar = pattern[static_cast<size_t>(std::min(pidx, M - 1))];
			}
			last_idx = off;
		}

		if (c == pchar0) {
			const int16_t score = static_cast<int16_t>(kScoreMatch + bonus * kBonusFirstCharMultiplier);
			H0[off] = score;
			C0[off] = 1;
			if (M == 1 && ((forward && score > max_score) || (!forward && score >= max_score))) {
				max_score = score;
				max_score_pos = off;
				if (forward && bonus >= kBonusBoundary) break;
			}
			in_gap = false;
		} else {
			H0[off] = static_cast<int16_t>(std::max(prev_h0 + (in_gap ? kScoreGapExtension : kScoreGapStart), 0));
			C0[off] = 0;
			in_gap = true;
		}
		prev_h0 = H0[off];
	}
	if (pidx != M) return {};
	if (M == 1) {
		push(pos, min_idx + max_score_pos);
		return { min_idx + max_score_pos, min_idx + max_score_pos + 1, max_score };
	}

	// Phase 3. the score matrix (H); unlike the original algorithm, no omission
	const int f0 = F[0];
	const int width = last_idx - f0 + 1;
	int16_t* H = sized(s.h, static_cast<size_t>(width) * static_cast<size_t>(M));
	std::copy(H0 + f0, H0 + last_idx + 1, H);
	int16_t* C = sized(s.c, static_cast<size_t>(width) * static_cast<size_t>(M)); // possible length of a consecutive chunk
	std::copy(C0 + f0, C0 + last_idx + 1, C);

	for (int p = 1; p < M; ++p) {
		const int f = F[p];
		const char32_t pc = pattern[static_cast<size_t>(p)];
		const int row = p * width;
		bool gap = false;
		const int len = last_idx + 1 - f;
		const char32_t* Tsub = Tt + f;
		const int16_t* Bsub = B + f;
		int16_t* Csub = C + row + f - f0;
		const int16_t* Cdiag = C + row + f - f0 - 1 - width;
		int16_t* Hsub = H + row + f - f0;
		const int16_t* Hdiag = H + row + f - f0 - 1 - width;
		int16_t* Hleft = H + row + f - f0 - 1;
		Hleft[0] = 0;
		for (int off = 0; off < len; ++off) {
			const int col = off + f;
			int s1 = 0, s2 = 0;
			int16_t consecutive = 0;
			s2 = Hleft[off] + (gap ? kScoreGapExtension : kScoreGapStart);
			if (pc == Tsub[off]) {
				s1 = Hdiag[off] + kScoreMatch;
				int16_t b = Bsub[off];
				consecutive = static_cast<int16_t>(Cdiag[off] + 1);
				if (consecutive > 1) {
					const int16_t fb = B[col - consecutive + 1];
					if (b >= kBonusBoundary && b > fb) consecutive = 1; // break consecutive chunk
					else b = std::max({ b, kBonusConsecutive, fb });
				}
				if (s1 + b < s2) {
					s1 += Bsub[off];
					consecutive = 0;
				} else {
					s1 += b;
				}
			}
			Csub[off] = consecutive;
			gap = s1 < s2;
			const int16_t score = static_cast<int16_t>(std::max({ s1, s2, 0 }));
			if (p == M - 1 && ((forward && score > max_score) || (!forward && score >= max_score))) {
				max_score = score;
				max_score_pos = col;
			}
			Hsub[off] = score;
		}
	}

	// Phase 4. (optional) backtrace to the positions of the characters
	int j = f0;
	if (pos) {
		int i = M - 1;
		j = max_score_pos;
		bool prefer_match = true;
		for (;;) {
			const int I = i * width;
			const int j0 = j - f0;
			const int16_t sc = H[I + j0];
			int16_t s1 = 0, s2 = 0;
			if (i > 0 && j >= F[i]) s1 = H[I - width + j0 - 1];
			if (j > F[i]) s2 = H[I + j0 - 1];
			const int row = i;
			if (sc > s1 && (sc > s2 || (sc == s2 && prefer_match))) {
				pos->push_back(j + min_idx);
				if (i == 0) break;
				--i;
			}
			// the row below is only written from column F[row+1]
			prefer_match = C[I + j0] > 1 || (row + 1 < M && j < last_idx && j + 1 >= F[row + 1] && C[I + width + j0 + 1] > 0);
			--j;
		}
	}
	return { min_idx + j, min_idx + max_score_pos + 1, max_score };
}

// ---------------------------------------------------------------------------
//  Exact, prefix, suffix, equal
// ---------------------------------------------------------------------------

template <class T> int16_t bonus_at(const Tables& tb, const T& text, int idx) {
	if (idx == 0) return tb.boundary_white;
	return tb.bonus[class_of(tb, text[idx - 1])][class_of(tb, text[idx])];
}

template <class T>
Result exact_match(const Tables& tb, bool case_sensitive, bool normalize, bool forward, bool boundary_check, const T& text,
	std::u32string_view pattern) {
	if (pattern.empty()) return { 0, 0, 0 };
	const int n = text.n, m = static_cast<int>(pattern.size());
	if (n < m) return {};
	if (fuzzy_index(text, pattern, case_sensitive, normalize).first < 0) return {};
	// for simplicity, only the bonus at the first character position
	int pidx = 0, best_pos = -1;
	int16_t bonus = 0, bbonus = 0, best_bonus = -1;
	for (int index = 0; index < n; ++index) {
		const int index_ = index_at(index, n, forward);
		const char32_t c = fold(text[index_], case_sensitive, normalize);
		const int pidx_ = index_at(pidx, m, forward);
		bool ok = pattern[static_cast<size_t>(pidx_)] == c;
		if (ok) {
			if (pidx_ == 0) bonus = bonus_at(tb, text, index_);
			if (boundary_check) {
				if (forward && pidx_ == 0) bbonus = bonus;
				else if (!forward && pidx_ == m - 1) bbonus = index_ < n - 1 ? bonus_at(tb, text, index_ + 1) : tb.boundary_white;
				ok = bbonus >= kBonusBoundary;
				if (ok && pidx_ == 0) ok = index_ == 0 || class_of(tb, text[index_ - 1]) <= Delimiter;
				if (ok && pidx_ == m - 1) ok = index_ == n - 1 || class_of(tb, text[index_ + 1]) <= Delimiter;
			}
		}
		if (ok) {
			++pidx;
			if (pidx == m) {
				if (bonus > best_bonus) {
					best_pos = index;
					best_bonus = bonus;
				}
				if (bonus >= kBonusBoundary) break;
				index -= pidx - 1;
				pidx = 0;
				bonus = 0;
			}
		} else {
			index -= pidx;
			pidx = 0;
			bonus = 0;
		}
	}
	if (best_pos < 0) return {};
	const int sidx = forward ? best_pos - m + 1 : n - (best_pos + 1);
	const int eidx = forward ? best_pos + 1 : n - (best_pos - m + 1);
	int score;
	if (boundary_check) {
		// underscore boundaries rank lower than the other kinds of boundaries
		score = bonus;
		int deduct = bonus - kBonusBoundary + 1;
		if (sidx > 0 && text[sidx - 1] == '_') {
			score -= deduct + 1;
			deduct = 1;
		}
		if (eidx < n && text[eidx] == '_') score -= deduct;
		// a base score, to compete with the other kinds of terms
		score += kScoreMatch * m + tb.boundary_white * (m + 1);
	} else {
		score = calculate_score(tb, case_sensitive, normalize, text, pattern, sidx, eidx, nullptr);
	}
	return { sidx, eidx, score };
}

template <class T> int leading_spaces(const T& text) {
	int i = 0;
	while (i < text.n && is_space(text[i])) ++i;
	return i;
}

template <class T> int trailing_spaces(const T& text) {
	int i = 0;
	while (i < text.n && is_space(text[text.n - 1 - i])) ++i;
	return i;
}

inline char32_t fold_full(char32_t c, bool case_sensitive, bool normalize) {
	if (!case_sensitive) c = lower_of(c);
	if (normalize) c = normalize_rune(c);
	return c;
}

template <class T>
Result prefix_match(const Tables& tb, bool case_sensitive, bool normalize, const T& text, std::u32string_view pattern) {
	if (pattern.empty()) return { 0, 0, 0 };
	const int trimmed = is_space(pattern[0]) ? 0 : leading_spaces(text);
	const int m = static_cast<int>(pattern.size());
	if (text.n - trimmed < m) return {};
	for (int i = 0; i < m; ++i) {
		if (fold_full(text[trimmed + i], case_sensitive, normalize) != pattern[static_cast<size_t>(i)]) return {};
	}
	return { trimmed, trimmed + m, calculate_score(tb, case_sensitive, normalize, text, pattern, trimmed, trimmed + m, nullptr) };
}

template <class T>
Result suffix_match(const Tables& tb, bool case_sensitive, bool normalize, const T& text, std::u32string_view pattern) {
	int trimmed = text.n;
	if (pattern.empty() || !is_space(pattern.back())) trimmed -= trailing_spaces(text);
	if (pattern.empty()) return { trimmed, trimmed, 0 };
	const int m = static_cast<int>(pattern.size());
	const int diff = trimmed - m;
	if (diff < 0) return {};
	for (int i = 0; i < m; ++i) {
		if (fold_full(text[i + diff], case_sensitive, normalize) != pattern[static_cast<size_t>(i)]) return {};
	}
	return { diff, trimmed, calculate_score(tb, case_sensitive, normalize, text, pattern, diff, trimmed, nullptr) };
}

template <class T>
Result equal_match(const Tables& tb, bool case_sensitive, bool normalize, const T& text, std::u32string_view pattern) {
	const int m = static_cast<int>(pattern.size());
	if (m == 0) return {};
	const int lead = is_space(pattern[0]) ? 0 : leading_spaces(text);
	const int trail = is_space(pattern.back()) ? 0 : trailing_spaces(text);
	if (text.n - lead - trail != m) return {};
	for (int i = 0; i < m; ++i) {
		char32_t c = text[lead + i];
		if (!case_sensitive) c = lower_of(c);
		const char32_t p = pattern[static_cast<size_t>(i)];
		if (normalize ? normalize_rune(p) != normalize_rune(c) : p != c) return {};
	}
	return { lead, lead + m, (kScoreMatch + tb.boundary_white) * m + (kBonusFirstCharMultiplier - 1) * tb.boundary_white };
}

template <class T>
Result dispatch(Algo algo, const Tables& tb, bool cs, bool norm, bool forward, const T& text, std::u32string_view pattern,
	std::vector<int>* pos) {
	switch (algo) {
	case Algo::V1: return fuzzy_v1(tb, cs, norm, forward, text, pattern, pos);
	case Algo::V2: return fuzzy_v2(tb, cs, norm, forward, text, pattern, pos);
	case Algo::Exact: return exact_match(tb, cs, norm, forward, false, text, pattern);
	case Algo::ExactBoundary: return exact_match(tb, cs, norm, forward, true, text, pattern);
	case Algo::Prefix: return prefix_match(tb, cs, norm, text, pattern);
	case Algo::Suffix: return suffix_match(tb, cs, norm, text, pattern);
	case Algo::Equal: return equal_match(tb, cs, norm, text, pattern);
	}
	return {};
}

Algo algo_of(Pattern::Type type) {
	switch (type) {
	case Pattern::Type::Fuzzy: return Algo::V2;
	case Pattern::Type::Exact: return Algo::Exact;
	case Pattern::Type::ExactBoundary: return Algo::ExactBoundary;
	case Pattern::Type::Prefix: return Algo::Prefix;
	case Pattern::Type::Suffix: return Algo::Suffix;
	case Pattern::Type::Equal: return Algo::Equal;
	}
	return Algo::V2;
}

bool is_ascii(std::string_view text) {
	const char* p = text.data();
	size_t i = 0;
	const size_t n = text.size();
	for (; i + 8 <= n; i += 8) {
		uint64_t word;
		std::memcpy(&word, p + i, 8);
		if (word & 0x8080808080808080ull) return false;
	}
	for (; i < n; ++i) {
		if (static_cast<unsigned char>(p[i]) >= 0x80) return false;
	}
	return true;
}

// UTF-8 -> code points (+ the byte offset of each); an invalid byte is U+FFFD, one byte (as Go)
void decode_into(std::string_view s, std::vector<char32_t>& runes, std::vector<int>* byte_of) {
	runes.clear();
	if (byte_of) byte_of->clear();
	const auto* p = reinterpret_cast<const unsigned char*>(s.data());
	const size_t n = s.size();
	size_t i = 0;
	while (i < n) {
		const unsigned char c = p[i];
		char32_t r = 0xFFFD;
		size_t len = 1;
		auto cont = [&](size_t k) { return i + k < n && (p[i + k] & 0xC0) == 0x80; };
		if (c < 0x80) {
			r = c;
		} else if (c >= 0xC2 && c <= 0xDF && cont(1)) {
			r = (static_cast<char32_t>(c & 0x1F) << 6) | (p[i + 1] & 0x3F);
			len = 2;
		} else if (c >= 0xE0 && c <= 0xEF && cont(1) && cont(2)) {
			const char32_t v = (static_cast<char32_t>(c & 0x0F) << 12) | (static_cast<char32_t>(p[i + 1] & 0x3F) << 6) | (p[i + 2] & 0x3F);
			if (v >= 0x800 && !(v >= 0xD800 && v <= 0xDFFF)) {
				r = v;
				len = 3;
			}
		} else if (c >= 0xF0 && c <= 0xF4 && cont(1) && cont(2) && cont(3)) {
			const char32_t v = (static_cast<char32_t>(c & 0x07) << 18) | (static_cast<char32_t>(p[i + 1] & 0x3F) << 12) |
				(static_cast<char32_t>(p[i + 2] & 0x3F) << 6) | (p[i + 3] & 0x3F);
			if (v >= 0x10000 && v <= 0x10FFFF) {
				r = v;
				len = 4;
			}
		}
		runes.push_back(r);
		if (byte_of) byte_of->push_back(static_cast<int>(i));
		i += len;
	}
	if (byte_of) byte_of->push_back(static_cast<int>(n));
}

std::u32string lower_text(std::u32string_view text) {
	std::u32string out(text);
	for (char32_t& c : out) c = lower_of(c);
	return out;
}

std::u32string normalize_text(std::u32string_view text) {
	std::u32string out(text);
	for (char32_t& c : out) c = normalize_rune(c);
	return out;
}

} // namespace

// ---------------------------------------------------------------------------
//  Public
// ---------------------------------------------------------------------------

char32_t to_lower(char32_t c) { return lower_of(c); }

std::u32string decode(std::string_view utf8) {
	std::vector<char32_t> runes;
	decode_into(utf8, runes, nullptr);
	return std::u32string(runes.begin(), runes.end());
}

Result run(Algo algo, Scheme scheme, bool case_sensitive, bool normalize, bool forward, std::string_view text, std::u32string_view pattern,
	std::vector<int>* positions) {
	const Tables& tb = tables(scheme);
	if (positions) positions->clear();
	if (is_ascii(text)) {
		const Bytes t{ reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()) };
		return dispatch(algo, tb, case_sensitive, normalize, forward, t, pattern, positions);
	}
	std::vector<char32_t> runes;
	decode_into(text, runes, nullptr);
	const Runes t{ runes.data(), static_cast<int>(runes.size()) };
	return dispatch(algo, tb, case_sensitive, normalize, forward, t, pattern, positions);
}

bool better(const Hit& a, const Hit& b) {
	if (a.score != b.score) return a.score > b.score;
	if (a.pathname != b.pathname) return a.pathname < b.pathname;
	if (a.length != b.length) return a.length < b.length;
	return a.index < b.index;
}

void keep_best(std::vector<Hit>& hits, size_t limit) {
	const size_t keep = std::min(hits.size(), limit);
	std::partial_sort(hits.begin(), hits.begin() + static_cast<std::ptrdiff_t>(keep), hits.end(), better);
	hits.resize(keep);
}

// pattern.go parseTerms: fuzzy, smart case, normalized
Pattern::Pattern(std::string_view query, Scheme scheme) : scheme_(scheme) {
	// "\ " is a space inside a term
	std::string str;
	for (size_t i = 0; i < query.size(); ++i) {
		if (query[i] == '\\' && i + 1 < query.size() && query[i + 1] == ' ') {
			str += '\t';
			++i;
		} else {
			str += query[i];
		}
	}
	std::vector<std::string> tokens;
	{
		size_t at = 0;
		while (at <= str.size()) {
			const size_t space = str.find(' ', at);
			const size_t end = space == std::string::npos ? str.size() : space;
			tokens.push_back(str.substr(at, end - at));
			if (space == std::string::npos) break;
			at = space + 1;
			while (at < str.size() && str[at] == ' ') ++at;
		}
	}
	std::vector<Term> set;
	bool switch_set = false, after_bar = false;
	for (std::string& token : tokens) {
		for (char& c : token) {
			if (c == '\t') c = ' ';
		}
		std::u32string text = decode(token);
		const std::u32string lowered = lower_text(text);
		const bool case_sensitive = text != lowered;
		const bool normalize = lowered == normalize_text(lowered);
		if (!case_sensitive) text = lowered;
		Type type = Type::Fuzzy;
		bool inverse = false;

		if (!set.empty() && !after_bar && text == U"|") {
			switch_set = false;
			after_bar = true;
			continue;
		}
		after_bar = false;

		if (!text.empty() && text.front() == U'!') {
			inverse = true;
			type = Type::Exact;
			text.erase(0, 1);
		}
		if (text != U"$" && !text.empty() && text.back() == U'$') {
			type = Type::Suffix;
			text.pop_back();
		}
		if (text.size() > 2 && text.front() == U'\'' && text.back() == U'\'') {
			type = Type::ExactBoundary;
			text = text.substr(1, text.size() - 2);
		} else if (!text.empty() && text.front() == U'\'') {
			type = inverse ? Type::Fuzzy : Type::Exact; // flips exactness
			text.erase(0, 1);
		} else if (!text.empty() && text.front() == U'^') {
			type = type == Type::Suffix ? Type::Equal : Type::Prefix;
			text.erase(0, 1);
		}

		if (!text.empty()) {
			if (switch_set) {
				sets_.push_back(std::move(set));
				set.clear();
			}
			if (normalize) text = normalize_text(text);
			set.push_back({ type, inverse, case_sensitive, normalize, std::move(text) });
			switch_set = true;
		}
	}
	if (!set.empty()) sets_.push_back(std::move(set));
}

struct Pattern::Outcome {
	int score = 0;
	int begin = -1; // code points, the smallest start of a term's match (-1: none)
	uint16_t pathname = 0;
	uint16_t length = 0;
};

// pattern.go extendedMatch + result.go's tiebreak points
bool Pattern::run(std::string_view text, Outcome& out, std::vector<int>* positions, bool tiebreak) const {
	if (positions) positions->clear();
	out = {};
	if (sets_.empty()) return true;
	const Tables& tb = tables(scheme_);
	Scratch& s = scratch();
	const bool ascii = is_ascii(text);
	const Bytes bytes{ reinterpret_cast<const unsigned char*>(text.data()), static_cast<int>(text.size()) };
	Runes runes{ nullptr, 0 };
	if (!ascii) {
		decode_into(text, s.runes, &s.byte_of);
		runes = { s.runes.data(), static_cast<int>(s.runes.size()) };
	}
	// fzf: the pathname tiebreak matches backward, with positions (its start must be exact)
	const bool forward = scheme_ != Scheme::Path;
	std::vector<int>* pos = positions || !forward ? &s.pos : nullptr;
	for (const std::vector<Term>& set : sets_) {
		bool matched = false;
		Result offset;
		for (const Term& term : set) {
			if (pos) pos->clear();
			const Algo algo = algo_of(term.type);
			std::vector<int>* term_pos = term.inverse ? nullptr : pos;
			const Result r = ascii ? dispatch(algo, tb, term.case_sensitive, term.normalize, forward, bytes, term.text, term_pos)
								   : dispatch(algo, tb, term.case_sensitive, term.normalize, forward, runes, term.text, term_pos);
			if (r.start >= 0) {
				if (term.inverse) continue;
				offset = r;
				matched = true;
				if (positions) {
					if (pos->empty()) {
						for (int i = r.start; i < r.end; ++i) positions->push_back(i);
					} else {
						positions->insert(positions->end(), pos->begin(), pos->end());
					}
				}
				break;
			}
			if (term.inverse) {
				offset = { 0, 0, 0 };
				matched = true;
				continue;
			}
		}
		if (!matched) return false;
		out.score += offset.score;
		if (offset.start < offset.end && (out.begin < 0 || offset.start < out.begin)) out.begin = offset.start;
	}
	if (positions) {
		std::sort(positions->begin(), positions->end());
		positions->erase(std::unique(positions->begin(), positions->end()), positions->end());
		if (!ascii) {
			for (int& p : *positions) p = s.byte_of[static_cast<size_t>(p)];
		}
	}
	if (tiebreak) {
		const int n = ascii ? bytes.n : runes.n;
		int lead = 0, trail = 0;
		if (ascii) {
			lead = leading_spaces(bytes);
			trail = lead == n ? 0 : trailing_spaces(bytes);
		} else {
			lead = leading_spaces(runes);
			trail = lead == n ? 0 : trailing_spaces(runes);
		}
		out.length = static_cast<uint16_t>(std::min(n - lead - trail, 0xFFFF));
		if (scheme_ == Scheme::Path) {
			out.pathname = 0xFFFF;
			if (out.begin >= 0) {
				int last_delim = -1;
				for (int i = n - 1; i >= 0; --i) {
					const char32_t r = ascii ? bytes[i] : runes[i];
					if (r == '/' || r == '\\') {
						last_delim = i;
						break;
					}
				}
				if (last_delim <= out.begin) out.pathname = static_cast<uint16_t>(std::min(out.begin - last_delim, 0xFFFF));
			}
		}
	}
	return true;
}

std::optional<int> Pattern::score(std::string_view text, std::vector<int>* positions) const {
	Outcome out;
	if (!run(text, out, positions, false)) return std::nullopt;
	return out.score;
}

std::optional<Hit> Pattern::hit(std::string_view text, uint32_t index, std::vector<int>* positions) const {
	if (sets_.empty()) {
		if (positions) positions->clear();
		return Hit{ 0, 0, 0, index };
	}
	Outcome out;
	if (!run(text, out, positions, true)) return std::nullopt;
	return Hit{ out.score, out.pathname, out.length, index };
}

std::optional<int> score(std::string_view query, std::string_view text, Scheme scheme, std::vector<int>* positions) {
	return Pattern(query, scheme).score(text, positions);
}

} // namespace ed::fuzzy
