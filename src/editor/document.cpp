#include "editor/document.hpp"

#include "core/files.hpp"
#include "editor/language_files.hpp"
#include "remote/target.hpp"

#include <cstring>

namespace ed {

Document::Document(int pane, int untitled_number)
	: editor_(Rtext_editor_create(nullptr)), pane_(pane), untitled_number_(untitled_number) {
	// the code is the canvas itself (macOS editors): no frame, no focus ring around it
	Rwidget_set_metric(editor_, R_METRIC_BORDER_WIDTH, 0.0f);
	Rwidget_set_metric(editor_, R_METRIC_CORNER_RADIUS, 0.0f);
}

void Document::set_path(const fs::path& path) {
	path_ = path;
	remote_ = remote::is_remote_path(path);
	if (!remote_) has_remote_stamp_ = false;
	// a plugin's language by file name ("Dockerfile") first, then the extensions (editor/language_files)
	set_language(path.empty() ? nullptr : langfiles::language_for_path(path));
}

std::string Document::name() const {
	return path_.empty() ? "untitled-" + std::to_string(untitled_number_) : path_.filename().string();
}

std::string Document::title() const { return modified_ ? name() + "  ●" : name(); }

void Document::remember_disk_state() {
	if (remote_) return; // set_remote_stamp, from what the Host answered
	std::error_code error;
	disk_time_ = fs::last_write_time(path_, error);
	disk_size_ = fs::file_size(path_, error);
}

bool Document::changed_on_disk() const {
	if (path_.empty() || remote_) return false;
	std::error_code error;
	const auto time = fs::last_write_time(path_, error);
	if (error) return false;
	const auto size = fs::file_size(path_, error);
	return time != disk_time_ || size != disk_size_;
}

std::string_view Document::text() const {
	const char* text = Rtext_editor_get_text(editor_);
	return text ? std::string_view(text, static_cast<size_t>(Rtext_editor_get_length(editor_))) : std::string_view();
}

int Document::length() const { return Rtext_editor_get_length(editor_); }
int Document::line_count() const { return Rtext_editor_get_line_count(editor_); }

std::string_view Document::line(int index) const {
	const char* text = Rtext_editor_get_line(editor_, index);
	return text ? std::string_view(text) : std::string_view();
}

void Document::set_text(std::string_view text) {
	const std::string copy(text); // Raven wants a terminated string
	Rtext_editor_set_text(editor_, copy.c_str());
}

void Document::insert(std::string_view text) {
	const std::string copy(text);
	Rtext_editor_insert_text(editor_, copy.c_str());
}

void Document::replace(const TextRange& range, std::string_view text) {
	select(range.from, range.to);
	insert(text);
}

TextPos Document::cursor() const {
	TextPos pos;
	Rtext_editor_get_cursor(editor_, &pos.line, &pos.column);
	return pos;
}

void Document::set_cursor(TextPos pos) { Rtext_editor_set_cursor(editor_, pos.line, pos.column); }

void Document::select(TextPos from, TextPos to) { Rtext_editor_select(editor_, from.line, from.column, to.line, to.column); }

bool Document::selection(TextRange& range) const {
	return Rtext_editor_get_selection(editor_, &range.from.line, &range.from.column, &range.to.line, &range.to.column) != 0;
}

std::string Document::selected_text() const {
	const char* text = Rtext_editor_get_selected_text(editor_);
	return text ? text : "";
}

void Document::scroll_to_line(int line) { Rtext_editor_scroll_to_line(editor_, line); }
void Document::focus() { Rwidget_focus(editor_); }

std::string Document::language() const {
	const char* language = Rtext_editor_get_language(editor_);
	return language ? language : "";
}

void Document::set_language(const char* name) { Rtext_editor_set_language(editor_, name); }

void Document::set_markers(std::string_view owner, std::vector<Marker> markers) {
	auto it = markers_.begin();
	while (it != markers_.end() && it->first != owner) ++it;
	if (it == markers_.end()) {
		if (markers.empty()) return;
		markers_.emplace_back(std::string(owner), std::move(markers));
	} else {
		it->second = std::move(markers);
	}
	Rtext_editor_clear_markers(editor_);
	for (const auto& [name, set] : markers_) {
		for (const Marker& m : set) Rtext_editor_add_marker(editor_, m.line, m.from_column, m.to_column, m.kind, m.message.c_str());
	}
}

} // namespace ed
