// Initials avatars, the text side (no window: unit tested): "Ana Lima" -> "AL", "jane.doe" -> "JD",
// and a color that is always the same for the same name (a hash into a small palette that reads on
// both themes, white letters). core/avatar.hpp draws them.
#pragma once

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace ed::avatar {

inline std::string initials(std::string_view name) {
	while (!name.empty() && (name.front() == '@' || name.front() == ' ')) name.remove_prefix(1);
	std::string out;
	int letters = 0;
	bool start = true;
	for (size_t i = 0; i < name.size() && letters < 2; ++i) {
		const unsigned char c = static_cast<unsigned char>(name[i]);
		if (c == ' ' || c == '.' || c == '_' || c == '-') {
			start = true;
			continue;
		}
		if (start) {
			if (c < 0x80) out += static_cast<char>(std::toupper(c));
			else {
				// a multi-byte letter: the whole code point, one letter
				size_t n = 1;
				while (i + n < name.size() && (static_cast<unsigned char>(name[i + n]) & 0xC0) == 0x80) ++n;
				out += std::string(name.substr(i, n));
				i += n - 1;
			}
			++letters;
			start = false;
		}
	}
	if (out.empty()) out = "?";
	return out;
}

// 0xRRGGBB, the same name always the same color
inline uint32_t color(std::string_view name) {
	static constexpr uint32_t kColors[] = { 0x5E5CE6, 0x0A84FF, 0x30B0C7, 0x34C759, 0xFF9F0A, 0xFF6482, 0xBF5AF2, 0xAC8E68, 0x64D2FF, 0xFF453A };
	uint32_t h = 2166136261u;
	for (char c : name) {
		if (c == '@') continue;
		h = (h ^ static_cast<unsigned char>(std::tolower(static_cast<unsigned char>(c)))) * 16777619u;
	}
	return kColors[h % (sizeof(kColors) / sizeof(kColors[0]))];
}

} // namespace ed::avatar
