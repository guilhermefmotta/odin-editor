// What a session's tab had that is not in its conversation, kept when the tab closes (its view is
// dropped) or Odin quits, and given back when it opens again: the composer's unsent text, the messages
// queued while it worked (they never reached the engine), and where the chat was (docs/plans/
// multitasking.md B2a, M6): the scroll anchor, the cards opened or folded by hand, the turns and step
// groups opened, the selection. One small file per session, by the editor's key:
//
//   <config>/session-view/<key>.json
//   {"draft":"half a thought","queued":["and then run the tests"],
//    "place":{"follow":false,"top":[412,3141592653],"dy":18.5,"cards":[[409,27182818,0]],
//             "turns":[[380,1618033]],"groups":["toolu_01"],"sel":[412,3141592653,0,413,2718,40]}}
//
// Blocks are named by their index AND a fingerprint of what they say (BlockRef): a conversation read
// back after a restart has fewer blocks before them (thinking and the "Saved session" notice are not
// kept), so a ref resolves to the block with that fingerprint nearest its index (session/view_place).
//
// Nothing kept (an empty composer, no queue, a chat at the bottom with nothing opened): no file. Read
// once when the session's view is built again, then removed (what it held is back in the view).
//
// Pure but for the file helpers (unit tested in tests/unit_session_history.cpp).
#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace ed::session {

namespace fs = std::filesystem;

// a block of the conversation: its index when kept, a fingerprint of it (session/view_place)
struct BlockRef {
	size_t index = 0;
	uint32_t hash = 0;
	bool operator==(const BlockRef&) const = default;
};

// where a chat was: what the user scrolled to, opened, folded, selected
struct ViewPlace {
	bool following = true; // at the bottom, following new output (then `top` / `dy` say nothing)
	BlockRef top;          // the block at the top of the view
	float dy = 0.0f;       // how far the view's top is below that block's top (px)
	std::vector<std::pair<BlockRef, bool>> cards; // cards whose collapsed state is not their default: collapsed?
	std::vector<BlockRef> turns;                  // the turns opened (their first block)
	std::vector<std::string> groups;              // the groups of steps opened (their first step's tool id)
	bool selection = false;
	BlockRef sel_from, sel_to;
	size_t sel_from_offset = 0, sel_to_offset = 0; // bytes into the blocks' source
	bool empty() const;
	bool operator==(const ViewPlace&) const = default;
};

struct ViewState {
	std::string draft;               // the composer's text
	std::vector<std::string> queued; // the queued messages' texts, oldest first
	ViewPlace place;                 // where the chat was
	bool empty() const;
	// only where the chat was (no text to give back)
	bool text_empty() const;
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
