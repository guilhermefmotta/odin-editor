// Where a chat was (docs/plans/multitasking.md B2a, M6): ChatView::place() / restore_place(), kept by the
// session's view state (session/view_state) when its tab closes or Odin quits, and by the back / forward
// history (nav/places) when the user leaves it.
#include "session/chat_view.hpp"

#include "session/view_place.hpp"
#include "session/view_state.hpp"

#include <algorithm>

namespace ed::session {

ViewPlace ChatView::place() const {
	ViewPlace p;
	if (!conversation_) return p;
	const std::vector<Block>& blocks = conversation_->blocks();
	const size_t n = blocks.size();
	p.following = stick_bottom_ || n == 0;
	if (!p.following) {
		if (pin_block_ < n) { // put back, not laid out yet (its tab not shown since)
			p.top = block_ref(blocks, pin_block_);
			p.dy = pin_dy_;
		} else if (offsets_.size() >= 2) {
			const size_t m = std::min(n, offsets_.size() - 1);
			size_t top = static_cast<size_t>(std::upper_bound(offsets_.begin(), offsets_.begin() + static_cast<std::ptrdiff_t>(m), scroll_) - offsets_.begin());
			top = top > 0 ? top - 1 : 0;
			p.top = block_ref(blocks, top);
			p.dy = scroll_ - offsets_[top];
		} else p.following = true;
	}
	p.cards = card_overrides(blocks);
	for (const size_t first : open_turns_) {
		if (first < n) p.turns.push_back(block_ref(blocks, first));
	}
	std::sort(p.turns.begin(), p.turns.end(), [](const BlockRef& a, const BlockRef& b) { return a.index < b.index; });
	p.groups.assign(open_groups_.begin(), open_groups_.end());
	std::sort(p.groups.begin(), p.groups.end());
	if (has_selection() && anchor_.block < n && caret_.block < n) {
		p.selection = true;
		p.sel_from = block_ref(blocks, anchor_.block);
		p.sel_from_offset = anchor_.offset;
		p.sel_to = block_ref(blocks, caret_.block);
		p.sel_to_offset = caret_.offset;
	}
	return p;
}

void ChatView::restore_place(const ViewPlace& p) {
	if (!conversation_) return;
	apply_cards(*conversation_, p.cards);
	const std::vector<Block>& blocks = conversation_->blocks();
	const size_t n = blocks.size();
	const BlockFinder finder(blocks);
	for (const BlockRef& t : p.turns) {
		if (const std::optional<size_t> at = finder.find(t)) open_turns_.insert(*at);
	}
	for (const std::string& g : p.groups) open_groups_.insert(g);
	if (p.selection) {
		const std::optional<size_t> from = finder.find(p.sel_from), to = finder.find(p.sel_to);
		if (from && to) {
			anchor_ = { *from, std::min(p.sel_from_offset, source_of(blocks[*from]).size()) };
			caret_ = { *to, std::min(p.sel_to_offset, source_of(blocks[*to]).size()) };
		}
	}
	if (p.following) {
		stick_bottom_ = true;
	} else {
		// the block it was on, else (the conversation changed there) about the same place by its index
		std::optional<size_t> at = finder.find(p.top);
		if (!at && n > 0) at = std::min(p.top.index, n - 1);
		if (at) {
			stick_bottom_ = false;
			pin_block_ = *at;
			pin_dy_ = p.dy;
			keep_from_bottom_ = -1.0f;
		}
	}
	refresh();
}

} // namespace ed::session
