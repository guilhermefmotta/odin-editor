// Initials avatars (macOS Contacts style): "Ana Lima" -> "AL", "marco.tancredo" -> "MT", in a
// circle of a color that is always the same for the same name (a hash into a small palette that
// reads on both themes, white letters). Used by Git Studio (commits) and Pipelines & MRs (people).
#pragma once

#include <Raven.h>

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace ed::avatar {

inline std::string initials(std::string_view name) {
	while (!name.empty() && (name.front() == '@' || name.front() == ' ')) name.remove_prefix(1);
	std::string out;
	bool start = true;
	for (size_t i = 0; i < name.size() && out.size() < 2; ++i) {
		const unsigned char c = static_cast<unsigned char>(name[i]);
		if (c == ' ' || c == '.' || c == '_' || c == '-') {
			start = true;
			continue;
		}
		if (start) {
			if (c < 0x80) out += static_cast<char>(std::toupper(c));
			else {
				// a multi-byte letter: the whole code point
				size_t n = 1;
				while (i + n < name.size() && (static_cast<unsigned char>(name[i + n]) & 0xC0) == 0x80) ++n;
				out += std::string(name.substr(i, n));
				out += '\x01'; // counts as one letter
			}
			start = false;
		}
	}
	std::string clean;
	for (char c : out) {
		if (c != '\x01') clean += c;
	}
	if (clean.empty()) clean = "?";
	return clean;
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

inline void rgb(uint32_t c, float& r, float& g, float& b) {
	r = static_cast<float>((c >> 16) & 0xFF) / 255.0f;
	g = static_cast<float>((c >> 8) & 0xFF) / 255.0f;
	b = static_cast<float>(c & 0xFF) / 255.0f;
}

// a Border (round, the color) with a Label in it (the initials, white)
inline void apply(Rid border, Rid label, std::string_view name, float size) {
	if (border == R_INVALID_ID) return;
	float r, g, b;
	rgb(color(name), r, g, b);
	Rborder_set_background(border, r, g, b, 1.0f);
	const float radius = size * 0.5f;
	Rborder_set_corner_radius(border, radius, radius, radius, radius);
	if (label != R_INVALID_ID) {
		Rlabel_set_text(label, initials(name).c_str());
		Rlabel_set_color(label, 1.0f, 1.0f, 1.0f, 1.0f);
	}
}

// the XML of an avatar (CI threads, reviewers): a sized Border with the initials
inline std::string xml(std::string_view name, float size, const std::string& tip = {}) {
	const uint32_t c = color(name);
	char hex[8];
	static const char* const digits = "0123456789ABCDEF";
	for (int i = 0; i < 6; ++i) hex[i] = digits[(c >> (20 - 4 * i)) & 0xF];
	hex[6] = 0;
	std::string escaped_tip;
	for (char ch : tip) {
		if (ch == '"') escaped_tip += "&quot;";
		else if (ch == '<') escaped_tip += "&lt;";
		else if (ch == '&') escaped_tip += "&amp;";
		else escaped_tip += ch;
	}
	std::string init;
	for (char ch : initials(name)) {
		if (ch == '<') init += "&lt;";
		else if (ch == '&') init += "&amp;";
		else init += ch;
	}
	const int s = static_cast<int>(size);
	return "<Border Background=\"#" + std::string(hex) + "\" CornerRadius=\"" + std::to_string(s / 2) + "\" Width=\"" + std::to_string(s) + "\" Height=\"" + std::to_string(s) +
		   "\" Padding=\"0\" Slot.VAlign=\"Center\"" + (tip.empty() ? std::string() : " Tooltip=\"" + escaped_tip + "\"") + "><Label Color=\"#FFFFFF\" FontSize=\"" +
		   std::to_string(size * 0.40f).substr(0, 4) + "\" Slot.HAlign=\"Center\" Slot.VAlign=\"Center\">" + init + "</Label></Border>";
}

} // namespace ed::avatar
