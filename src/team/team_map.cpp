#include "team/team_map.hpp"

#include "activity/activity_hub.hpp"
#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <format>

namespace ed {

using namespace teamfaces;

TeamMap::TeamMap(EditorApp& app, Team& team, std::function<void(const std::string&)> edit, std::function<void()> create)
	: app_(app), team_(team), edit_(std::move(edit)), create_(std::move(create)) {}

TeamMap::~TeamMap() { *alive_ = false; }

bool TeamMap::build() {
	if (modal_) return canvas_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Team Map", "sparkle", "teammap.content");
	modal_->set_size_policy("team-map", 0.80f, 0.88f);
	const std::string xml = R"x(<VBox Spacing="0" Slot.Padding="14,8,14,12">
		<HBox Spacing="8">
			<Label Name="teammap.summary" Class="dim" Slot.VAlign="Center" Slot.Fill="1"/>
			<Button Name="teammap.new" Style="Primary">New Bot...</Button>
		</HBox>
		<VBox Name="teammap.canvas" Slot.Fill="1" MinHeight="260"/>
	</VBox>)x";
	const Rid root = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (root == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root);
	Rslot_set_fill(root, 1.0f);
	summary_ = Rwidget_find(root, "teammap.summary");
	Rbutton_set_clicked_callback(Rwidget_find(root, "teammap.new"), [](Rid, void* user_data) {
		auto* self = static_cast<TeamMap*>(user_data);
		post_ui([self, alive = self->alive_] {
			if (*alive) self->create_();
		});
	}, this);
	canvas_ = Rwidget_create(R_WIDGET_CUSTOM);
	font_ = Rfont_get_default();
	bold_ = Rfont_get_variant(font_, R_FONT_BOLD);
	Rcustom_set_paint_callback(canvas_, &TeamMap::paint, this);
	Rwidget_set_event_callback(canvas_, &TeamMap::event, this);
	Rwidget_add_child(Rwidget_find(root, "teammap.canvas"), canvas_);
	Rslot_set_fill(canvas_, 1.0f);
	modal_->on_close = [this] { tick_.cancel(); };
	listener_ = app_.activity().model().subscribe([this, alive = alive_] {
		if (*alive) refresh();
	});
	return true;
}

void TeamMap::open() {
	if (!build()) return;
	hovered_.clear();
	modal_->open();
	refresh();
}

const TeamMap::Face* TeamMap::find(const std::string& id) const {
	for (const Face& n : nodes_)
		if (n.id == id) return &n;
	return nullptr;
}

bool TeamMap::live() const {
	return std::any_of(nodes_.begin(), nodes_.end(), [](const Face& n) { return n.state == activity::State::Working; });
}

void TeamMap::refresh() {
	if (!modal_ || !modal_->visible()) return;
	nodes_ = read(app_, team_, demo_);
	int busy = 0, needs = 0;
	for (size_t i = 1; i < nodes_.size(); ++i) {
		if (nodes_[i].state == activity::State::Working) ++busy;
		if (nodes_[i].state == activity::State::NeedsYou) ++needs;
	}
	const size_t bots = nodes_.size() - 1;
	std::string text = bots == 0 ? std::string("Only Maestro for now: create a bot and it shows up here")
								 : std::format("{} bot{} around Maestro", bots, bots == 1 ? "" : "s");
	if (busy) text += std::format(" \xC2\xB7 {} working", busy);
	if (needs) text += std::format(" \xC2\xB7 {} need{} you", needs, needs == 1 ? "s" : "");
	Rlabel_set_text(summary_, text.c_str());
	if (!live() || Raccessibility_get_reduce_motion()) tick_.cancel();
	else if (!tick_.active())
		tick_.start(1.0 / 24.0, true, [this] {
			phase_ = std::fmod(phase_ + 1.0f / 36.0f, 1.0f);
			Rwidget_invalidate(canvas_);
		});
	Rwidget_invalidate(canvas_);
}

int TeamMap::at(float x, float y) const {
	for (size_t i = 0; i < nodes_.size(); ++i) {
		const Face& n = nodes_[i];
		if (x >= n.x && y >= n.y && x < n.x + n.w && y < n.y + n.h) return static_cast<int>(i);
	}
	return -1;
}

