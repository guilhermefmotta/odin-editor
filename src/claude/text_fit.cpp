#include "claude/text_fit.hpp"

namespace ed::claude {

namespace {

// bytes of the UTF-8 character starting at s[i]
size_t char_len(std::string_view s, size_t i) {
	const unsigned char c = static_cast<unsigned char>(s[i]);
	size_t n = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
	if (i + n > s.size()) n = s.size() - i;
	return n;
}

bool is_break_after(char c) { return c == '/' || c == '\\' || c == '-' || c == '_' || c == '.'; }

// the last byte where a character starts at or before i
size_t char_start(std::string_view s, size_t i) {
	while (i > 0 && i < s.size() && (static_cast<unsigned char>(s[i]) & 0xC0) == 0x80) --i;
	return i;
}

} // namespace

size_t fit_prefix(std::string_view text, float room, const Measure& measure, bool force) {
	float x = 0.0f;
	size_t i = 0, last_break = 0;
	while (i < text.size()) {
		const size_t n = char_len(text, i);
		const float w = measure(text.substr(i, n));
		if (x + w > room) break;
		x += w;
		i += n;
		if (is_break_after(text[i - 1])) last_break = i;
	}
	if (i >= text.size()) return text.size();
	// a separator not too far back: break there (keeps "dir/" with its slash)
	if (last_break > 0 && last_break * 3 >= i) return last_break;
	if (i > 0) return i;
	return force && !text.empty() ? char_len(text, 0) : 0;
}

std::string ellipsize_end(std::string_view text, float max_width, const Measure& measure) {
	if (measure(text) <= max_width) return std::string(text);
	const float ell = measure("…");
	// no separator preference at the end: as much as fits
	size_t i = 0;
	float x = 0.0f;
	while (i < text.size()) {
		const size_t n = char_len(text, i);
		const float w = measure(text.substr(i, n));
		if (x + w > max_width - ell) break;
		x += w;
		i += n;
	}
	return std::string(text.substr(0, i)) + "…";
}

std::string ellipsize_middle(std::string_view text, float max_width, const Measure& measure) {
	if (measure(text) <= max_width) return std::string(text);
	const size_t slash = text.find_last_of("/\\");
	// not a path (or a path ending with a separator): the end is what goes
	if (slash == std::string_view::npos || slash + 1 >= text.size()) return ellipsize_end(text, max_width, measure);
	const std::string_view tail = text.substr(slash); // "/file-name.ts"
	const float ell = measure("…");
	const float tail_w = measure(tail);
	if (tail_w + ell >= max_width) return ellipsize_end(text.substr(slash + 1), max_width, measure); // the name alone is too long
	// as much of the head as fits before "…/name"
	const float room = max_width - tail_w - ell;
	size_t i = 0;
	float x = 0.0f;
	while (i < slash) {
		const size_t n = char_len(text, i);
		const float w = measure(text.substr(i, n));
		if (x + w > room) break;
		x += w;
		i += n;
	}
	i = char_start(text, i);
	return std::string(text.substr(0, i)) + "…" + std::string(tail);
}

} // namespace ed::claude
