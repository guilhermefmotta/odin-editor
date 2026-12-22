#include "plan/plan_review.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "plan/plan_center.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <format>

namespace ed::plan {

namespace {

std::string esc(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (char ch : text) {
		switch (ch) {
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '&': out += "&amp;"; break;
		case '"': out += "&quot;"; break;
		default: out += ch;
		}
	}
	return out;
}

std::string shorten(std::string_view s, size_t max) {
	std::string out;
	for (char c : s) out += c == '\n' ? ' ' : c;
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

std::string chip(const char* tone, const std::string& text, const std::string& tip = {}) {
	return std::format("<Border Class=\"chip {}\" Padding=\"6,0\" Slot.VAlign=\"Center\" Tooltip=\"{}\"><Label FontSize=\"10\">{}</Label></Border>", tone, esc(tip),
		esc(text));
}

const char* kind_tone(std::string_view kind) {
	if (kind == "risk") return "chip-red";
	if (kind == "unverified" || kind == "assumption") return "chip-amber";
	if (kind == "missing") return "chip-violet";
	if (kind == "alternative") return "chip-cyan";
	if (kind == "edits") return "chip-emerald";
	return "chip-cyan";
}

std::string relative(const std::string& path, const std::string& cwd) {
	if (!cwd.empty() && path.size() > cwd.size() + 1 && path.compare(0, cwd.size(), cwd) == 0 && path[cwd.size()] == '/') return path.substr(cwd.size() + 1);
	return path;
}

} // namespace

PlanReview::PlanReview(EditorApp& app, PlanCenter& center) : app_(app), center_(center) {}

PlanReview::~PlanReview() {
	*alive_ = false;
	if (modal_) modal_->on_close = nullptr;
}

Rid PlanReview::add_xml(Rid parent, const std::string& xml) {
	const Rid w = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (w != R_INVALID_ID && parent != R_INVALID_ID) Rwidget_add_child(parent, w);
	return w;
}

bool PlanReview::build() {
	if (root_ != R_INVALID_ID) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Plan Review", "sparkle", "plan_review.content");
	modal_->set_size_policy("plan_review", 0.86f, 0.88f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "plan_review.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	box_ = find_widget(root_, "plan.editor.box");
	side_ = find_widget(root_, "plan.side");
	state_ = find_widget(root_, "plan.state");
	state_box_ = find_widget(root_, "plan.state.box");
	sub_ = find_widget(root_, "plan.sub");
	views_ = find_widget(root_, "plan.view");
	note_ = find_widget(root_, "plan.note");
	notify_ = find_widget(root_, "plan.notify");
	approve_ = find_widget(root_, "plan.approve");
	askbox_ = find_widget(root_, "plan.askbox");
	ask_about_ = find_widget(root_, "plan.ask.about");
	ask_input_ = find_widget(root_, "plan.ask.input");
	tab_trail_ = find_widget(root_, "plan.tab.trail");
	tab_threads_ = find_widget(root_, "plan.tab.threads");
	auto editor = [this](bool read_only) {
		const Rid ed = Rtext_editor_create(nullptr);
		Rtext_editor_set_line_numbers(ed, R_FALSE);
		Rtext_editor_set_completion(ed, R_FALSE);
		Rtext_editor_set_word_wrap(ed, R_TRUE);
		Rtext_editor_set_read_only(ed, read_only ? R_TRUE : R_FALSE);
		if (app_.code_font() != R_INVALID_ID) Rtext_editor_set_font(ed, app_.code_font(), std::max(11.0f, app_.config().font_size - 0.5f));
		Rwidget_add_child(box_, ed);
		Rslot_set_fill(ed, 1.0f);
		return ed;
	};
	editor_ = editor(false);
	Rtext_editor_set_markdown(editor_, R_TRUE);
	Rtext_editor_set_placeholder(editor_, "The plan\xE2\x80\xA6");
	Rtext_editor_set_changed_callback(editor_, &PlanReview::on_text_changed, this);
	Rwidget_set_event_callback(editor_, &PlanReview::on_editor_event, this);
	viewer_ = editor(true);
	set_visible(viewer_, false);
	auto button = [this](Rid b, std::function<void()> fn) {
		if (b != R_INVALID_ID) on_click(b, std::move(fn), true);
	};
	button(find_widget(root_, "plan.ask"), [this] { begin_ask({}); });
	button(find_widget(root_, "plan.grill"), [this] {
		if (Plan* p = plan()) {
			threads_mode_ = true;
			center_.grill(*p);
		}
	});
	button(find_widget(root_, "plan.ask.send"), [this] { send_ask(); });
	button(find_widget(root_, "plan.ask.cancel"), [this] { end_ask(); });
	button(find_widget(root_, "plan.save"), [this] { save(false); });
	button(find_widget(root_, "plan.close"), [this] { close(); });
	button(approve_, [this] {
		if (Plan* p = plan()) {
			if (center_.approve(*p, text())) loaded_ = text();
		}
	});
	button(tab_trail_, [this] {
		threads_mode_ = false;
		render_side();
	});
	button(tab_threads_, [this] {
		threads_mode_ = true;
		render_side();
	});
	Rtext_input_set_committed_callback(ask_input_, [](Rid, const char*, void* u) {
		auto* self = static_cast<PlanReview*>(u);
		post_ui([self, alive = std::weak_ptr<bool>(self->alive_)] {
			if (const auto a = alive.lock(); a && *a) self->send_ask();
		});
	}, this);
	Rcheckbox_set_changed_callback(notify_, [](Rid, int checked, void* u) {
		auto* self = static_cast<PlanReview*>(u);
		if (self->syncing_) return;
		if (Plan* p = self->plan()) self->center_.set_notify(*p, checked != 0);
	}, this);
	Rcombo_box_set_changed_callback(views_, [](Rid, int index, void* u) {
		auto* self = static_cast<PlanReview*>(u);
		if (!self->syncing_) self->show_view(index);
	}, this);
	modal_->on_close = [this] {
		// closing saves: the planner is told when the plan changed
		if (plan()) save(true);
		end_ask();
	};
	return true;
}

Plan* PlanReview::plan() { return plan_id_.empty() ? nullptr : center_.plan(plan_id_); }

std::string PlanReview::text() const {
	if (editor_ == R_INVALID_ID) return {};
	const char* t = Rtext_editor_get_text(editor_);
	return t ? std::string(t) : std::string();
}

void PlanReview::open(const std::string& plan_id) {
	if (!build()) return;
	const bool other = plan_id != plan_id_;
	if (other && is_open() && plan()) save(false); // the plan shown before keeps its edits
	plan_id_ = plan_id;
	Plan* p = plan();
	if (!p) return;
	if (other || text() == loaded_) load_doc();
	view_ = 0;
	modal_->set_subtitle(p->title);
	modal_->open();
	center_.seen(*p);
	refresh();
	Rwidget_focus(editor_);
}

bool PlanReview::is_open() const { return modal_ && modal_->visible(); }

void PlanReview::close() {
	if (modal_ && modal_->visible()) modal_->close();
}

void PlanReview::load_doc() {
	Plan* p = plan();
	if (!p) return;
	loaded_ = center_.read_doc(*p);
	loaded_path_ = files::generic(center_.doc_path(*p));
	loaded_version_ = p->latest();
	syncing_ = true;
	Rtext_editor_set_text(editor_, loaded_.c_str());
	syncing_ = false;
}

void PlanReview::save(bool closing) {
	Plan* p = plan();
	if (!p) return;
	const std::string t = text();
	if (center_.save_doc(*p, t, closing)) loaded_ = t;
}

void PlanReview::refresh() {
	Plan* p = plan();
	if (!p || root_ == R_INVALID_ID) return;
	// a new version: the copy follows when the user has not touched it
	const std::string path = files::generic(center_.doc_path(*p));
	if (path != loaded_path_ || p->latest() != loaded_version_) {
		if (text() == loaded_) load_doc();
		else {
			// the user is editing: the copy stays theirs (Show › the new version, its diff)
			loaded_path_ = path;
			loaded_version_ = p->latest();
		}
	}
	render_header();
	render_views();
	render_side();
	annotate();
}

void PlanReview::render_header() {
	Plan* p = plan();
	if (!p) return;
	const State st = p->state();
	std::string label = state_label(st);
	if (st == State::Updated) label += std::format(" v{}", p->latest());
	set_text(state_, label);
	for (const char* c : { "chip-cyan", "chip-amber", "chip-violet", "chip-emerald" }) set_class(state_box_, c, false);
	set_class(state_box_, st == State::Waiting ? "chip-amber" : st == State::Updated ? "chip-violet" : st == State::Approved ? "chip-emerald" : "chip-cyan", true);
	std::string sub = std::format("{}  \xC2\xB7  {}  \xC2\xB7  {}  \xC2\xB7  v{}", p->title, center_.planner_name(*p), source_word(p->source), p->latest());
	if (!p->known_label.empty() && p->known_label != std::format("v{}", p->latest())) sub += " (the planner knows " + p->known_label + ")";
	if (p->source == Source::File) sub += "  \xC2\xB7  " + relative(p->file, p->cwd);
	set_text(sub_, sub);
	modal_->set_subtitle(p->title);
	syncing_ = true;
	Rcheckbox_set_checked(notify_, p->notify ? R_TRUE : R_FALSE);
	syncing_ = false;
	set_visible(approve_, center_.pending_approval(*p));
	std::string note = center_.note(p->id);
	const bool dirty = text() != loaded_;
	if (dirty) note = p->notify ? "Edited \xC2\xB7 Save or Close tells the planner" : "Edited \xC2\xB7 not saved";
	else if (p->edited(text()) && p->notify) note += note.empty() ? "Your copy differs from what the planner knows" : "";
	set_text(note_, note.empty() ? std::string(" ") : note);
	size_t open_threads = 0;
	for (const Thread& t : p->threads) open_threads += !t.resolved ? 1 : 0;
	Rbutton_set_text(tab_threads_, open_threads ? std::format("Threads ({})", open_threads).c_str() : "Threads");
	set_class(tab_trail_, "active", !threads_mode_);
	set_class(tab_threads_, "active", threads_mode_);
}

void PlanReview::render_views() {
	Plan* p = plan();
	if (!p) return;
	view_list_.clear();
	syncing_ = true;
	Rcombo_box_clear_items(views_);
	auto add = [&](View v, const std::string& label) {
		view_list_.push_back(v);
		Rcombo_box_add_item(views_, label.c_str());
	};
	add({ View::Kind::Copy, 0, 0 }, "Your copy (editable)");
	for (int n = p->latest(); n >= 1; --n) {
		const Version* v = p->version(n);
		add({ View::Kind::Version, n, 0 }, std::format("v{} \xC2\xB7 {}", n, v && v->origin == "user" ? "approved with your edits" : "the planner's"));
	}
	if (p->latest() >= 1) add({ View::Kind::Diff, p->latest(), 0 }, std::format("Diff: v{} \xE2\x86\x92 your copy", p->latest()));
	for (int a = p->latest() - 1; a >= 1; --a)
		for (int b = p->latest(); b > a; --b) add({ View::Kind::Diff, a, b }, std::format("Diff: v{} \xE2\x86\x92 v{}", a, b));
	if (view_ >= static_cast<int>(view_list_.size())) view_ = 0;
	Rcombo_box_set_selected(views_, view_);
	syncing_ = false;
}

void PlanReview::show_view(int index) {
	Plan* p = plan();
	if (!p || index < 0 || index >= static_cast<int>(view_list_.size())) return;
	view_ = index;
	const View v = view_list_[static_cast<size_t>(index)];
	const bool copy = v.kind == View::Kind::Copy;
	set_visible(editor_, copy);
	set_visible(viewer_, !copy);
	if (copy) return;
	auto text_of = [&](int n) -> std::string {
		if (n == 0) return text();
		const Version* ver = p->version(n);
		return ver ? ver->text : std::string();
	};
	if (v.kind == View::Kind::Version) {
		Rtext_editor_set_line_backgrounds(viewer_, nullptr, 0);
		Rtext_editor_set_markdown(viewer_, R_TRUE);
		Rtext_editor_set_text(viewer_, text_of(v.a).c_str());
		return;
	}
	const std::string diff = unified_diff(text_of(v.a), text_of(v.b), std::format("v{}", v.a), v.b ? std::format("v{}", v.b) : std::string("your copy"), 3, 2000);
	Rtext_editor_set_markdown(viewer_, R_FALSE);
	Rtext_editor_set_text(viewer_, diff.empty() ? "No difference." : diff.c_str());
	// the lines added and removed tinted (Cupertino green / red, faint)
	std::vector<uint32_t> colors;
	size_t at = 0;
	while (at <= diff.size() && !diff.empty()) {
		const size_t nl = diff.find('\n', at);
		const std::string_view line = std::string_view(diff).substr(at, (nl == std::string::npos ? diff.size() : nl) - at);
		uint32_t c = 0;
		if (line.starts_with("+") && !line.starts_with("+++")) c = 0x34C75933;
		else if (line.starts_with("-") && !line.starts_with("---")) c = 0xFF3B3033;
		else if (line.starts_with("@@")) c = 0x0A84FF22;
		colors.push_back(c);
		if (nl == std::string::npos) break;
		at = nl + 1;
	}
	Rtext_editor_set_line_backgrounds(viewer_, colors.data(), static_cast<int>(colors.size()));
}

void PlanReview::annotate() {
	Plan* p = plan();
	if (!p) return;
	const std::string t = text();
	const auto sections = parse_sections(t);
	const auto evidence = link_evidence(sections, build_trail(center_.steps(*p), p->cwd), p->cwd);
	const int lines = std::max(1, Rtext_editor_get_line_count(editor_));
	std::vector<std::string> texts(static_cast<size_t>(lines));
	std::vector<uint32_t> colors(static_cast<size_t>(lines), 0);
	bool any = false;
	for (size_t i = 0; i < sections.size(); ++i) {
		const Section& s = sections[i];
		if (s.line_begin >= lines || s.heading.empty()) continue;
		size_t open = 0;
		for (const Thread& th : p->threads)
			if (!th.resolved && !th.section.empty() && find_section(sections, th.section) == static_cast<int>(i)) ++open;
		std::string a;
		if (open) a = std::format("\xE2\x97\x8F{}", open);
		else if (i < evidence.size() && !evidence[i].found() && s.level > 1) a = "?";
		if (a.empty()) continue;
		texts[static_cast<size_t>(s.line_begin)] = a;
		colors[static_cast<size_t>(s.line_begin)] = open ? 0x0A84FF : 0xFF9F0A;
		any = true;
	}
	if (!any) {
		Rtext_editor_set_line_annotations(editor_, nullptr, nullptr, 0, 0);
		return;
	}
	std::vector<const char*> ptrs;
	for (const std::string& s : texts) ptrs.push_back(s.c_str());
	Rtext_editor_set_line_annotations(editor_, ptrs.data(), colors.data(), lines, 3);
}

void PlanReview::render_side() {
	Plan* p = plan();
	if (!p || side_ == R_INVALID_ID) return;
	row_hits_.clear();
	Rwidget_clear_children(side_);
	set_class(tab_trail_, "active", !threads_mode_);
	set_class(tab_threads_, "active", threads_mode_);
	if (threads_mode_) render_threads(*p);
	else render_trail(*p);
}

void PlanReview::render_trail(Plan& p) {
	trail_ = build_trail(center_.steps(p), p.cwd);
	const auto sections = parse_sections(text());
	const auto evidence = link_evidence(sections, trail_, p.cwd);
	if (trail_.empty()) {
		add_xml(side_, "<Label Class=\"dim\" FontSize=\"12\" Wrap=\"true\">The planner's session is not open: its trail shows when it is (AI SESSIONS, or Ask the Planner, which resumes it).</Label>");
	}
	add_xml(side_, "<Label Class=\"caption\">EVIDENCE BY SECTION</Label>");
	add_xml(side_, "<Label Class=\"dim\" FontSize=\"11\" Wrap=\"true\">Files a section names that the planner actually read, searches it made. No evidence: a good place to grill.</Label>");
	for (size_t i = 0; i < sections.size() && i < evidence.size(); ++i) {
		const Section& s = sections[i];
		const Evidence& e = evidence[i];
		if ((s.heading.empty() || s.level == 1) && e.files.empty() && e.unread.empty() && e.searches.empty()) continue; // the title, the intro
		std::string xml = "<Border Class=\"card\" Padding=\"10,6,10,8\"><VBox Spacing=\"3\"><HBox Spacing=\"6\">";
		xml += std::format("<Button Name=\"sec\" Style=\"Flat\" Tooltip=\"Show this section\">{}</Button><Spacer Slot.Fill=\"1\"/>", esc(shorten(s.name(), 46)));
		if (e.found()) xml += chip("chip-emerald", std::format("{} evidence", e.files.size() + e.searches.size()), "Files it read / searches it made that this section names");
		else xml += chip("chip-amber", "no evidence found", "Nothing the planner read is named here: ask how it knows");
		xml += "</HBox>";
		for (size_t f = 0; f < e.files.size() && f < 6; ++f)
			xml += std::format("<Button Name=\"f{}\" Style=\"Flat\" FontSize=\"11.5\" Slot.HAlign=\"Left\" Tooltip=\"Open {}\">\xE2\x9C\x93 read {}</Button>", f, esc(e.files[f]),
				esc(shorten(relative(e.files[f], p.cwd), 54)));
		for (size_t k = 0; k < e.searches.size() && k < 3; ++k)
			xml += std::format("<Label Class=\"dim\" FontSize=\"11\">\xE2\x9C\x93 searched \"{}\"</Label>", esc(shorten(e.searches[k], 50)));
		if (!e.unread.empty()) {
			std::string names;
			for (size_t k = 0; k < e.unread.size() && k < 4; ++k) names += (k ? ", " : "") + e.unread[k];
			xml += std::format("<Label Class=\"t-amber\" FontSize=\"11\" Wrap=\"true\">named, never read: {}</Label>", esc(names));
		}
		xml += "</VBox></Border>";
		const Rid card = add_xml(side_, xml);
		if (card == R_INVALID_ID) continue;
		const std::string heading = s.heading;
		if (const Rid b = Rwidget_find(card, "sec"); b != R_INVALID_ID) on_click(b, [this, heading] { select_section(heading); }, false);
		for (size_t f = 0; f < e.files.size() && f < 6; ++f) {
			const std::string path = e.files[f];
			if (const Rid b = Rwidget_find(card, std::format("f{}", f).c_str()); b != R_INVALID_ID) on_click(b, [this, path] {
				close();
				center_.open_file(path);
			}, false);
		}
	}
	add_xml(side_, "<Label Class=\"caption\" Slot.Padding=\"0,8,0,0\">HOW IT WAS MADE</Label>");
	if (trail_.empty()) return;
	size_t shown = 0;
	for (size_t i = 0; i < trail_.size() && shown < 250; ++i, ++shown) {
		const TrailItem& it = trail_[i];
		const char* tone = it.kind == TrailItem::Kind::Read ? "chip-cyan"
			: it.kind == TrailItem::Kind::Search ? "chip-violet"
			: it.kind == TrailItem::Kind::Question || it.kind == TrailItem::Kind::User ? "chip-amber"
			: it.kind == TrailItem::Kind::Review || it.kind == TrailItem::Kind::Plan ? "chip-emerald"
			: it.kind == TrailItem::Kind::Command ? "chip-red" : "chip-cyan";
		std::string xml = "<VBox Spacing=\"1\"><HBox Spacing=\"6\">";
		xml += chip(tone, trail_kind_word(it.kind));
		xml += std::format("<Button Name=\"go\" Style=\"Flat\" FontSize=\"11.5\" Tooltip=\"{}\">{}</Button><Spacer Slot.Fill=\"1\"/>",
			it.path.empty() ? std::string("Show it in the chat") : esc("Open " + it.path), esc(shorten(it.title, 60)));
		xml += "</HBox>";
		if (!it.detail.empty()) xml += std::format("<Label Class=\"dim\" FontSize=\"10.5\" Wrap=\"true\" Slot.Padding=\"8,0,0,2\">{}</Label>", esc(shorten(it.detail, 180)));
		xml += "</VBox>";
		const Rid row = add_xml(side_, xml);
		if (row == R_INVALID_ID) continue;
		if (const Rid b = Rwidget_find(row, "go"); b != R_INVALID_ID) on_click(b, [this, i] {
			Plan* pl = plan();
			if (pl && i < trail_.size()) center_.reveal(*pl, trail_[i]);
		}, false);
	}
}

void PlanReview::render_threads(Plan& p) {
	if (p.threads.empty()) {
		add_xml(side_, "<Label Class=\"dim\" FontSize=\"12\" Wrap=\"true\">No threads yet. Select text (or put the caret in a section) and Ask the Planner\xE2\x80\xA6, or Grill This Plan: each point it raises lands on its section.</Label>");
		return;
	}
	// open ones first, newest first
	std::vector<size_t> order;
	for (size_t i = p.threads.size(); i-- > 0;)
		if (!p.threads[i].resolved) order.push_back(i);
	for (size_t i = p.threads.size(); i-- > 0;)
		if (p.threads[i].resolved) order.push_back(i);
	for (size_t i : order) {
		const Thread& t = p.threads[i];
		std::string xml = std::format("<Border Class=\"card\" Padding=\"10,8\"><VBox Spacing=\"4\">");
		xml += "<HBox Spacing=\"6\">";
		const std::string kind = t.kind == "grill" ? "Grill" : t.kind == "edits" ? "Your edits" : grill_kind_label(t.kind);
		xml += chip(kind_tone(t.kind), kind);
		xml += std::format("<Button Name=\"sec\" Style=\"Flat\" FontSize=\"11.5\">{}</Button><Spacer Slot.Fill=\"1\"/>",
			esc(t.section.empty() ? std::string("The whole plan") : shorten(t.section, 40)));
		if (t.resolved) xml += chip("chip-emerald", "resolved");
		xml += std::format("<Label Class=\"dim\" FontSize=\"10\" Slot.VAlign=\"Center\">v{}</Label>", t.version);
		xml += "</HBox>";
		if (!t.quote.empty() && t.kind != "edits") xml += std::format("<Label Class=\"dim\" FontSize=\"11\" Wrap=\"true\">\xE2\x80\x9C{}\xE2\x80\x9D</Label>", esc(shorten(t.quote, 220)));
		if (!t.quote.empty() && t.kind == "edits") xml += std::format("<Label Class=\"dim\" FontSize=\"10.5\" Wrap=\"true\">{}</Label>", esc(shorten(t.quote, 400)));
		for (size_t m = 0; m < t.messages.size(); ++m) {
			const Message& msg = t.messages[m];
			const bool you = msg.who == "you";
			xml += std::format("<Label Name=\"m{}\" FontSize=\"12\" Wrap=\"true\" Class=\"{}\">{}{}</Label>", m, you ? "muted" : "",
				you ? "You: " : "Planner: ", esc(shorten(msg.text, t.resolved ? 300 : 1800)));
		}
		if (t.waiting) xml += "<Label Class=\"t-amber\" FontSize=\"11\">Waiting for the planner\xE2\x80\xA6</Label>";
		const bool answered = !t.messages.empty() && t.messages.back().who == "planner";
		if (!t.waiting && t.kind != "grill") {
			xml += "<HBox Spacing=\"6\">";
			xml += std::format("<Button Name=\"resolve\" Style=\"Flat\" FontSize=\"11.5\">{}</Button>", t.resolved ? "Reopen" : "Resolve");
			if (t.kind != "edits") xml += "<Button Name=\"again\" Style=\"Flat\" FontSize=\"11.5\">Ask Again\xE2\x80\xA6</Button>";
			if (answered && t.kind != "edits" && !t.resolved)
				xml += "<Button Name=\"apply\" Style=\"Flat\" FontSize=\"11.5\" Tooltip=\"The planner rewrites that part of the plan: a new version\">Apply to Plan</Button>";
			xml += "</HBox>";
		}
		xml += "</VBox></Border>";
		const Rid card = add_xml(side_, xml);
		if (card == R_INVALID_ID) continue;
		for (size_t m = 0; m < t.messages.size(); ++m)
			if (t.messages[m].who != "you")
				if (const Rid l = Rwidget_find(card, std::format("m{}", m).c_str()); l != R_INVALID_ID) Rlabel_set_markdown(l, R_TRUE);
		const std::string id = t.id, section = t.section;
		if (const Rid b = Rwidget_find(card, "sec"); b != R_INVALID_ID) on_click(b, [this, section] { select_section(section); }, false);
		if (const Rid b = Rwidget_find(card, "resolve"); b != R_INVALID_ID) on_click(b, [this, id] {
			if (Plan* pl = plan()) center_.resolve(*pl, id);
		}, false);
		if (const Rid b = Rwidget_find(card, "again"); b != R_INVALID_ID) on_click(b, [this, id] { begin_ask(id); }, false);
		if (const Rid b = Rwidget_find(card, "apply"); b != R_INVALID_ID) on_click(b, [this, id] {
			if (Plan* pl = plan()) center_.apply(*pl, id);
		}, false);
	}
}

void PlanReview::select_section(const std::string& name) {
	const auto sections = parse_sections(text());
	const int at = find_section(sections, name);
	if (at < 0) return;
	if (view_ != 0) {
		view_ = 0;
		syncing_ = true;
		Rcombo_box_set_selected(views_, 0);
		syncing_ = false;
		show_view(0);
	}
	const Section& s = sections[static_cast<size_t>(at)];
	Rtext_editor_scroll_to_line(editor_, s.line_begin);
	Rtext_editor_set_cursor(editor_, s.line_begin, 0);
	Rwidget_focus(editor_);
}

void PlanReview::begin_ask(const std::string& thread_id) {
	Plan* p = plan();
	if (!p) return;
	ask_thread_ = thread_id;
	ask_quote_.clear();
	ask_section_.clear();
	if (const Thread* t = thread_id.empty() ? nullptr : p->thread(thread_id)) {
		ask_section_ = t->section;
		set_text(ask_about_, std::format("Follow-up on {}", t->section.empty() ? std::string("the whole plan") : "\xE2\x80\x9C" + t->section + "\xE2\x80\x9D"));
	} else {
		const auto sections = parse_sections(text());
		int fl = 0, fc = 0, tl = 0, tc = 0;
		const bool sel = Rtext_editor_get_selection(editor_, &fl, &fc, &tl, &tc) && (fl != tl || fc != tc);
		int line = 0, col = 0;
		Rtext_editor_get_cursor(editor_, &line, &col);
		if (sel) {
			const char* s = Rtext_editor_get_selected_text(editor_);
			ask_quote_ = s ? s : "";
			line = std::min(fl, tl);
		}
		const int at = section_at_line(sections, line);
		if (at >= 0) ask_section_ = sections[static_cast<size_t>(at)].heading;
		std::string about = "Ask the planner about " + (ask_section_.empty() ? std::string("the plan") : "\xE2\x80\x9C" + ask_section_ + "\xE2\x80\x9D");
		if (!ask_quote_.empty()) about += ": \xE2\x80\x9C" + shorten(ask_quote_, 120) + "\xE2\x80\x9D";
		if (center_.pending_approval(*p)) about += "  \xC2\xB7  its plan waits for approval: the question goes back as feedback (it keeps planning)";
		set_text(ask_about_, about);
	}
	set_visible(askbox_, true);
	Rtext_input_set_text(ask_input_, "");
	Rwidget_focus(ask_input_);
}

void PlanReview::send_ask() {
	Plan* p = plan();
	const char* raw = ask_input_ != R_INVALID_ID ? Rtext_input_get_text(ask_input_) : nullptr;
	const std::string q = raw ? raw : "";
	if (!p || q.empty()) return;
	threads_mode_ = true;
	center_.ask(*p, ask_section_, ask_quote_, q, ask_thread_);
	end_ask();
}

void PlanReview::end_ask() {
	if (askbox_ != R_INVALID_ID) set_visible(askbox_, false);
	ask_thread_.clear();
}

void PlanReview::on_text_changed(Rid, void* user_data) {
	auto* self = static_cast<PlanReview*>(user_data);
	if (self->syncing_) return;
	self->render_header();
}

int PlanReview::on_editor_event(Rid, const REvent* event, void* user_data) {
	auto* self = static_cast<PlanReview*>(user_data);
	if (event->type != R_EVENT_KEY_DOWN) return R_FALSE;
#ifdef __APPLE__
	constexpr Ruint kMod = R_MOD_SUPER;
#else
	constexpr Ruint kMod = R_MOD_CTRL;
#endif
	if (event->key == R_KEY_S && (event->modifiers & (kMod | R_MOD_SHIFT | R_MOD_ALT)) == kMod) {
		self->save(false);
		self->annotate();
		return R_TRUE;
	}
	return R_FALSE;
}

void PlanReview::on_click(Rid button, std::function<void()> fn, bool fixed) {
	auto& hits = fixed ? hits_ : row_hits_;
	hits.push_back(std::make_unique<Hit>(Hit{ this, std::move(fn) }));
	Rbutton_set_clicked_callback(button, &PlanReview::on_hit, hits.back().get());
}

void PlanReview::on_hit(Rid, void* user_data) {
	auto* hit = static_cast<Hit*>(user_data);
	auto fn = hit->fn;
	post_ui([fn, alive = std::weak_ptr<bool>(hit->self->alive_)] {
		if (const auto a = alive.lock(); a && *a) fn();
	});
}

void PlanReview::test(const std::string& what) {
	Plan* p = plan();
	if (!p) return;
	auto number = [&](size_t prefix) -> size_t { return static_cast<size_t>(std::max(1L, std::strtol(what.c_str() + prefix, nullptr, 10)) - 1); };
	// the n-th thread as the side lists it (1-based, the order of creation)
	auto thread_id = [&](size_t n) { return n < p->threads.size() ? p->threads[n].id : std::string(); };
	if (what == "grill") {
		threads_mode_ = true;
		center_.grill(*p);
	} else if (what.starts_with("select:")) {
		select_section(what.substr(7));
	} else if (what.starts_with("quote:")) {
		// quote:<text>: that text selected (the first match)
		const std::string want = what.substr(6), t = text();
		const size_t at = t.find(want);
		if (at != std::string::npos) {
			int line = 0, col = 0;
			for (size_t i = 0; i < at; ++i) {
				if (t[i] == '\n') {
					++line;
					col = 0;
				} else {
					++col;
				}
			}
			Rtext_editor_select(editor_, line, col, line, col + static_cast<int>(want.size()));
		}
	} else if (what.starts_with("ask:")) {
		begin_ask({});
		Rtext_input_set_text(ask_input_, what.substr(4).c_str());
		send_ask();
	} else if (what == "askbox") {
		begin_ask({});
	} else if (what.starts_with("again:")) {
		const size_t colon = what.find(':', 6);
		begin_ask(thread_id(number(6)));
		if (colon != std::string::npos) {
			Rtext_input_set_text(ask_input_, what.substr(colon + 1).c_str());
			send_ask();
		}
	} else if (what.starts_with("edit:")) {
		std::string t = text();
		if (!t.empty() && !t.ends_with('\n')) t += '\n';
		std::string add = what.substr(5);
		for (char& c : add)
			if (c == '~') c = '\n';
		t += add + "\n";
		Rtext_editor_set_text(editor_, t.c_str());
		render_header();
	} else if (what.starts_with("replace:")) {
		const std::string arg = what.substr(8);
		const size_t arrow = arg.find("=>");
		std::string t = text();
		if (arrow != std::string::npos) {
			const size_t at = t.find(arg.substr(0, arrow));
			if (at != std::string::npos) t.replace(at, arrow, arg.substr(arrow + 2));
			Rtext_editor_set_text(editor_, t.c_str());
			render_header();
		}
	} else if (what == "save") {
		save(false);
	} else if (what == "close") {
		close();
	} else if (what == "approve") {
		if (center_.approve(*p, text())) loaded_ = text();
	} else if (what.starts_with("resolve:")) {
		center_.resolve(*p, thread_id(number(8)));
	} else if (what.starts_with("apply:")) {
		center_.apply(*p, thread_id(number(6)));
	} else if (what.starts_with("view:")) {
		const int n = std::atoi(what.c_str() + 5);
		syncing_ = true;
		Rcombo_box_set_selected(views_, n);
		syncing_ = false;
		show_view(n);
	} else if (what == "side:trail" || what == "side:threads") {
		threads_mode_ = what == "side:threads";
		render_side();
	} else if (what == "notify:on" || what == "notify:off") {
		center_.set_notify(*p, what == "notify:on");
	} else if (what == "text") {
		std::fprintf(stderr, "[plan] text<<\n%s>>\n", text().c_str());
	}
	if (is_open()) refresh();
}

} // namespace ed::plan