void TeamMap::draw_node(RPainter* p, const Face& n, float scale, bool centre) {
	const bool dark = Rtheme_is_dark() != 0, hot = hovered_ == n.id, on = lit(n.state);
	const Rgb ink = theme(R_COLOR_TEXT), st = state_color(n.state, dark);
	const float alpha = n.enabled ? 1.0f : 0.42f;
	const float cx = n.x + n.w * 0.5f, r = (centre ? 40.0f : 27.0f) * scale, cy = n.y + r + 8.0f * scale;
	if (hot) {
		const Rgb hover = theme(R_COLOR_ROW_HOVERED);
		Rdraw_rect(p, n.x + 2, n.y, n.w - 4, n.h - 2, 12.0f * scale, hover.r, hover.g, hover.b, theme_alpha(R_COLOR_ROW_HOVERED));
	}
	teamfaces::draw(p, n, cx, cy, r, scale, bold_);
	float y = cy + r + (on ? 9.0f : 5.0f) * scale;
	const float width = n.w - 14.0f * scale;
	const float name = (centre ? 14.5f : 13.0f) * scale, small = 11.0f * scale;
	centred(p, bold_, name, cx, y, width, n.name, ink, alpha);
	y += name * 1.35f;
	// what it is; at work: its state, in the state's color
	const std::string words = !n.enabled ? "off" : state_words(n.state);
	if (on) centred(p, bold_, small, cx, y, width, words, dark ? st : mix(st, { 0, 0, 0 }, 0.25f), 1.0f);
	else centred(p, font_, small, cx, y, width, n.enabled ? n.role : (n.role.empty() ? words : n.role + " \xC2\xB7 " + words), ink, 0.68f * alpha);
	y += small * 1.35f;
	centred(p, font_, small, cx, y, width, n.engine, ink, 0.5f * alpha);
}

