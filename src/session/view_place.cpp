#include "session/view_place.hpp"

#include <algorithm>

namespace ed::session {

namespace {

// FNV-1a
void mix(uint32_t& h, std::string_view text) {
	for (const char c : text) {
		h ^= static_cast<uint8_t>(c);
		h *= 16777619u;
	}
	h ^= 0xFFu; // a separator: "ab"+"c" is not "a"+"bc"
	h *= 16777619u;
}

} // namespace

uint32_t block_fingerprint(const Block& b) {
	uint32_t h = 2166136261u;
	const char kind = static_cast<char>('A' + static_cast<int>(b.kind));
	mix(h, std::string_view(&kind, 1));
	// what the editor's history keeps of it (session/session_history: not a tool call's id): the same after
	// a restart. Twins (the same call twice) are told apart by their place (BlockFinder: the nearest)
	mix(h, b.tool_name);
	mix(h, std::string_view(b.tool_arg).substr(0, 120));
	// the start of what it says (a tool's text is its output's head, not kept the same everywhere)
	if (b.kind != Block::Kind::Tool && b.kind != Block::Kind::Approval) mix(h, std::string_view(b.text).substr(0, 96));
	return h;
}

BlockRef block_ref(const std::vector<Block>& blocks, size_t index) {
	BlockRef r;
	r.index = index;
	if (index < blocks.size()) r.hash = block_fingerprint(blocks[index]);
	return r;
}

BlockFinder::BlockFinder(const std::vector<Block>& blocks) {
	at_.reserve(blocks.size());
	for (size_t i = 0; i < blocks.size(); ++i) at_[block_fingerprint(blocks[i])].push_back(i);
}

std::optional<size_t> BlockFinder::find(const BlockRef& ref) const {
	const auto it = at_.find(ref.hash);
	if (it == at_.end()) return std::nullopt;
	const std::vector<size_t>& v = it->second;
	// the nearest to its index (a tie: the earlier one)
	const auto up = std::lower_bound(v.begin(), v.end(), ref.index);
	if (up == v.end()) return v.back();
	if (up == v.begin()) return *up;
	const size_t after = *up, before = *(up - 1);
	return ref.index - before <= after - ref.index ? before : after;
}

std::optional<size_t> resolve_block(const std::vector<Block>& blocks, const BlockRef& ref) { return BlockFinder(blocks).find(ref); }

bool default_collapsed(const Block& b) {
	if (b.kind == Block::Kind::Tool) return b.state != Block::State::Failed; // errors are worth seeing
	return b.kind == Block::Kind::Thinking || b.kind == Block::Kind::Skill;
}

std::vector<std::pair<BlockRef, bool>> card_overrides(const std::vector<Block>& blocks) {
	std::vector<std::pair<BlockRef, bool>> out;
	for (size_t i = 0; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		// only what a card folds: a tool, thinking, a skill, a bot's report with details
		const bool card = b.kind == Block::Kind::Tool || b.kind == Block::Kind::Thinking || b.kind == Block::Kind::Skill ||
			(b.kind == Block::Kind::Text && !b.expanded.empty());
		if (card && b.collapsed != default_collapsed(b)) out.emplace_back(BlockRef{ i, block_fingerprint(b) }, b.collapsed);
	}
	return out;
}

size_t apply_cards(Conversation& conversation, const std::vector<std::pair<BlockRef, bool>>& cards) {
	size_t changed = 0;
	if (cards.empty()) return 0;
	const BlockFinder finder(conversation.blocks());
	for (const auto& [ref, collapsed] : cards) {
		const std::optional<size_t> at = finder.find(ref);
		if (!at) continue;
		Block& b = conversation.block(*at);
		if (b.collapsed == collapsed) continue;
		b.collapsed = collapsed;
		++b.revision;
		++changed;
	}
	return changed;
}

} // namespace ed::session
