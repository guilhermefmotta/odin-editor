#pragma once
// Debug-only checks of the interface's layout (EDITOR_RUN "debug:overlaps"): texts that overlap or are
// squeezed at the current scale and font (Windows at 100 % with [ui] scale 1.15, Segoe UI's taller lines).
#include <Raven.h>
#include <string>

namespace ed::layout_check {

// walks the window's visible widgets (and its open popups): logs to stderr the texts drawn over one
// another (two labels / buttons / checkboxes whose rects cross, neither inside the other) and the
// ones given less height than they ask for; turns the views' own checks on (text_fits) from then on.
// Returns the number of problems found.
int overlaps(Rid window);

// the hand-drawn views (rich lists, the chat, the flow graph): their lines' height against the text's
// at the current scale; logged once per view and size while the checks are on
bool enabled();
void text_fits(const char* view, Rid font, float size, float line_h);

} // namespace ed::layout_check