void TeamMap::paint(Rid, RPainter* p, float width, float height, void* user_data) {
	auto* self = static_cast<TeamMap*>(user_data);
	if (self->nodes_.empty() || width < 1 || height < 1) return;
	const bool dark = Rtheme_is_dark() != 0;
	const teammap::Layout map = teammap::arrange(self->nodes_.size() - 1, width / height);
	const teammap::Place place = teammap::fit(map, width, height, self->pan_x_, self->pan_y_);
	self->overflows_ = place.overflows;
	const float s = place.scale;
	for (size_t i = 0; i < self->nodes_.size(); ++i) {
		Face& n = self->nodes_[i];
		const teammap::Spot spot = i == 0 ? teammap::Spot{} : map.spots[i - 1];
		n.w = (i == 0 ? teammap::kCentreW : teammap::kCellW) * s;
		n.h = (i == 0 ? teammap::kCentreH : teammap::kCellH) * s;
		n.x = place.x + spot.x * s - n.w * 0.5f;
		n.y = place.y + spot.y * s - n.h * 0.5f;
	}
	Rdraw_push_clip_rect(p, 0, 0, width, height);
	// the lines under the faces: the faint ones first, the live ones over them
	const Rgb ink = theme(R_COLOR_TEXT);
	// a line stops at the words under a face and goes on past them (the sheet's color is the theme's own:
	// nothing here could paint over the line)
	struct Words {
		float x0, y0, x1, y1;
	};
	std::vector<Words> words;
	for (const Face& n : self->nodes_) {
		const bool centre = &n == &self->nodes_[0];
		const float r = (centre ? 40.0f : 27.0f) * s, middle = n.x + n.w * 0.5f;
		float w = text_width(self->bold_, (centre ? 14.5f : 13.0f) * s, n.name);
		w = std::max(w, text_width(self->font_, 11.0f * s, n.enabled ? n.role : n.role + " \xC2\xB7 off"));
		w = std::min(std::max(w, text_width(self->font_, 11.0f * s, n.engine)), n.w - 14.0f * s) * 0.5f + 6.0f * s;
		words.push_back({ middle - w, n.y + r * 2.0f + 8.0f * s, middle + w, n.y + n.h });
	}
	const auto covered = [&](float x, float y) {
		return std::any_of(words.begin(), words.end(), [&](const Words& w) { return x > w.x0 && x < w.x1 && y > w.y0 && y < w.y1; });
	};
	struct Curve { // from (x0, y0) to (x1, y1), pulled by (mx, my)
		float x0, y0, mx, my, x1, y1;
		std::pair<float, float> at(float t) const {
			const float u = 1.0f - t, a = u * u * u, b = 3.0f * u * t, d = t * t * t;
			return { a * x0 + b * mx + d * x1, a * y0 + b * my + d * y1 };
		}
	};
	const auto draw = [&](const Curve& c, float thickness, Rgb color, float alpha) {
		const int steps = std::max(8, static_cast<int>(std::hypot(c.x1 - c.x0, c.y1 - c.y0) / 6.0f));
		// whole runs in one stroke where it is straight, else a piece at a time
		const bool straight = std::abs((c.mx - c.x0) * (c.y1 - c.y0) - (c.my - c.y0) * (c.x1 - c.x0)) < 1.0f;
		auto start = c.at(0.0f), last = start;
		bool drawing = !covered(start.first, start.second);
		const auto stroke = [&](std::pair<float, float> a, std::pair<float, float> b) {
			Rdraw_line(p, a.first, a.second, b.first, b.second, thickness, color.r, color.g, color.b, alpha);
		};
		for (int i = 1; i <= steps; ++i) {
			const auto q = c.at(static_cast<float>(i) / static_cast<float>(steps));
			const bool show = !covered(q.first, q.second);
			if (drawing && (!show || !straight || i == steps)) {
				stroke(start, show ? q : last);
				start = q;
			}
			if (show && !drawing) start = q;
			drawing = show;
			last = q;
		}
	};
	const auto face = [&](const Face& n) {
		const float r = (&n == &self->nodes_[0] ? 40.0f : 27.0f) * s;
		return std::pair{ n.x + n.w * 0.5f, n.y + r + 8.0f * s };
	};
	for (const bool live : { false, true })
		for (size_t i = 1; i < self->nodes_.size(); ++i) {
			const Face& n = self->nodes_[i];
			if (lit(n.state) != live || !n.enabled) continue;
			const Face* from = n.caller.empty() ? nullptr : self->find(n.caller);
			const auto [x0, y0] = face(from ? *from : self->nodes_[0]);
			const auto [x1, y1] = face(n);
			// between two bots: bent, so it does not run through the faces between them
			const float bend = from ? 0.22f : 0.0f;
			const Curve curve{ x0, y0, (x0 + x1) * 0.5f - (y1 - y0) * bend, (y0 + y1) * 0.5f + (x1 - x0) * bend, x1, y1 };
			if (!live) {
				draw(curve, 1.0f, ink, dark ? 0.12f : 0.11f);
				continue;
			}
			const Rgb c = state_color(n.state, dark);
			draw(curve, 2.2f, c, 1.0f); // opaque: the pieces of a bent one overlap
			if (n.state != activity::State::Working) continue;
			for (const float shift : { 0.0f, 0.5f }) { // the work on its way to it
				const auto [dx, dy] = curve.at(std::fmod(self->phase_ + shift, 1.0f));
				if (!covered(dx, dy)) Rdraw_circle(p, dx, dy, 3.6f * s, c.r, c.g, c.b, 1.0f);
			}
		}
	for (size_t i = 0; i < self->nodes_.size(); ++i) self->draw_node(p, self->nodes_[i], s, i == 0);
	Rdraw_pop_clip_rect(p);
}

