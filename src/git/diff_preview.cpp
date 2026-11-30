#include "git/diff_preview.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/raven.hpp"
#include "git/diff_model.hpp"
#include "git/diff_view.hpp"
#include "workspace/file_kind_ui.hpp"

#include <filesystem>
#include <format>

namespace ed {

DiffPreview::DiffPreview(EditorApp& app) : app_(app) {
	static const char kXml[] = R"X(<VBox Spacing="0">
	<HBox Spacing="6" Slot.Padding="10,6,8,6">
		<Label Name="dp.title" Class="name" Slot.VAlign="Center" Wrap="false">No file</Label>
		<Label Name="dp.folder" Class="dim" Slot.VAlign="Center" Slot.Fill="1" Wrap="false"/>
		<Label Name="dp.added" Class="t-emerald" FontSize="11.5" Slot.VAlign="Center"/>
		<Label Name="dp.removed" Class="t-red" FontSize="11.5" Slot.VAlign="Center"/>
		<Button Name="dp.open" Style="Flat" Tooltip="Open the full diff (double click)" Visibility="Collapsed">Open Diff</Button>
	</HBox>
	<Separator/>
	<VBox Name="dp.body" Slot.Fill="1"/>
</VBox>)X";
	root_ = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
	title_ = find_widget(root_, "dp.title");
	folder_ = find_widget(root_, "dp.folder");
	added_ = find_widget(root_, "dp.added");
	removed_ = find_widget(root_, "dp.removed");
	open_ = find_widget(root_, "dp.open");
	const Rid font = app_.code_font() != R_INVALID_ID ? app_.code_font() : Rfont_get_monospace();
	pane_ = std::make_unique<LinePane>(font, std::max(10.0f, app_.config().font_size - 1.0f));
	Rwidget_add_child(find_widget(root_, "dp.body"), pane_->widget());
	Rslot_set_fill(pane_->widget(), 1.0f);
	pane_->on_activate = [this](int) {
		if (on_open && !path_.empty()) on_open();
	};
	Rbutton_set_clicked_callback(open_, [](Rid, void* u) {
		auto* self = static_cast<DiffPreview*>(u);
		if (self->on_open && !self->path_.empty()) self->on_open();
	}, this);
	message("Select a file to see its changes");
}

void DiffPreview::show(std::string_view text, const std::string& path, const std::string& note) {
	if (path == path_ && text == text_ && note == note_) return; // the same: the scroll stays
	path_ = path;
	text_ = std::string(text);
	note_ = note;
	const diffmodel::Diff diff = diffmodel::parse(text);
	std::vector<LinePane::Row> rows = diff_rows(diff, path, *pane_);
	int added = 0, removed = 0;
	for (const LinePane::Row& r : rows) {
		if (r.tint == LinePane::Tint::Added) ++added;
		else if (r.tint == LinePane::Tint::Removed) ++removed;
	}
	// the git header lines say what the caption says already
	std::erase_if(rows, [](const LinePane::Row& r) { return r.tint == LinePane::Tint::Header; });
	if (rows.empty()) {
		LinePane::Row row;
		row.text = text.empty() ? std::string("No changes.") : std::string("Binary file, or no line changed.");
		row.tint = LinePane::Tint::Muted;
		rows.push_back(std::move(row));
	}
	pane_->set_rows(std::move(rows), false);
	const std::filesystem::path p(path);
	set_text(title_, p.filename().string());
	std::string folder = p.has_parent_path() ? p.parent_path().generic_string() : std::string();
	if (!note.empty()) folder += (folder.empty() ? "" : "  \xC2\xB7  ") + note;
	set_text(folder_, folder);
	set_text(added_, added ? std::format("+{}", added) : std::string());
	set_text(removed_, removed ? std::format("\xE2\x88\x92{}", removed) : std::string());
	set_visible(open_, static_cast<bool>(on_open));
}

void DiffPreview::message(const std::string& text) {
	path_.clear();
	text_.clear();
	note_.clear();
	LinePane::Row row;
	row.text = text;
	row.tint = LinePane::Tint::Muted;
	pane_->set_rows({ std::move(row) }, false);
	set_text(title_, "");
	set_text(folder_, "");
	set_text(added_, "");
	set_text(removed_, "");
	set_visible(open_, false);
}

} // namespace ed
