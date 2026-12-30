#include "plugins/plugin_consent.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"

#include <cstdio>
#include <utility>

namespace ed::plugins {

struct ConsentSheet::Sheet {
	ConsentRequest request;
	std::function<void(bool)> done;
	std::unique_ptr<ModalPanel> modal;
	std::unique_ptr<RichList> list;
	Rid root = R_INVALID_ID, allow = R_INVALID_ID, deny = R_INVALID_ID;
};

ConsentSheet::ConsentSheet(EditorApp& app) : app_(app) {}
ConsentSheet::~ConsentSheet() { *alive_ = false; }

void ConsentSheet::ask(ConsentRequest request, std::function<void(bool)> done) {
	queue_.emplace_back(std::move(request), std::move(done));
	if (!current_) show_next();
}

void ConsentSheet::show_next() {
	if (current_ || queue_.empty()) return;
	auto [request, done] = std::move(queue_.front());
	queue_.pop_front();
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	auto sheet = std::make_unique<Sheet>();
	if (overlay != R_INVALID_ID) {
		sheet->modal = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Plugins", "puzzle", "consent.content");
		sheet->root = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "plugin_consent.xml").c_str());
	}
	if (sheet->root == R_INVALID_ID) { // nothing to ask with: the answer is no
		if (done) done(false);
		return;
	}
	Rwidget_add_child(sheet->modal->content(), sheet->root);
	Rslot_set_fill(sheet->root, 1.0f);
	sheet->modal->set_size_policy("plugin-consent", 0.44f, 0.58f);
	sheet->modal->set_badge(request.badge);
	set_text(find_widget(sheet->root, "consent.title"), request.title);
	set_text(find_widget(sheet->root, "consent.subtitle"), request.subtitle);
	const Rid note = find_widget(sheet->root, "consent.note");
	set_text(note, request.note.empty() ? " " : request.note);
	set_visible(note, !request.note.empty());
	sheet->allow = find_widget(sheet->root, "consent.allow");
	sheet->deny = find_widget(sheet->root, "consent.deny");
	Rbutton_set_text(sheet->allow, request.allow.c_str());
	Rbutton_set_text(sheet->deny, request.deny.c_str());

	sheet->list = std::make_unique<RichList>();
	sheet->list->set_grouped(true);
	sheet->list->set_empty_text(" ");
	if (const Rid box = find_widget(sheet->root, "consent.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, sheet->list->widget());
		Rslot_set_fill(sheet->list->widget(), 1.0f);
	}
	Rwidget_set_focusable(sheet->list->widget(), R_FALSE);
	std::vector<RichList::Row> rows;
	for (const ConsentRequest::Section& s : request.sections) {
		if (s.lines.empty()) continue;
		RichList::Row head;
		head.key = "hdr:" + s.header;
		head.header = true;
		head.line1.push_back({ .text = s.header, .tone = RichList::Tone::Dim });
		rows.push_back(std::move(head));
		for (const std::string& line : s.lines) {
			RichList::Row r;
			r.key = "row:" + std::to_string(rows.size());
			r.line1.push_back({ .text = line, .tone = s.warning ? RichList::Tone::Warning : RichList::Tone::Text, .fill = true, .tip = line }); // (a long one is cut)
			rows.push_back(std::move(r));
		}
	}
	sheet->list->set_rows(std::move(rows));
	RichList* list = sheet->list.get();
	list->on_select = [list](int) { list->select(-1); };

	sheet->request = std::move(request);
	sheet->done = std::move(done);
	auto on_button = [](Rid button, void* user_data) {
		auto* self = static_cast<ConsentSheet*>(user_data);
		post_ui([self, button, alive = std::weak_ptr<bool>(self->alive_)] {
			if (const auto a = alive.lock(); !a || !*a) return;
			if (self->current_ && (button == self->current_->allow || button == self->current_->deny)) self->answer(button == self->current_->allow);
		});
	};
	Rbutton_set_clicked_callback(sheet->allow, on_button, this);
	Rbutton_set_clicked_callback(sheet->deny, on_button, this);
	sheet->modal->on_close = [this] { answer(false); }; // Esc, a click outside, the close button
	current_ = std::move(sheet);
	current_->modal->open();
}

void ConsentSheet::answer(bool allowed) {
	if (!current_ || !current_->done) return;
	const auto done = std::exchange(current_->done, nullptr);
	current_->modal->close(); // (its on_close finds nothing left to answer)
	// the sheet goes once its own event is over, then the next one is shown
	post_ui([this, done, allowed, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); !a || !*a) return;
		current_.reset();
		done(allowed);
		show_next();
	});
}

bool ConsentSheet::test(const std::string& what) {
	if (what != "approve" && what != "cancel" && what != "consent") return false;
	if (!current_ || !current_->done) {
		if (what == "cancel") return false; // a plugin's own dialog, maybe
		std::fprintf(stderr, "[plugins] consent: none open\n");
		return true;
	}
	if (what == "consent") {
		const ConsentRequest& r = current_->request;
		std::fprintf(stderr, "[plugins] consent: %s | %s | %s\n", r.title.c_str(), r.subtitle.c_str(), r.badge.c_str());
		for (const ConsentRequest::Section& s : r.sections)
			for (const std::string& line : s.lines) std::fprintf(stderr, "[plugins]   %s: %s\n", s.header.c_str(), line.c_str());
		if (!r.note.empty()) std::fprintf(stderr, "[plugins]   note: %s\n", r.note.c_str());
	} else answer(what == "approve");
	return true;
}

} // namespace ed::plugins
