// What the find widget (Mod+F) searches: an editor's document or a read-only
// view of lines (a diff, a side of a merge). The widget only reads lines, moves
// the selection to a match and asks for the matches to be painted.
#pragma once

#include "editor/document.hpp"

#include <Raven.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace ed {

struct FindMatch {
	int line = 0, column = 0, length = 0; // bytes
};

class FindTarget {
public:
	virtual ~FindTarget() = default;
	// identifies the target for caches (its widget)
	virtual Rid find_id() const = 0;
	// changes whenever the text changes
	virtual uint64_t find_version() const = 0;
	virtual int find_line_count() const = 0;
	virtual std::string_view find_line(int index) const = 0;
	virtual bool find_selection(TextRange& range) const = 0; // false when nothing is selected
	virtual TextPos find_cursor() const = 0;
	virtual std::string find_selected_text() const = 0;
	// selects a match and brings it into view
	virtual void find_select(TextPos from, TextPos to) = 0;
	// every match painted (amber); empty clears them
	virtual void set_find_highlights(const std::vector<FindMatch>& matches) = 0;
	virtual void find_focus() = 0;
	virtual bool find_read_only() const = 0;
};

} // namespace ed
