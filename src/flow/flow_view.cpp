#include "flow/flow_view.hpp"

#include "core/appearance.hpp"

#include <algorithm>
#include <cmath>
#include <format>

namespace ed {

namespace {

constexpr float kCardW = 204.0f, kCardH = 88.0f, kGapX = 46.0f, kGapY = 20.0f;

struct Col {
	float r, g, b;
};
Col rgb(const appearance::Rgba& c) { return { c.r, c.g, c.b }; }

struct Ink {
	bool dark = true;
	Col text, dim, muted, accent, card, border, canvas, green, red, amber, violet, cyan;
};
Ink g_ink;

void use_palette(Rid widget) {
	const auto p = appearance::palette(widget);
	g_ink.dark = p.dark;
	g_ink.text = rgb(p.strong);
	g_ink.dim = rgb(p.dim);
	g_ink.muted = rgb(p.muted);
	g_ink.accent = rgb(p.accent);
	g_ink.card = rgb(p.card);
	g_ink.border = rgb(p.border);
	g_ink.canvas = rgb(p.input);
	g_ink.green = rgb(p.green);
	g_ink.red = rgb(p.red);
	g_ink.amber = rgb(p.amber);
	g_ink.violet = rgb(p.violet);
	g_ink.cyan = rgb(p.cyan);
}

Col state_color(flow::NodeState s) {
	switch (s) {
	case flow::NodeState::Running: return g_ink.accent;
	case flow::NodeState::Waiting:
	case flow::NodeState::Stalled: return g_ink.amber;
	case flow::NodeState::Done: return g_ink.green;
	case flow::NodeState::Failed: return g_ink.red;
	default: return g_ink.dim;
	}
}

float text_w(float size, const std::string& t) {
	float w = 0, h = 0;
	Rfont_measure_text(Rfont_get_default(), size, t.c_str(), &w, &h);
	return w;
}

// `t` cut with an ellipsis to fit `max` (UTF-8 safe)
std::string fit_text(const std::string& t, float size, float max) {
	if (text_w(size, t) <= max) return t;
	std::string s = t;
	while (!s.empty() && text_w(size, s + "\xE2\x80\xA6") > max) {
		s.pop_back();
		while (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0x80) s.pop_back();
		if (!s.empty() && (static_cast<unsigned char>(s.back()) & 0xC0) == 0xC0) s.pop_back();
	}
	return s + "\xE2\x80\xA6";
}

std::string one_line(std::string s) {
	for (char& c : s) {
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	}
	return s;
}

} // namespace

FlowGraphView::FlowGraphView() {
	widget_ = Rwidget_create(R_WIDGET_CUSTOM);
	Rwidget_set_focusable(widget_, R_TRUE);
	Rcustom_set_paint_callback(widget_, &FlowGraphView::paint, this);
	Rwidget_set_event_callback(widget_, &FlowGraphView::event, this);
}

// the widget belongs to the window, which outlives the view's use (as the commit graph's)
FlowGraphView::~FlowGraphView() = default;

void FlowGraphView::set_graph(const flow::Graph& graph) {
	const bool other = graph.session != graph_.session;
	const size_t before = graph_.nodes.size();
	graph_ = graph;
	layout_ = flow::layout(graph_, kCardW, kCardH, kGapX, kGapY);
	if (!graph_.node(selected_)) selected_.clear();
	if (other || before == 0 || graph_.nodes.size() != before) {
		fitted_ = false;
		user_moved_ = false;
	}
	Rwidget_invalidate(widget_);
}

void FlowGraphView::set_empty_text(std::string text) {
	empty_text_ = std::move(text);
	Rwidget_invalidate(widget_);
}

void FlowGraphView::select(const std::string& id, bool notify) {
	selected_ = id;
	Rwidget_invalidate(widget_);
	if (notify && on_select) on_select(id);
}

void FlowGraphView::fit() {
	fitted_ = false;
	user_moved_ = false;
	Rwidget_invalidate(widget_);
}

void FlowGraphView::tick(int64_t now) {
	now_ = now;
	Rwidget_invalidate(widget_);
}

void FlowGraphView::paint(Rid widget, RPainter* p, float width, float height, void* user_data) {
	auto* self = static_cast<FlowGraphView*>(user_data);
	// a new size while the user has not moved the view: fitted again
	if (!self->user_moved_ && (std::abs(width - self->view_w_) > 1.0f || std::abs(height - self->view_h_) > 1.0f)) self->fitted_ = false;
	self->view_w_ = width;
	self->view_h_ = height;
	use_palette(widget);
	Rdraw_push_clip_rect(p, 0, 0, width, height);
	// a dotted canvas
	const float dot = g_ink.dark ? 1.0f : 0.0f;
	for (float y = 12; y < height; y += 22)
		for (float x = 12; x < width; x += 22) Rdraw_circle(p, x, y, 0.8f, dot, dot, dot, g_ink.dark ? 0.06f : 0.08f);
	if (self->graph_.nodes.empty()) {
		Rdraw_text(p, R_INVALID_ID, 13.0f, 20.0f, 18.0f, self->empty_text_.c_str(), g_ink.dim.r, g_ink.dim.g, g_ink.dim.b, 1.0f);
		Rdraw_pop_clip_rect(p);
		return;
	}
	if (!self->fitted_ && width > 10 && height > 10) {
		self->fitted_ = true;
		const float w = std::max(1.0f, self->layout_.width), h = std::max(1.0f, self->layout_.height);
		self->zoom_ = std::clamp(std::min((width - 48.0f) / w, (height - 48.0f) / h), 0.45f, 1.25f);
		self->pan_x_ = std::max(24.0f, (width - w * self->zoom_) * 0.5f);
		self->pan_y_ = std::max(24.0f, (height - h * self->zoom_) * 0.5f);
	}
	const float z = self->zoom_;
	auto X = [&](float x) { return self->pan_x_ + x * z; };
	auto Y = [&](float y) { return self->pan_y_ + y * z; };
	const auto& L = self->layout_;
	// edges first
	for (const auto& e : L.edges) {
		const auto& a = L.nodes[e.from];
		const auto& b = L.nodes[e.to];
		const flow::Node& to = self->graph_.nodes[e.to];
		const Col c = e.kind == "review-of" ? g_ink.amber : (to.state == flow::NodeState::Queued || to.state == flow::NodeState::Skipped) ? g_ink.dim : g_ink.muted;
		const float alpha = e.kind == "review-of" ? 0.95f : 0.7f;
		if (!e.back) {
			const float x0 = X(a.x + kCardW), y0 = Y(a.y + kCardH * 0.5f), x1 = X(b.x), y1 = Y(b.y + kCardH * 0.5f);
			const float mx = (x0 + x1) * 0.5f;
			Rdraw_curve(p, x0, y0, mx, y0, mx, y1, x1, y1, 1.6f * std::max(0.7f, z), c.r, c.g, c.b, alpha);
			// the arrow head
			const float s = 5.0f * z;
			Rdraw_triangle(p, x1, y1, x1 - s * 1.4f, y1 - s, x1 - s * 1.4f, y1 + s, c.r, c.g, c.b, alpha);
			if (!e.label.empty() || e.count > 1) {
				const std::string label = e.label.empty() ? std::format("\xC3\x97{}", e.count) : e.label;
				const float fs = 10.0f * z, tw = text_w(fs, label);
				const float lx = mx - tw * 0.5f, ly = (y0 + y1) * 0.5f - 8.0f * z;
				Rdraw_rect(p, lx - 5 * z, ly - 1 * z, tw + 10 * z, 15 * z, 7 * z, g_ink.canvas.r, g_ink.canvas.g, g_ink.canvas.b, 0.95f);
				Rdraw_text(p, R_INVALID_ID, fs, lx, ly, label.c_str(), g_ink.muted.r, g_ink.muted.g, g_ink.muted.b, 1.0f);
			}
		} else {
			// a loop: an arc under the cards, from the reviewer back to what it sends back to
			const float x0 = X(a.x + kCardW * 0.5f), y0 = Y(a.y + kCardH), x1 = X(b.x + kCardW * 0.5f), y1 = Y(b.y + kCardH);
			const float drop = (28.0f + 10.0f * std::abs(static_cast<float>(a.layer - b.layer))) * z;
			const float low = std::max(y0, y1) + drop;
			Rdraw_curve(p, x0, y0, x0, low, x1, low, x1, y1, 1.8f * std::max(0.7f, z), c.r, c.g, c.b, alpha);
			const float s = 5.0f * z;
			Rdraw_triangle(p, x1, y1, x1 - s, y1 + s * 1.4f, x1 + s, y1 + s * 1.4f, c.r, c.g, c.b, alpha);
			// the round counter: "review ×2" in a rounded pill
			const std::string label = e.label.empty() ? std::format("\xE2\x86\xBB \xC3\x97{}", e.count + 1) : "\xE2\x86\xBB " + e.label;
			const float fs = 10.5f * z, tw = text_w(fs, label);
			const float cx = (x0 + x1) * 0.5f, cy = low - 5.0f * z;
			Rdraw_rect(p, cx - tw * 0.5f - 7 * z, cy - 8 * z, tw + 14 * z, 17 * z, 8.5f * z, c.r, c.g, c.b, 0.18f);
			Rdraw_rect_outline(p, cx - tw * 0.5f - 7 * z, cy - 8 * z, tw + 14 * z, 17 * z, 8.5f * z, 1.0f, c.r, c.g, c.b, 0.7f);
			Rdraw_text(p, R_INVALID_ID, fs, cx - tw * 0.5f, cy - 6.5f * z, label.c_str(), g_ink.text.r, g_ink.text.g, g_ink.text.b, 1.0f);
		}
	}
	for (size_t i = 0; i < L.nodes.size(); ++i) self->paint_card(p, self->graph_.nodes[i], X(L.nodes[i].x), Y(L.nodes[i].y));
	// the zoom, small, bottom right
	const std::string zl = std::format("{}%", static_cast<int>(std::round(z * 100)));
	Rdraw_text(p, R_INVALID_ID, 10.0f, width - text_w(10.0f, zl) - 10, height - 18, zl.c_str(), g_ink.dim.r, g_ink.dim.g, g_ink.dim.b, 0.8f);
	Rdraw_pop_clip_rect(p);
}

void FlowGraphView::paint_card(RPainter* p, const flow::Node& n, float x, float y) const {
	const float z = zoom_;
	const float w = kCardW * z, h = kCardH * z, r = 10.0f * z;
	const Col sc = state_color(n.state);
	const bool selected = n.id == selected_, hovered = n.id == hovered_;
	const bool faded = n.state == flow::NodeState::Queued || n.state == flow::NodeState::Skipped;
	// shadow, surface, border
	Rdraw_rect(p, x + 1 * z, y + 2 * z, w, h, r, 0, 0, 0, g_ink.dark ? 0.35f : 0.08f);
	Rdraw_rect(p, x, y, w, h, r, g_ink.card.r, g_ink.card.g, g_ink.card.b, 1.0f);
	if (selected) Rdraw_rect_outline(p, x - 2 * z, y - 2 * z, w + 4 * z, h + 4 * z, r + 2 * z, 2.0f, g_ink.accent.r, g_ink.accent.g, g_ink.accent.b, 1.0f);
	else Rdraw_rect_outline(p, x, y, w, h, r, 1.0f, g_ink.border.r, g_ink.border.g, g_ink.border.b, hovered ? 1.0f : 0.8f);
	// the state stripe on the left
	Rdraw_rect(p, x + 1.5f * z, y + 8 * z, 3.5f * z, h - 16 * z, 1.75f * z, sc.r, sc.g, sc.b, faded ? 0.45f : 1.0f);
	const Face face = face_of ? face_of(n) : Face{};
	const float a = faded ? 0.55f : 1.0f;
	// the mascot
	const float m = 30.0f * z;
	if (face.texture != R_INVALID_ID) Rdraw_image(p, face.texture, x + 12 * z, y + 10 * z, m, m, 1, 1, 1, a);
	else Rdraw_circle(p, x + 12 * z + m * 0.5f, y + 10 * z + m * 0.5f, m * 0.45f, face.r, face.g, face.b, a);
	// the engine / model badge, top right
	std::string engine = n.engine.empty() ? std::string() : (engine_name ? engine_name(n.engine) : n.engine);
	if (!n.model.empty()) engine += engine.empty() ? n.model : " \xC2\xB7 " + n.model;
	float badge_left = x + w - 10 * z;
	const float bfs = 9.5f * z;
	if (!engine.empty()) {
		const std::string b = fit_text(engine, bfs, 84 * z);
		const float bw = text_w(bfs, b) + 12 * z;
		badge_left = x + w - 10 * z - bw;
		const Col bc = n.engine == "claude" || n.engine.empty() ? g_ink.violet : n.engine == "codex" ? g_ink.cyan : g_ink.amber;
		Rdraw_rect(p, badge_left, y + 9 * z, bw, 16 * z, 8 * z, bc.r, bc.g, bc.b, 0.18f);
		Rdraw_text(p, R_INVALID_ID, bfs, badge_left + 6 * z, y + 10.5f * z, b.c_str(), bc.r, bc.g, bc.b, a);
	}
	// the name and its kind
	const float tx = x + 12 * z + m + 9 * z;
	const float nfs = 12.5f * z;
	const std::string name = fit_text(face.name.empty() ? n.teammate : face.name, nfs, badge_left - tx - 6 * z);
	Rdraw_text(p, R_INVALID_ID, nfs, tx, y + 9 * z, name.c_str(), g_ink.text.r, g_ink.text.g, g_ink.text.b, a);
	const char* kind = n.kind == "delegation" ? "delegated" : n.kind == "branch" ? "fan-out branch" : n.kind == "fanout" ? "merge" : n.kind == "judge" ? "judge"
		: n.kind == "subagent" ? "subagent" : n.kind == "background" ? "background agent" : n.kind == "flow" ? "flow" : n.kind == "session" ? "session" : "step";
	Rdraw_text(p, R_INVALID_ID, 9.5f * z, tx, y + 25 * z, kind, g_ink.dim.r, g_ink.dim.g, g_ink.dim.b, a);
	// its task / title
	const float lfs = 11.0f * z;
	const std::string line = fit_text(one_line(n.title.empty() ? n.task : n.title), lfs, w - 24 * z);
	Rdraw_text(p, R_INVALID_ID, lfs, x + 12 * z, y + 46 * z, line.c_str(), g_ink.muted.r, g_ink.muted.g, g_ink.muted.b, a);
	// state · elapsed · cost, and the STATUS word as a chip
	std::string meta = flow::state_key(n.state);
	if (!n.wait.empty() && (n.state == flow::NodeState::Waiting || n.state == flow::NodeState::Stalled)) meta = n.wait;
	const int64_t end = n.end > 0 ? n.end : now_;
	if (n.start > 0 && end >= n.start && n.kind != "session" && !faded) meta += " \xC2\xB7 " + flow::elapsed_text(end - n.start);
	if (n.cost_usd > 0) meta += " \xC2\xB7 " + flow::cost_text(n.cost_usd);
	const float mfs = 10.0f * z;
	float chip_left = x + w - 10 * z;
	if (!n.status_word.empty()) {
		const float cw = text_w(9.5f * z, n.status_word) + 12 * z;
		chip_left = x + w - 10 * z - cw;
		const std::string k = flow::status_kind(n.status_word, {});
		const Col cc = k == "ok" ? g_ink.green : k == "warn" ? g_ink.amber : k == "error" ? g_ink.red : g_ink.muted;
		Rdraw_rect(p, chip_left, y + h - 24 * z, cw, 16 * z, 8 * z, cc.r, cc.g, cc.b, 0.2f);
		Rdraw_text(p, R_INVALID_ID, 9.5f * z, chip_left + 6 * z, y + h - 22.5f * z, n.status_word.c_str(), cc.r, cc.g, cc.b, 1.0f);
	}
	const std::string mt = fit_text(meta, mfs, chip_left - x - 22 * z);
	Rdraw_circle(p, x + 15 * z, y + h - 16 * z, 3.2f * z, sc.r, sc.g, sc.b, faded ? 0.5f : 1.0f);
	Rdraw_text(p, R_INVALID_ID, mfs, x + 22 * z, y + h - 23 * z, mt.c_str(), g_ink.dim.r, g_ink.dim.g, g_ink.dim.b, 1.0f);
	// a loop's step: its rounds as a round counter on the corner
	if (n.rounds > 1) {
		const std::string rc = std::format("\xC3\x97{}", n.rounds);
		const float rw = std::max(20 * z, text_w(10 * z, rc) + 10 * z);
		Rdraw_rect(p, x + w - rw * 0.6f, y - 8 * z, rw, 18 * z, 9 * z, g_ink.amber.r, g_ink.amber.g, g_ink.amber.b, 1.0f);
		Rdraw_text(p, R_INVALID_ID, 10 * z, x + w - rw * 0.6f + (rw - text_w(10 * z, rc)) * 0.5f, y - 6.5f * z, rc.c_str(), 0.1f, 0.1f, 0.1f, 1.0f);
	}
}

std::string FlowGraphView::hit(float lx, float ly) const {
	for (size_t i = 0; i < layout_.nodes.size(); ++i) {
		const auto& n = layout_.nodes[i];
		const float x = pan_x_ + n.x * zoom_, y = pan_y_ + n.y * zoom_;
		if (lx >= x && lx <= x + kCardW * zoom_ && ly >= y && ly <= y + kCardH * zoom_) return graph_.nodes[i].id;
	}
	return {};
}

int FlowGraphView::event(Rid widget, const REvent* e, void* user_data) {
	auto* self = static_cast<FlowGraphView*>(user_data);
	switch (e->type) {
	case R_EVENT_MOUSE_WHEEL: {
		self->user_moved_ = true;
		const bool zoom = (e->modifiers & (R_MOD_CTRL | R_MOD_SUPER)) != 0;
		if (zoom) {
			const float before = self->zoom_;
			self->zoom_ = std::clamp(self->zoom_ * (1.0f + e->wheel_y * (e->wheel_precise ? 0.02f : 0.12f)), 0.3f, 2.5f);
			// around the pointer
			const float k = self->zoom_ / before;
			self->pan_x_ = e->local_x - (e->local_x - self->pan_x_) * k;
			self->pan_y_ = e->local_y - (e->local_y - self->pan_y_) * k;
		} else {
			const float step = e->wheel_precise ? 48.0f : 60.0f;
			self->pan_x_ += e->wheel_x * step;
			self->pan_y_ += e->wheel_y * step;
		}
		Rwidget_invalidate(widget);
		return R_TRUE;
	}
	case R_EVENT_MOUSE_DOWN: {
		Rwidget_focus(widget);
		self->dragging_ = true;
		self->moved_ = false;
		self->drag_x_ = e->local_x;
		self->drag_y_ = e->local_y;
		const std::string id = self->hit(e->local_x, e->local_y);
		if (!id.empty()) {
			self->select(id, true);
			if (e->clicks >= 2 && self->on_open) self->on_open(id);
		}
		return R_TRUE;
	}
	case R_EVENT_MOUSE_MOVE: {
		if (self->dragging_) {
			const float dx = e->local_x - self->drag_x_, dy = e->local_y - self->drag_y_;
			if (std::abs(dx) + std::abs(dy) > 2.0f) self->moved_ = true;
			if (self->moved_) {
				self->user_moved_ = true;
				self->pan_x_ += dx;
				self->pan_y_ += dy;
				self->drag_x_ = e->local_x;
				self->drag_y_ = e->local_y;
				Rwidget_invalidate(widget);
			}
			return R_TRUE;
		}
		const std::string id = self->hit(e->local_x, e->local_y);
		if (id != self->hovered_) {
			self->hovered_ = id;
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	}
	case R_EVENT_MOUSE_UP: self->dragging_ = false; return R_TRUE;
	case R_EVENT_MOUSE_LEAVE:
		self->dragging_ = false;
		if (!self->hovered_.empty()) {
			self->hovered_.clear();
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_KEY_DOWN:
		if (e->key == R_KEY_ENTER && !self->selected_.empty() && self->on_open) {
			self->on_open(self->selected_);
			return R_TRUE;
		}
		if (e->codepoint == '0' || e->key == R_KEY_HOME) {
			self->fit();
			return R_TRUE;
		}
		return R_FALSE;
	default: return R_FALSE;
	}
}

} // namespace ed
