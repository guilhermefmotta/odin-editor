#include "git/commit_graph.hpp"

#include "core/appearance.hpp"
#include "core/avatar.hpp"

#include <algorithm>
#include <cmath>
#include <string_view>

namespace ed {

namespace {

constexpr float kRowHeight = 24.0f;
constexpr float kLaneWidth = 12.0f;
constexpr float kLeft = 10.0f;
constexpr float kFontSize = 12.0f;
constexpr float kChipFontSize = 10.5f;

struct Rgb {
	float r, g, b;
};
// lane colors: the theme's own (core/appearance): accent, violet, green, amber, red, cyan, then
// mixes of them, set at the start of each paint
Rgb kLaneColors[8] = { { 0.22f, 0.74f, 0.97f }, { 0.74f, 0.76f, 1.00f }, { 0.20f, 0.83f, 0.60f },
	{ 0.98f, 0.75f, 0.14f }, { 1.00f, 0.55f, 0.62f }, { 0.49f, 0.83f, 0.99f }, { 0.64f, 0.90f, 0.21f }, { 0.80f, 0.60f, 0.90f } };
Rgb kGreen = { 0.20f, 0.83f, 0.60f }, kAmber = { 0.98f, 0.75f, 0.14f }, kViolet = { 0.74f, 0.76f, 1.0f };
// the theme's text colors (core/appearance), set at the start of each paint
Rgb kText = { 0.89f, 0.88f, 0.92f };
Rgb kDim = { 0.53f, 0.57f, 0.60f };
Rgb kAccent = { 0.22f, 0.74f, 0.97f };
Rgb kCanvas = { 0.07f, 0.08f, 0.11f };
bool g_dark = true;
void use_palette() {
	const auto p = ed::appearance::palette();
	g_dark = p.dark;
	kText = { p.text.r, p.text.g, p.text.b };
	kDim = { p.dim.r, p.dim.g, p.dim.b };
	kAccent = { p.accent.r, p.accent.g, p.accent.b };
	kCanvas = { p.input.r, p.input.g, p.input.b };
	auto rgb = [](const ed::appearance::Rgba& c) { return Rgb{ c.r, c.g, c.b }; };
	auto mix = [](Rgb a, Rgb b) { return Rgb{ (a.r + b.r) * 0.5f, (a.g + b.g) * 0.5f, (a.b + b.b) * 0.5f }; };
	kGreen = rgb(p.green);
	kAmber = rgb(p.amber);
	kViolet = rgb(p.violet);
	kLaneColors[0] = rgb(p.accent);
	kLaneColors[1] = rgb(p.violet);
	kLaneColors[2] = rgb(p.green);
	kLaneColors[3] = rgb(p.amber);
	kLaneColors[4] = rgb(p.red);
	kLaneColors[5] = rgb(p.cyan);
	kLaneColors[6] = mix(rgb(p.accent), rgb(p.green));
	kLaneColors[7] = mix(rgb(p.red), rgb(p.violet));
}

const Rgb& lane_color(int index) {
	return kLaneColors[static_cast<size_t>(index) % (sizeof(kLaneColors) / sizeof(kLaneColors[0]))];
}

float lane_x(int lane) { return kLeft + static_cast<float>(lane) * kLaneWidth; }

// draws an edge; a change of lane is a soft S curve
void edge(RPainter* painter, float x0, float y0, float x1, float y1, const Rgb& c) {
	if (std::fabs(x0 - x1) < 0.5f) {
		Rdraw_line(painter, x0, y0, x1, y1, 1.6f, c.r, c.g, c.b, 0.9f);
	} else {
		const float my = (y0 + y1) * 0.5f;
		Rdraw_curve(painter, x0, y0, x0, my, x1, my, x1, y1, 1.6f, c.r, c.g, c.b, 0.9f);
	}
}

float text_width(Rid font, float size, const std::string& text) {
	float w = 0.0f, h = 0.0f;
	Rfont_measure_text(font, size, text.c_str(), &w, &h);
	return w;
}

} // namespace

CommitGraphView::CommitGraphView() {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	font_ = Rfont_get_default();
	Rwidget_set_focusable(widget_, R_TRUE);
	Rcustom_set_paint_callback(widget_, &CommitGraphView::paint, this);
	Rwidget_set_event_callback(widget_, &CommitGraphView::event, this);
}

// the widget belongs to the window, which outlives the view's use (callbacks stop with it)
CommitGraphView::~CommitGraphView() = default;

void CommitGraphView::set_commits(std::vector<gitmodel::GraphCommit> commits, bool more) {
	std::string selected_hash = selected() ? selected()->hash : std::string();
	commits_ = std::move(commits);
	rows_ = gitmodel::layout_graph(commits_);
	more_ = more;
	asked_more_ = false;
	selected_ = -1;
	if (!selected_hash.empty()) {
		for (size_t i = 0; i < commits_.size(); ++i) {
			if (commits_[i].hash == selected_hash) selected_ = static_cast<int>(i);
		}
	}
	clamp_scroll();
	Rwidget_invalidate(widget_);
}

void CommitGraphView::set_remotes(std::set<std::string> remotes) {
	if (remotes == remotes_) return;
	remotes_ = std::move(remotes);
	Rwidget_invalidate(widget_);
}

void CommitGraphView::set_worktree_branches(std::set<std::string> branches) {
	if (branches == worktree_branches_) return;
	worktree_branches_ = std::move(branches);
	Rwidget_invalidate(widget_);
}

const gitmodel::GraphCommit* CommitGraphView::selected() const {
	return selected_ >= 0 && selected_ < static_cast<int>(commits_.size()) ? &commits_[static_cast<size_t>(selected_)] : nullptr;
}

void CommitGraphView::set_empty_text(std::string text) {
	empty_text_ = std::move(text);
	Rwidget_invalidate(widget_);
}

// ---------------------------------------------------------------------------
//  Painting: only the rows in view
// ---------------------------------------------------------------------------

void CommitGraphView::paint(Rid, RPainter* painter, float width, float height, void* user_data) {
	auto* self = static_cast<CommitGraphView*>(user_data);
	if (height != self->view_height_) {
		self->view_height_ = height;
		self->clamp_scroll();
	}
	use_palette();
	Rdraw_push_clip_rect(painter, 0.0f, 0.0f, width, height);
	if (self->commits_.empty()) {
		Rdraw_text(painter, R_INVALID_ID, kFontSize, 14.0f, 10.0f, self->empty_text_.c_str(), kDim.r, kDim.g, kDim.b, 1.0f);
	} else {
		const size_t first = static_cast<size_t>(std::max(0.0f, std::floor(self->scroll_ / kRowHeight)));
		const size_t last = std::min(self->commits_.size(), static_cast<size_t>(std::ceil((self->scroll_ + height) / kRowHeight)) + 1);
		for (size_t i = first; i < last; ++i) self->paint_row(painter, i, static_cast<float>(i) * kRowHeight - self->scroll_, width);
		// a thin scroll indicator
		const float total = static_cast<float>(self->commits_.size()) * kRowHeight;
		if (total > height) {
			const float bar = std::max(24.0f, height * height / total);
			const float y = (height - bar) * (self->scroll_ / (total - height));
			const float ink = g_dark ? 1.0f : 0.0f;
			Rdraw_rect(painter, width - 4.0f, y, 3.0f, bar, 1.5f, ink, ink, ink, g_dark ? 0.18f : 0.22f);
		}
	}
	Rdraw_pop_clip_rect(painter);
	self->check_more();
}

void CommitGraphView::paint_row(RPainter* painter, size_t index, float y, float width) const {
	const gitmodel::GraphCommit& c = commits_[index];
	const gitmodel::GraphRow& row = rows_[index];
	const bool selected = static_cast<int>(index) == selected_;
	if (selected) Rdraw_rect(painter, 2.0f, y + 1.0f, width - 8.0f, kRowHeight - 2.0f, 5.0f, kAccent.r, kAccent.g, kAccent.b, 0.16f);
	else if (static_cast<int>(index) == hovered_) Rdraw_rect(painter, 2.0f, y + 1.0f, width - 8.0f, kRowHeight - 2.0f, 5.0f, g_dark ? 1.0f : 0.0f, g_dark ? 1.0f : 0.0f, g_dark ? 1.0f : 0.0f, g_dark ? 0.04f : 0.05f);

	const float mid = y + kRowHeight * 0.5f;
	for (const auto& e : row.upper) edge(painter, lane_x(e.from_lane), y, lane_x(e.to_lane), mid, lane_color(e.color));
	for (const auto& e : row.lower) {
		const float x0 = e.from_lane < 0 ? lane_x(row.lane) : lane_x(e.from_lane);
		edge(painter, x0, mid, lane_x(e.to_lane), y + kRowHeight, lane_color(e.color));
	}
	const Rgb& dot = lane_color(row.color);
	if (c.parents.size() > 1) {
		// a merge: a ring
		Rdraw_circle(painter, lane_x(row.lane), mid, 4.5f, dot.r, dot.g, dot.b, 1.0f);
		Rdraw_circle(painter, lane_x(row.lane), mid, 2.4f, kCanvas.r, kCanvas.g, kCanvas.b, 1.0f);
	} else {
		Rdraw_circle(painter, lane_x(row.lane), mid, 4.0f, dot.r, dot.g, dot.b, 1.0f);
	}

	// refs as chips, then the subject, then author and date
	float x = lane_x(row.width) + 4.0f;
	const float text_y = y + (kRowHeight - 15.0f) * 0.5f;
	std::string_view refs = c.refs;
	while (!refs.empty() && x < width - 40.0f) {
		const size_t comma = refs.find(", ");
		std::string_view ref = refs.substr(0, comma);
		refs = comma == std::string_view::npos ? std::string_view() : refs.substr(comma + 2);
		// each kind its own pill: HEAD (the current branch) filled with the accent, a local branch
		// green, a remote gray with its remote dim, a tag amber with a diamond, a branch checked out
		// in another worktree violet with a square
		enum class Kind { Head, Detached, Local, Remote, Tag, Worktree } kind = Kind::Local;
		if (ref.starts_with("HEAD -> ")) {
			ref.remove_prefix(8);
			kind = Kind::Head;
		} else if (ref == "HEAD") {
			kind = Kind::Detached;
		} else if (ref.starts_with("tag: ")) {
			ref.remove_prefix(5);
			kind = Kind::Tag;
		} else if (worktree_branches_.count(std::string(ref))) {
			kind = Kind::Worktree;
		} else if (const size_t slash = ref.find('/'); slash != std::string_view::npos && remotes_.count(std::string(ref.substr(0, slash)))) {
			kind = Kind::Remote; // "origin/main" (a local "feature/x" has no remote's name first)
		}
		Rgb color = kGreen;
		std::string label(ref);
		bool solid = false;
		switch (kind) {
		case Kind::Head: color = kAccent; solid = true; label = "\xE2\x97\x8F " + label; break;
		case Kind::Detached: color = kLaneColors[4]; solid = true; label = "HEAD (detached)"; break;
		case Kind::Local: color = kGreen; break;
		case Kind::Remote: color = kDim; label = "\xE2\x87\xA3 " + label; break;
		case Kind::Tag: color = kAmber; label = "\xE2\x97\x86 " + label; break;
		case Kind::Worktree: color = kViolet; label = "\xE2\x96\xA3 " + label; break;
		}
		const float w = text_width(font_, kChipFontSize, label) + 12.0f;
		const float ch = kRowHeight - 8.0f;
		if (solid) {
			Rdraw_rect(painter, x, y + 4.0f, w, ch, ch * 0.5f, color.r, color.g, color.b, 1.0f);
			Rdraw_text(painter, R_INVALID_ID, kChipFontSize, x + 6.0f, y + (kRowHeight - 13.5f) * 0.5f, label.c_str(), 1.0f, 1.0f, 1.0f, 1.0f);
		} else {
			Rdraw_rect(painter, x, y + 4.0f, w, ch, ch * 0.5f, color.r, color.g, color.b, g_dark ? 0.20f : 0.13f);
			Rdraw_rect_outline(painter, x + 0.5f, y + 4.5f, w - 1.0f, ch - 1.0f, ch * 0.5f, 1.0f, color.r, color.g, color.b, 0.45f);
			Rdraw_text(painter, R_INVALID_ID, kChipFontSize, x + 6.0f, y + (kRowHeight - 13.5f) * 0.5f, label.c_str(), color.r, color.g, color.b, 1.0f);
		}
		x += w + 4.0f;
	}
	const std::string meta = c.author + ", " + c.when;
	const float meta_w = text_width(font_, kFontSize - 1.0f, meta);
	const bool show_meta = width - x > meta_w + 150.0f;
	Rdraw_push_clip_rect(painter, x, y, std::max(0.0f, width - x - (show_meta ? meta_w + 40.0f : 8.0f)), kRowHeight);
	Rdraw_text(painter, R_INVALID_ID, kFontSize, x + 2.0f, text_y, c.subject.c_str(), kText.r, kText.g, kText.b, 1.0f);
	Rdraw_pop_clip_rect(painter);
	if (show_meta) {
		Rdraw_text(painter, R_INVALID_ID, kFontSize - 1.0f, width - meta_w - 10.0f, text_y + 1.0f, meta.c_str(), kDim.r, kDim.g, kDim.b, 1.0f);
		// the author's initials in a circle of their color, before the name
		const float r = 8.0f, cx = width - meta_w - 10.0f - r - 6.0f, cy = y + kRowHeight * 0.5f;
		float ar, ag, ab;
		avatar::rgb(avatar::color(c.author), ar, ag, ab);
		Rdraw_circle(painter, cx, cy, r, ar, ag, ab, 1.0f);
		const std::string ini = avatar::initials(c.author);
		const float iw = text_width(font_, 8.0f, ini);
		Rdraw_text(painter, R_INVALID_ID, 8.0f, cx - iw * 0.5f, cy - 5.5f, ini.c_str(), 1.0f, 1.0f, 1.0f, 1.0f);
	}
}

// ---------------------------------------------------------------------------
//  Input
// ---------------------------------------------------------------------------

void CommitGraphView::clamp_scroll() {
	const float total = static_cast<float>(commits_.size()) * kRowHeight;
	scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, total - view_height_));
}

