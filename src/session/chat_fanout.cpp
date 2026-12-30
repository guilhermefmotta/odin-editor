// The answers of several engines to one message (docs/plans/multi-engine-sessions.md, "Showing parallel
// answers"): cards under the message, one an engine, with its name, its state, what it said and "Use This
// Answer". Two or three stand side by side when each keeps a readable width, else one under the other.
// A chosen answer takes the whole width; the others fold to one line each (a click opens them again).
// Everything an engine said to the message is in its card, however late it came (session/fanout).
#include "session/chat_view.hpp"

#include "session/chat_paint.hpp"
#include "session/text_fit.hpp"

#include <algorithm>
#include <cmath>
#include <format>
#include <string>

namespace ed::session {

using namespace chat_paint;

namespace {

constexpr float kFanHead = 32.0f;      // a card's header
constexpr float kFanPad = 12.0f;       // inside a card, at its sides
constexpr float kFanGap = 10.0f;       // between cards
constexpr float kFanColumn = 330.0f;   // the narrowest card side by side (a prompt's buttons fit in it)
constexpr float kFanLine = 24.0f;      // "◐ Running make test"

// the user's own opening / folding of a card, kept with the groups of steps (ViewPlace::groups)
std::string fold_key(const Fanout& fan, const std::string& engine, bool open) { return (open ? "fan+" : "fan-") + fan.id + "#" + engine; }

std::string one_line(std::string_view text, size_t max) {
	std::string out;
	for (const char c : text.substr(0, max)) out += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
	while (!out.empty() && (static_cast<unsigned char>(out.back()) & 0xC0) == 0x80 && out.size() == max) out.pop_back();
	return out;
}

} // namespace

void ChatView::find_fanouts() {
	const std::vector<Block>& all = conversation_->blocks();
	const size_t n = all.size();
	fanouts_ = lane_now ? fanouts_of(all) : std::vector<Fanout>{};
	std::vector<FanCard> cards;
	owner_.assign(n, -1);
	fan_at_.assign(n, -1);
	for (size_t f = 0; f < fanouts_.size(); ++f) {
		size_t at = fanouts_[f].ask;
		for (size_t l = 0; l < fanouts_[f].lanes.size(); ++l) {
			FanCard c;
			c.fan = f;
			c.lane = l;
			for (const size_t i : fanouts_[f].lanes[l].blocks) {
				owner_[i] = static_cast<int>(cards.size());
				if (fanouts_[f].ask == Fanout::kNone) at = std::min(at, i); // its message is not here: where the answers start
			}
			cards.push_back(c);
		}
		if (at < n) fan_at_[at] = static_cast<int>(f);
	}
	fan_cards_ = std::move(cards);
	// several engines speak here: each answer says whose it is
	const std::string* engine = nullptr;
	bool several = false;
	for (const Block& b : all) {
		if (b.origin.kind != Block::Origin::Kind::Engine) continue;
		if (engine && *engine != b.origin.engine) several = true;
		engine = &b.origin.engine;
	}
	if (several != several_) {
		several_ = several;
		for (Layout& l : layouts_) l.revision = UINT32_MAX;
	}
	if (fanouts_.empty()) {
		groups_ = fold_steps ? group_tools(all) : std::vector<ToolGroup>{}; // unfolded: every step its own card
		turns_ = turns_of(all);
		main_turns_ = turns_.size();
		return;
	}
	std::vector<size_t> own;
	for (size_t i = 0; i < n; ++i)
		if (owner_[i] < 0) own.push_back(i);
	groups_ = fold_steps ? group_tools(all, own) : std::vector<ToolGroup>{};
	turns_ = turns_of(all, own);
	main_turns_ = turns_.size();
	for (const FanCard& c : fan_cards_) {
		const std::vector<size_t>& said = fanouts_[c.fan].lanes[c.lane].blocks;
		if (fold_steps)
			for (const ToolGroup& g : group_tools(all, said)) groups_.push_back(g);
		for (const TurnInfo& t : turns_of(all, said)) turns_.push_back(t);
	}
}

bool ChatView::is_open(const Fanout& fan, const Fanout::Lane& lane) const {
	if (open_groups_.count(fold_key(fan, lane.engine, true))) return true;
	if (open_groups_.count(fold_key(fan, lane.engine, false))) return false;
	return fan.picked.empty() || fan.picked == lane.engine;
}

void ChatView::set_open(const FanCard& c, bool open) {
	const Fanout& fan = fanouts_[c.fan];
	const std::string& engine = fan.lanes[c.lane].engine;
	open_groups_.erase(fold_key(fan, engine, !open));
	open_groups_.insert(fold_key(fan, engine, open));
}

// each card's state, whether it is open, and its place across the pane (the heights come with place())
void ChatView::arrange_fanouts(float width) {
	const std::vector<Block>& all = conversation_->blocks();
	const float room = std::max(120.0f, width - 2.0f * kPadX);
	bool primary_shown = false;
	for (size_t from = 0; from < fan_cards_.size();) {
		const size_t fan = fan_cards_[from].fan;
		size_t end = from, open = 0;
		for (; end < fan_cards_.size() && fan_cards_[end].fan == fan; ++end) {
			FanCard& c = fan_cards_[end];
			const Fanout::Lane& lane = fanouts_[fan].lanes[c.lane];
			c.now = lane_now(fanouts_[fan].id, lane.engine);
			c.busy = c.now.state != LaneNow::State::Done;
			c.open = is_open(fanouts_[fan], lane);
			// a prompt that waits is never folded away
			if (c.now.state == LaneNow::State::NeedsYou)
				c.open = c.open || std::any_of(lane.blocks.begin(), lane.blocks.end(), [&](size_t i) {
					return all[i].kind == Block::Kind::Approval && all[i].answer == Block::Answer::Pending;
				});
			if (c.open) ++open;
			primary_shown = primary_shown || (c.now.primary && c.busy);
		}
		const float columns = static_cast<float>(open);
		const float column = (room - (columns - 1.0f) * kFanGap) / std::max(1.0f, columns);
		const bool side = open >= 2 && open <= 3 && column >= kFanColumn;
		size_t k = 0;
		for (size_t i = from; i < end; ++i) {
			FanCard& c = fan_cards_[i];
			c.w = c.open && side ? std::floor(column) : room;
			c.x = kPadX + (c.open && side ? static_cast<float>(k++) * (std::floor(column) + kFanGap) : 0.0f);
		}
		from = end;
	}
	// the answering engine's bubble at the end would say again what its card says
	if (primary_shown)
		std::erase_if(live_, [](const LiveRow& r) {
			return r.main && r.plan.empty() && r.subs.empty() && r.cards.empty() && r.notice.empty() && r.prompt_keys.empty();
		});
}

ChatView::Cell ChatView::cell_of(size_t block) const {
	if (block >= owner_.size() || owner_[block] < 0 || embed_row_.count(block)) return {};
	const FanCard& c = fan_cards_[static_cast<size_t>(owner_[block])];
	return { c.x + kFanPad, c.w - 2.0f * kFanPad };
}

float ChatView::place_fanout(size_t fan, float y, const PutBlock& put) {
	const Fanout& f = fanouts_[fan];
	float bottom = y;       // of the cards placed so far
	float row = y, last_x = -1.0f;
	std::vector<FanCard*> side;
	auto level = [&] { // cards side by side: as tall as the tallest
		float h = 0.0f;
		for (const FanCard* c : side) h = std::max(h, c->h);
		for (FanCard* c : side) c->h = h;
		side.clear();
	};
	for (FanCard& c : fan_cards_) {
		if (c.fan != fan || !c.open) continue;
		const Fanout::Lane& lane = f.lanes[c.lane];
		if (c.x <= last_x) { // the next one under it
			level();
			row = bottom + kFanGap;
		}
		last_x = c.x;
		c.y = row;
		// a text has room above it, a framed block (a prompt, an error) none
		const std::vector<Block>& all = conversation_->blocks();
		const auto first = std::find_if(lane.blocks.begin(), lane.blocks.end(), [&](size_t i) {
			return all[i].kind == Block::Kind::Text || all[i].kind == Block::Kind::Approval || all[i].kind == Block::Kind::Error;
		});
		float at = c.y + kFanHead + (first != lane.blocks.end() && all[*first].kind != Block::Kind::Text ? kFanPad : 0.0f);
		int previous = -1;
		for (const size_t i : lane.blocks) put(i, at, previous, { c.x + kFanPad, c.w - 2.0f * kFanPad });
		c.line_y = -1.0f;
		if (c.busy || lane.blocks.empty()) {
			c.line_y = at + (at == c.y + kFanHead ? 8.0f : -4.0f);
			at = c.line_y + kFanLine + 4.0f;
		}
		c.button_y = -1.0f;
		if (f.can_pick() && lane.answer != Fanout::kNone && !c.busy) {
			c.button_y = at;
			at += kButtonH + kFanPad;
		}
		c.h = at - c.y;
		bottom = std::max(bottom, at);
		side.push_back(&c);
	}
	level();
	for (FanCard& c : fan_cards_) {
		if (c.fan != fan || c.open) continue;
		if (bottom > y) bottom += 6.0f;
		c.y = bottom;
		c.h = kFanHead;
		c.line_y = c.button_y = -1.0f;
		for (const size_t i : f.lanes[c.lane].blocks) {
			offsets_[i] = c.y;
			footer_at_[i] = -1;
		}
		bottom += c.h;
	}
	return bottom + kGap;
}

std::string ChatView::doing(const FanCard& c) const {
	const Fanout::Lane& lane = fanouts_[c.fan].lanes[c.lane];
	using S = LaneNow::State;
	switch (c.now.state) {
	case S::Done: return lane.blocks.empty() ? "No answer" : "";
	case S::NeedsYou: return "Waiting for you";
	case S::Paused: return "Paused (usage limit)" + (c.now.note.empty() ? std::string() : " " + c.now.note);
	case S::Queued: return "Starts when its turn at work ends";
	case S::Working: break;
	}
	if (lane.blocks.empty()) return "Starting\xE2\x80\xA6";
	const Block& b = conversation_->blocks()[lane.blocks.back()];
	if (b.kind == Block::Kind::Tool && b.state == Block::State::Running) return one_line(b.label.empty() ? b.tool_name + " " + b.tool_arg : b.label, 200);
	if (b.kind == Block::Kind::Text && b.streamed) return "Writing\xE2\x80\xA6";
	return "Thinking\xE2\x80\xA6";
}

void ChatView::paint_fanouts(const CardPaint& p, float height) {
	using S = LaneNow::State;
	const float fs = size_of(Style::Dim);
	const float line = text_height(Style::Dim);
	auto rect = [&](float x, float y, float w, float h, float radius, Rgba c) { Rdraw_rect(p.painter, x, y, w, h, radius, c.r, c.g, c.b, c.a); };
	auto outline = [&](float x, float y, float w, float h, float radius, Rgba c) { Rdraw_rect_outline(p.painter, x, y, w, h, radius, 1.0f, c.r, c.g, c.b, c.a); };
	auto draw = [&](float size, float x, float y, const std::string& s, Rgba c) {
		if (!s.empty()) Rdraw_text(p.painter, ui_font_, size, x, y, s.c_str(), c.r, c.g, c.b, c.a);
	};
	const Measure small = [&](std::string_view piece) { return advance(ui_font_, fs, piece); };
	for (size_t k = 0; k < fan_cards_.size(); ++k) {
		const FanCard& c = fan_cards_[k];
		const float top = c.y - scroll_;
		if (top > height || top + c.h < 0.0f) continue;
		const Fanout& fan = fanouts_[c.fan];
		const Fanout::Lane& lane = fan.lanes[c.lane];
		const size_t anchor = fan.ask != Fanout::kNone ? fan.ask : lane.blocks.empty() ? 0 : lane.blocks.front();
		const bool chosen = !fan.picked.empty() && fan.picked == lane.engine;
		const bool hot = hover_fan_ == static_cast<int>(k);
		// the card: a plate with a hairline; the chosen one edged in green
		if (!g_dark) {
			rect(c.x, top + 1.0f, c.w, c.h + 1.0f, 12.0f, Rgba{ 0, 0, 0, 0.035f });
			rect(c.x, top, c.w, c.h, 12.0f, Rgba{ 1, 1, 1, 1 });
		} else {
			rect(c.x, top, c.w, c.h, 12.0f, ink(0.045f));
		}
		outline(c.x, top, c.w, c.h, 12.0f, chosen ? fade(kGreen, 0.65f) : ink(0.11f));
		// its header: the engine's badge, its model, its state, the chevron
		const float ty = top + std::floor((kFanHead - line) * 0.5f);
		const std::string name = engine_name ? engine_name(lane.engine) : lane.engine;
		const float bw = small(name) + 16.0f, bh = 20.0f;
		rect(c.x + 8.0f, top + (kFanHead - bh) * 0.5f, bw, bh, bh * 0.5f, ink(0.10f));
		draw(fs, c.x + 16.0f, ty, name, ink(0.95f));
		draw(fs, c.x + c.w - 20.0f, ty, c.open ? "\xE2\x96\xBE" : "\xE2\x96\xB8", hot ? p.text : p.dim);
		std::string state;
		Rgba color = p.dim;
		switch (c.now.state) {
		case S::Working: state = "\xE2\x97\x90 Working", color = kAmber; break;
		case S::NeedsYou: state = "\xE2\x97\x86 Needs you", color = kAmber; break;
		case S::Paused: state = "\xE2\x8F\xB8 Paused", color = kAmber; break;
		case S::Queued: state = "\xE2\x98\xB0 Queued"; break;
		case S::Done:
			if (chosen) state = "\xE2\x9C\x93 The answer", color = kGreen;
			else if (lane.failed) state = "\xE2\x9C\x95 Failed", color = kRed;
			else if (lane.blocks.empty()) state = "No answer";
			else state = "\xE2\x9C\x93 Done";
			break;
		}
		const float sx = c.x + c.w - 28.0f - small(state);
		draw(fs, sx, ty, state, color);
		// between them: the model, or a folded card's first words
		std::string middle = lane.model;
		if (!c.open && lane.answer != Fanout::kNone) middle = one_line(conversation_->blocks()[lane.answer].text, 300);
		const float mx = c.x + 8.0f + bw + 8.0f;
		if (sx - 10.0f - mx > 24.0f) draw(fs, mx, ty, ellipsize_end(middle, sx - 10.0f - mx, small), p.dim);
		hits_.push_back({ c.x, top, c.w, kFanHead, anchor, Action::ToggleFan, static_cast<int>(k) });
		if (!c.open) continue;
		rect(c.x + 1.0f, top + kFanHead - 1.0f, c.w - 2.0f, 1.0f, 0.0f, ink(0.06f));
		if (c.line_y >= 0.0f) {
			const std::string now = doing(c);
			const bool waits = c.now.state == S::NeedsYou || c.now.state == S::Paused;
			draw(fs, c.x + kFanPad, c.line_y - scroll_ + 3.0f, ellipsize_end(now, c.w - 2.0f * kFanPad, small), waits ? kAmber : p.dim);
		}
		if (c.button_y >= 0.0f) {
			const char* label = chosen ? "Keep All Answers" : "Use This Answer";
			const float w = small(label) + 24.0f, x = c.x + kFanPad, y = c.button_y - scroll_;
			rect(x, y, w, kButtonH, 7.0f, ink(hot ? 0.12f : 0.07f));
			outline(x, y, w, kButtonH, 7.0f, ink(0.14f));
			draw(fs, x + 12.0f, y + std::floor((kButtonH - line) * 0.5f), label, p.text);
			hits_.push_back({ x, y, w, kButtonH, anchor, Action::PickAnswer, static_cast<int>(k) });
		}
	}
}

void ChatView::act_fanout(size_t card, Action action) {
	if (card >= fan_cards_.size()) return;
	const FanCard c = fan_cards_[card];
	stick_bottom_ = false;
	if (action == Action::ToggleFan) {
		set_open(c, !c.open);
		return;
	}
	const Fanout& fan = fanouts_[c.fan];
	const std::string id = fan.id, engine = fan.lanes[c.lane].engine;
	const std::string pick = fan.picked == engine ? std::string() : engine;
	// the choice opens its card and folds the others: what was opened or folded by hand before it is over
	std::erase_if(open_groups_, [&](const std::string& g) { return g.starts_with("fan+" + id + "#") || g.starts_with("fan-" + id + "#"); });
	if (on_pick_answer) on_pick_answer(id, pick);
}

size_t ChatView::block_at(float y, float x) const {
	if (offsets_.size() < 2) return 0;
	if (fanouts_.empty()) {
		const size_t i = static_cast<size_t>(std::upper_bound(offsets_.begin(), offsets_.end() - 1, y) - offsets_.begin());
		return i > 0 ? i - 1 : 0;
	}
	size_t best = 0;
	float top = -1.0f;
	for (size_t i = 0; i + 1 < offsets_.size(); ++i) {
		if (offsets_[i] > y || offsets_[i] < top) continue;
		if (x >= 0.0f) {
			if (hidden(i)) continue;
			if (const Cell c = cell_of(i); c.w > 0.0f && (x < c.x - kFanPad || x > c.x + c.w + kFanPad)) continue;
		}
		best = i;
		top = offsets_[i];
	}
	return best;
}

bool ChatView::in_selection(size_t block, Pos from, Pos to) const {
	if (block < from.block || block > to.block) return false;
	if (to.block >= owner_.size() || owner_[from.block] < 0 || owner_[from.block] != owner_[to.block]) return true;
	return owner_[block] == owner_[from.block];
}

std::string ChatView::dump_fanouts() const {
	static const char* const kStates[] = { "done", "working", "needs-you", "paused", "queued" };
	std::string out;
	for (const FanCard& c : fan_cards_) {
		const Fanout& fan = fanouts_[c.fan];
		const Fanout::Lane& lane = fan.lanes[c.lane];
		out += std::format("{} {} {} x={:.0f} y={:.0f} w={:.0f} h={:.0f} {}{}{} blocks={} pick={}\n", fan.id, lane.engine, c.open ? "open" : "folded", c.x, c.y, c.w, c.h,
			kStates[static_cast<int>(c.now.state)], lane.failed ? " failed" : "", fan.picked == lane.engine && !fan.picked.empty() ? " chosen" : "",
			lane.blocks.size(), c.button_y >= 0.0f ? 1 : 0);
	}
	return out;
}

bool ChatView::click_fanout(size_t card, const std::string& what) {
	const Action action = what == "toggle" ? Action::ToggleFan : Action::PickAnswer;
	for (const Hit& h : hits_) {
		if (h.action != action || h.index != static_cast<int>(card)) continue;
		act_fanout(card, action);
		refresh();
		return true;
	}
	return false;
}

} // namespace ed::session