int TeamMap::event(Rid widget, const REvent* event, void* user_data) {
	auto* self = static_cast<TeamMap*>(user_data);
	const float x = event->local_x, y = event->local_y;
	switch (event->type) {
	case R_EVENT_MOUSE_MOVE: {
		if (self->down_ && !Rwindow_is_mouse_button_down(event->window, R_MOUSE_LEFT)) self->down_ = false;
		if (self->down_) {
			if (std::hypot(x - self->press_x_, y - self->press_y_) > 5.0f) self->moved_ = true;
			if (self->moved_ && self->overflows_) {
				self->pan_x_ = self->start_x_ + x - self->press_x_;
				self->pan_y_ = self->start_y_ + y - self->press_y_;
				Rwidget_invalidate(widget);
			}
			return R_TRUE;
		}
		const int i = self->at(x, y);
		const std::string hot = i < 0 ? std::string() : self->nodes_[static_cast<size_t>(i)].id;
		if (hot != self->hovered_) {
			self->hovered_ = hot;
			Rwidget_invalidate(widget);
		}
		std::string tip;
		if (i >= 0) {
			const Face& n = self->nodes_[static_cast<size_t>(i)];
			tip = lit(n.state) && !n.doing.empty() ? std::format("{}: {}\nClick: its specification", state_words(n.state), n.doing) : std::string("Click: its specification");
		}
		Rwidget_set_tooltip(widget, tip.c_str());
		Rwidget_set_cursor(widget, i >= 0 ? R_CURSOR_HAND : R_CURSOR_ARROW);
		return R_FALSE;
	}
	case R_EVENT_MOUSE_LEAVE:
		if (!self->hovered_.empty()) {
			self->hovered_.clear();
			Rwidget_invalidate(widget);
		}
		return R_FALSE;
	case R_EVENT_MOUSE_DOWN: {
		if (event->button != R_MOUSE_LEFT) return R_FALSE;
		const int i = self->at(x, y);
		self->pressed_ = i < 0 ? std::string() : self->nodes_[static_cast<size_t>(i)].id;
		self->down_ = true;
		self->moved_ = false;
		self->press_x_ = x;
		self->press_y_ = y;
		self->start_x_ = self->pan_x_;
		self->start_y_ = self->pan_y_;
		return R_TRUE;
	}
	case R_EVENT_MOUSE_UP: {
		if (event->button != R_MOUSE_LEFT || !self->down_) return R_FALSE;
		self->down_ = false;
		const int i = self->at(x, y);
		if (self->moved_ || i < 0 || self->nodes_[static_cast<size_t>(i)].id != self->pressed_) return R_TRUE;
		post_ui([self, alive = self->alive_, id = self->pressed_] {
			if (*alive) self->edit_(id);
		});
		return R_TRUE;
	}
	case R_EVENT_MOUSE_WHEEL: {
		if (!self->overflows_) return R_FALSE;
		const float step = event->wheel_precise ? 24.0f : 48.0f;
		self->pan_x_ += event->wheel_x * step;
		self->pan_y_ += event->wheel_y * step;
		Rwidget_invalidate(widget);
		return R_TRUE;
	}
	default: return R_FALSE;
	}
}

void TeamMap::test(const std::string& command) {
	if (command == "demo") {
		demo_ = true;
		refresh();
	} else if (command == "close") {
		if (modal_) modal_->close();
	} else if (command.starts_with("hover:")) {
		float x = 0, y = 0, w = 0, h = 0;
		const Face* n = find(command.substr(6));
		if (!n || canvas_ == R_INVALID_ID) return;
		Rwidget_get_rect(canvas_, &x, &y, &w, &h);
		Rwindow_inject_mouse_move(app_.window(), x + n->x + n->w * 0.5f, y + n->y + n->h * 0.4f);
	} else if (command == "dump") {
		std::fprintf(stderr, "[teammap] open=%d bots=%zu live=%d overflows=%d\n", modal_ && modal_->visible() ? 1 : 0, nodes_.empty() ? size_t{ 0 } : nodes_.size() - 1,
			live() ? 1 : 0, overflows_ ? 1 : 0);
		for (const Face& n : nodes_)
			std::fprintf(stderr, "[teammap] %s state=%s runs=%d caller=%s engine=%s box=%.0f,%.0f,%.0f,%.0f\n", n.id.c_str(), activity::state_key(n.state), n.runs,
				n.caller.empty() ? "-" : n.caller.c_str(), n.engine.c_str(), n.x, n.y, n.w, n.h);
	}
}

} // namespace ed
