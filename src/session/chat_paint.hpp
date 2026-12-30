// What ChatView's painting shares between its files (chat_view.cpp, chat_fanout.cpp): colors and measures.
#pragma once

#include "core/appearance.hpp"
#include "session/chat_view.hpp"

#include <Raven.h>

#include <algorithm>

namespace ed::session {

namespace chat_paint {

struct Rgba {
	float r = 0, g = 0, b = 0, a = 0;
};
// the semantic colors of the theme in use (core/appearance), set at the start of each paint
inline Rgba kGreen{ 0.204f, 0.827f, 0.600f, 1.0f };
inline Rgba kRed{ 0.973f, 0.443f, 0.443f, 1.0f };
inline Rgba kAmber{ 0.984f, 0.749f, 0.141f, 1.0f };
inline Rgba kCyan{ 0.220f, 0.741f, 0.973f, 1.0f };
inline Rgba kViolet{ 0.741f, 0.761f, 1.0f, 1.0f };
inline bool g_dark = true;
inline Rgba fade(Rgba c, float a) { return { c.r, c.g, c.b, a }; }
// a veil of the text's side: white over a dark theme, black over a light one (light needs a bit more)
inline Rgba ink(float a) { return g_dark ? Rgba{ 1, 1, 1, a } : Rgba{ 0, 0, 0, std::min(1.0f, a * 1.25f) }; }
// a shadow / recess: black over a dark theme, a faint gray over a light one
inline Rgba shade(float a) { return g_dark ? Rgba{ 0, 0, 0, a } : Rgba{ 0, 0, 0, a * 0.16f }; }
inline void use_palette() {
	const auto p = ed::appearance::palette();
	auto c = [](ed::appearance::Rgba x) { return Rgba{ x.r, x.g, x.b, 1.0f }; };
	g_dark = p.dark;
	kGreen = c(p.green);
	kRed = c(p.red);
	kAmber = c(p.amber);
	kCyan = c(p.accent);
	kViolet = c(p.violet);
}

inline constexpr float kPadX = 22.0f;      // left and right margin of the conversation
inline constexpr float kAvatarSize = 32.0f; // a speaker's mascot
inline constexpr float kAvatarGutter = 44.0f; // its answers start right of it
inline constexpr float kGap = 12.0f;       // between blocks
inline constexpr float kCardPad = 10.0f;   // inside cards and bubbles
inline constexpr float kToolHeader = 28.0f;
inline constexpr float kButtonH = 26.0f;
inline constexpr float kThumbH = 72.0f; // a user message's pictures
inline constexpr float kFooterH = 20.0f; // a turn's footer: its steps, folded
inline constexpr float kLivePad = 8.0f;  // inside a live bubble

} // namespace chat_paint

struct ChatView::CardPaint {
	RPainter* painter;
	chat_paint::Rgba text, dim, tint;
};

} // namespace ed::session
