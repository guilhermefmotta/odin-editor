// Initials avatars (macOS Contacts style): "Ana Lima" -> "AL", "jane.doe" -> "JD", in a
// circle of a color that is always the same for the same name (a hash into a small palette that
// reads on both themes, white letters). Used by Git Studio (commits) and Pipelines & MRs (people).
#pragma once

#include "core/avatar_text.hpp"

#include <Raven.h>

#include <cctype>
#include <cstdint>
#include <string>
#include <string_view>

namespace ed::avatar {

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
