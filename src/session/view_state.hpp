// What a session's tab had that is not in its conversation, kept when the tab closes (its view is
// dropped) and given back when it opens again: the composer's unsent text, the messages queued while
// it worked (they never reached the engine). One small file per session, by the editor's key:
//
//   <config>/session-view/<key>.json
//   {"draft":"half a thought","queued":["and then run the tests"]}
//
// Nothing kept (an empty composer, no queue): no file. Read once when the session's view is built
// again, then removed (what it held is back in the composer). The full view state (scroll anchor,
// folded cards, selection) is for later (docs/plans/multitasking.md B2a).
//
// Pure but for the file helpers (unit tested in tests/unit_session_history.cpp).
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

namespace fs = std::filesystem;

struct ViewState {
	std::string draft;               // the composer's text
	std::vector<std::string> queued; // the queued messages' texts, oldest first
	bool empty() const;
};

std::string view_state_json(const ViewState& state);
std::optional<ViewState> parse_view_state(std::string_view text);
// what goes back into the composer: the draft, then the queued messages (a blank line between)
std::string view_state_composer_text(const ViewState& state);

// <config>/session-view/<key>.json ("" for an empty key)
fs::path view_state_file(const fs::path& config_dir, const std::string& key);
// written (an empty state: the file removed)
bool save_view_state(const fs::path& file, const ViewState& state);
// read and removed (nullopt: none, or not readable)
std::optional<ViewState> take_view_state(const fs::path& file);

} // namespace ed::session
