// Where a chat was, over a conversation's blocks (docs/plans/multitasking.md B2a, M6): the pure part of
// ChatView::place() / restore_place() (no widget), shared with the unit tests and the switch benchmark.
//
//   - block_ref / block_fingerprint: a block named by its index and a hash of what it is (its kind, its
//     tool's name and argument, the start of its text: what the editor's history keeps), stable across a restart's re-read
//   - card_overrides: the cards whose collapsed state is not the one a conversation read back gives them
//     (a tool / thinking / skill card is folded, the rest open): what the user opened or folded by hand
//   - apply_cards: those states put back (only on blocks whose fingerprint still matches)
#pragma once

#include "session/agent_protocol.hpp"
#include "session/view_state.hpp"

#include <cstdint>
#include <optional>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ed::session {

uint32_t block_fingerprint(const Block& block);
BlockRef block_ref(const std::vector<Block>& blocks, size_t index);
// The blocks by fingerprint: a ref is the block with its fingerprint nearest its index, anywhere in the
// conversation (one read back after a restart has lost its thinking blocks and the "Saved session"
// notice: hundreds of blocks fewer before a place in a long session). Built once for many refs.
class BlockFinder {
public:
	explicit BlockFinder(const std::vector<Block>& blocks);
	std::optional<size_t> find(const BlockRef& ref) const;

private:
	std::unordered_map<uint32_t, std::vector<size_t>> at_; // ascending indices
};
// one ref (builds a finder: for several, build one)
std::optional<size_t> resolve_block(const std::vector<Block>& blocks, const BlockRef& ref);
// what a block read back from the editor's history starts as (folded or not)
bool default_collapsed(const Block& block);
std::vector<std::pair<BlockRef, bool>> card_overrides(const std::vector<Block>& blocks);
// the blocks whose state changed (their revision bumped): how many
size_t apply_cards(Conversation& conversation, const std::vector<std::pair<BlockRef, bool>>& cards);

} // namespace ed::session