void CommitGraphView::scroll_by(float dy) {
	scroll_ += dy;
	clamp_scroll();
	Rwidget_invalidate(widget_);
}

void CommitGraphView::ensure_visible(int index) {
	const float top = static_cast<float>(index) * kRowHeight;
	if (top < scroll_) scroll_ = top;
	else if (view_height_ > 0.0f && top + kRowHeight > scroll_ + view_height_) scroll_ = top + kRowHeight - view_height_;
	clamp_scroll();
}

void CommitGraphView::select(int index, bool notify) {
	if (commits_.empty()) return;
	index = std::clamp(index, 0, static_cast<int>(commits_.size()) - 1);
	selected_ = index;
	ensure_visible(index);
	Rwidget_invalidate(widget_);
	if (notify && on_select) on_select(commits_[static_cast<size_t>(index)]);
}

// the last screen of rows is in view: the next page
void CommitGraphView::check_more() {
	if (!more_ || asked_more_ || !on_more) return;
	const float total = static_cast<float>(commits_.size()) * kRowHeight;
	if (scroll_ + view_height_ * 2.0f < total) return;
	asked_more_ = true;
	on_more();
}

int CommitGraphView::event(Rid widget, const REvent* e, void* user_data) {
	auto* self = static_cast<CommitGraphView*>(user_data);
	const int count = static_cast<int>(self->commits_.size());
	const int page = std::max(1, static_cast<int>(self->view_height_ / kRowHeight) - 1);
	auto row_at = [&](float local_y) {
		const int row = static_cast<int>(std::floor((local_y + self->scroll_) / kRowHeight));
		return row >= 0 && row < count ? row : -1;
	};
	switch (e->type) {
	case R_EVENT_MOUSE_WHEEL:
		self->scroll_by(-e->wheel_y * (e->wheel_precise ? 48.0f : kRowHeight * 3.0f));
		return R_TRUE;
	case R_EVENT_MOUSE_MOVE: {
		const int row = row_at(e->local_y);
		if (row != self->hovered_) {
			self->hovered_ = row;
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	}
	case R_EVENT_MOUSE_LEAVE:
		if (self->hovered_ != -1) {
			self->hovered_ = -1;
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_MOUSE_DOWN: {
		Rwidget_focus(widget);
		const int row = row_at(e->local_y);
		if (row < 0) return R_TRUE;
		self->select(row, row != self->selected_ || e->clicks < 2);
		if (e->button == R_MOUSE_RIGHT) {
			if (self->on_context) self->on_context(e->x, e->y);
		} else if (e->clicks >= 2 && self->on_open) {
			self->on_open(self->commits_[static_cast<size_t>(row)]);
		}
		return R_TRUE;
	}
	case R_EVENT_KEY_DOWN:
		if (count == 0) return R_FALSE;
		switch (e->key) {
		case R_KEY_UP: self->select(self->selected_ < 0 ? 0 : self->selected_ - 1, true); return R_TRUE;
		case R_KEY_DOWN: self->select(self->selected_ + 1, true); return R_TRUE;
		case R_KEY_PAGE_UP: self->select(self->selected_ - page, true); return R_TRUE;
		case R_KEY_PAGE_DOWN: self->select(self->selected_ + page, true); return R_TRUE;
		case R_KEY_HOME: self->select(0, true); return R_TRUE;
		case R_KEY_END: self->select(count - 1, true); return R_TRUE;
		case R_KEY_ENTER:
			if (const auto* c = self->selected(); c && self->on_open) self->on_open(*c);
			return R_TRUE;
		default: return R_FALSE;
		}
	default: return R_FALSE;
	}
}

} // namespace ed
