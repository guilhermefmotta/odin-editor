#include "session/diagnose_sheet.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "editor/document_manager.hpp"
#include "session/agent_protocol.hpp"
#include "session/chat_view.hpp"

#include <ctime>
#include <format>

namespace ed::session {

DiagnoseSheet::DiagnoseSheet(EditorApp& app) : app_(app) {}

DiagnoseSheet::~DiagnoseSheet() = default;

bool DiagnoseSheet::is_open() const { return modal_ && modal_->visible(); }

void DiagnoseSheet::close() {
	if (modal_) modal_->close();
}

bool DiagnoseSheet::build() {
	if (modal_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Diagnose Session", "bug", "diagnose.content");
	modal_->set_size_policy("diagnose", 0.62f, 0.78f);
	static const char kXml[] = R"xml(<VBox Spacing="0">
	<VBox Name="diagnose.body" Slot.Fill="1"/>
	<Separator/>
	<HBox Spacing="8" Slot.Padding="16,10,16,12">
		<Label Class="dim" Slot.VAlign="Center" Slot.Fill="1" Wrap="true">Scrubbed: no home folder, e-mail or token. Attach the saved file to a bug report.</Label>
		<Button Name="diagnose.copy" Tooltip="Copy this report">Copy</Button>
		<Button Name="diagnose.save" Tooltip="Write it to a file under the logs folder (it opens in the editor)">Save for Support</Button>
		<Button Name="diagnose.close" Style="Primary">Done</Button>
	</HBox>
</VBox>)xml";
	const Rid box = Rwidget_create_from_xml(kXml, sizeof(kXml) - 1);
	if (box == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), box);
	Rslot_set_fill(box, 1.0f);
	conv_ = std::make_unique<Conversation>();
	view_ = std::make_unique<ChatView>(Rfont_get_default(), app_.code_font(), app_.config().font_size);
	view_->set_conversation(conv_.get());
	view_->fold_steps = false;
	view_->document = true;
	const Rid body = find_widget(box, "diagnose.body");
	Rwidget_add_child(body, view_->widget());
	Rslot_set_fill(view_->widget(), 1.0f);
	copy_ = find_widget(box, "diagnose.copy");
	save_ = find_widget(box, "diagnose.save");
	close_ = find_widget(box, "diagnose.close");
	for (Rid b : { copy_, save_, close_ })
		if (b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &DiagnoseSheet::on_button, this);
	return true;
}

void DiagnoseSheet::on_button(Rid button, void* user_data) {
	auto* self = static_cast<DiagnoseSheet*>(user_data);
	if (button == self->copy_) {
		Rclipboard_set_text(self->markdown_.c_str());
		self->app_.status("The session's diagnosis is on the clipboard (scrubbed).");
	} else if (button == self->save_) {
		post_ui([self] {
			const std::string path = self->save();
			if (path.empty()) return self->app_.status("Cannot write the diagnosis file.");
			self->app_.status("Saved for support: {}", path);
			self->app_.docs().open(fs::path(path));
			self->close();
		});
	} else if (button == self->close_) {
		self->close();
	}
}

std::string DiagnoseSheet::save() {
	const fs::path dir = files::config_dir() / "logs" / "support";
	std::error_code ec;
	fs::create_directories(dir, ec);
	const std::time_t t = std::time(nullptr);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &t);
#else
	localtime_r(&t, &tm);
#endif
	const fs::path file = dir / std::format("{}-{:04}{:02}{:02}-{:02}{:02}{:02}.md", stem_.empty() ? std::string("diagnose") : stem_, tm.tm_year + 1900,
		tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
	if (!files::write(file, markdown_)) return {};
	return files::generic(file);
}

void DiagnoseSheet::show(const std::string& title, const std::string& markdown, const std::string& file_stem) {
	if (!build()) return;
	markdown_ = markdown;
	stem_ = file_stem;
	modal_->set_title(title);
	conv_->clear();
	Json content = Json::array();
	content.push(Json::object({ { "type", "text" }, { "text", markdown } }));
	conv_->apply(Json::object({ { "type", "assistant" },
		{ "message", Json::object({ { "id", "diagnose" }, { "role", "assistant" }, { "content", std::move(content) } }) } }));
	conv_->settle();
	for (size_t i = 0; i < conv_->size(); ++i) conv_->block(i).revision = ++revision_;
	view_->refresh();
	if (!modal_->visible()) {
		view_->scroll_to_top();
		modal_->open();
	}
}

} // namespace ed::session
