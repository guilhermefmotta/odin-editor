// The light / dark appearance of the system, the font of its interface, and
// the semantic colors the hand-drawn views (chat, lists, diffs) take from the
// theme in use, so they read on a light theme as on a dark one.
#pragma once

#include "core/raven.hpp"

#include <string>

namespace ed::appearance {

// The system asks for dark windows (macOS: Appearance; Windows: "app mode";
// GNOME: color-scheme). Cheap: a preference read, no process (but on Linux,
// where it is read at most every 30 s).
bool system_prefers_dark();

// The system asks for no see-through surfaces (macOS: Accessibility, Reduce transparency). false elsewhere.
bool reduce_transparency();

// "System" (the default) follows the system: the light or the dark theme given;
// any other name is itself.
std::string resolve_theme(const std::string& configured, const std::string& light, const std::string& dark);

// The interface font of the system, opened once: San Francisco (macOS), Segoe UI
// Variable / Segoe UI (Windows), the desktop's (Linux); R_INVALID_ID when none.
Rid system_ui_font();

struct Rgba {
	float r = 0, g = 0, b = 0, a = 1;
};

// The colors of the theme in use, by meaning. Read on each paint (a few lookups).
struct Palette {
	bool dark = true;
	Rgba text, muted, dim, accent, panel, window, input, selection, border;
	Rgba strong;  // bold text and headings
	Rgba card;    // a message card / bubble surface
	Rgba code_bg; // behind code blocks and inline code
	Rgba green, red, amber, cyan, violet;
};
Palette palette(Rid widget = R_INVALID_ID);

Rgba mix(Rgba a, Rgba b, float t);
Rgba with_alpha(Rgba c, float alpha);

} // namespace ed::appearance
