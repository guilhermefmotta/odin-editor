#include "core/crash.hpp"
#include "core/ui_kit.hpp"

#include "core/draggable.hpp"
#include "core/assets.hpp"
#include "core/files.hpp"

#include <algorithm>
#include <format>

namespace ed {

namespace {

std::string xml_escape(std::string_view text) {
	std::string out;
	out.reserve(text.size());
	for (char c : text) {
		switch (c) {
		case '&': out += "&amp;"; break;
		case '<': out += "&lt;"; break;
		case '>': out += "&gt;"; break;
		case '"': out += "&quot;"; break;
		default: out += c;
		}
	}
	return out;
}

void close_cancel(Rid sender, const char*, void*) { Rdialog_close(sender, 0); }

} // namespace

std::optional<std::string> prompt_text(Rid window, std::string_view title, std::string_view label, std::string_view initial) {
	// actions of their own: a prompt opened from inside another one (or another
	// module's dialog) never takes over the buttons of the first
	static int depth = 0;
	const int level = ++depth;
	const std::string ok = std::format("prompt.ok.{}", level), cancel = std::format("prompt.cancel.{}", level);
	const std::string xml = std::format(
		R"(<Border Class="overlay" Padding="16" MinWidth="420">
			<VBox Spacing="10">
				<Label TextSize="15">{}</Label>
				<Label Class="muted">{}</Label>
				<TextInput Name="dialog.input" Text="{}" OnCommitted="{}"/>
				<HBox Spacing="8">
					<Spacer Slot.Fill="1"/>
					<Button OnClicked="{}">Cancel</Button>
					<Button Style="Primary" OnClicked="{}">OK</Button>
				</HBox>
			</VBox>
		</Border>)",
		xml_escape(title), xml_escape(label), xml_escape(initial), ok, cancel, ok);
	const Rid content = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (content == R_INVALID_ID) {
		--depth;
		return std::nullopt;
	}
	const Rid input = Rwidget_find(content, "dialog.input");
	Rwidget_focus(input);
	Rtext_input_select_all(input);
	std::string value;
	// the field is read in the OK action, before the dialog deletes its content
	struct Capture {
		Rid input;
		std::string* value;
	} capture{ input, &value };
	Raction_bind(ok.c_str(), [](Rid sender, const char*, void* user) {
		auto* c = static_cast<Capture*>(user);
		const char* text = Rtext_input_get_text(c->input);
		*c->value = text ? text : "";
		Rdialog_close(sender, 1);
	}, &capture);
	Raction_bind(cancel.c_str(), close_cancel, nullptr);
	const Draggable drag(Draggable::Kind::Dialog, content, { content }); // by its frame and title
	const crash::UiWait ui_wait; // a native modal: no hang report while it is open
	const int result = Rdialog_run(window, content);
	Raction_unbind(ok.c_str());
	Raction_unbind(cancel.c_str());
	--depth;
	if (result != 1) return std::nullopt;
	return value;
}

bool confirm(Rid window, std::string_view title, std::string_view text) {
	const std::string t(title), m(text);
	const crash::UiWait ui_wait; // a native modal: no hang report while it is open
	return Rmessage_box(window, t.c_str(), m.c_str(), R_MESSAGE_OK_CANCEL) == R_MESSAGE_RESULT_OK;
}

void Icons::load(const fs::path& folder) {
	for (const fs::path& path : assets::list(folder, ".svg")) {
		std::string svg;
		if (!assets::read(path, svg)) continue;
		// rendered at 2x for sharp edges on high-density screens
		const Rid texture = Rtexture_create_from_svg(svg.data(), svg.size(), 2.0f);
		if (texture != R_INVALID_ID) textures_[path.stem().string()] = texture;
	}
}

Rid Icons::get(std::string_view name) const {
	const auto it = textures_.find(std::string(name));
	return it == textures_.end() ? R_INVALID_ID : it->second;
}

Rid Icons::for_file(std::string_view name) const {
	static constexpr std::string_view code_ext[] = { ".c", ".h", ".cpp", ".hpp", ".cc", ".odin", ".zig", ".rs", ".go", ".py",
		".js", ".ts", ".java", ".cs", ".glsl", ".frag", ".vert", ".lua", ".sh", ".bat" };
	static constexpr std::string_view data_ext[] = { ".json", ".toml", ".xml", ".yml", ".yaml", ".html", ".css" };
	const size_t dot = name.rfind('.');
	const std::string_view ext = dot == std::string_view::npos ? std::string_view() : name.substr(dot);
	if (std::find(std::begin(code_ext), std::end(code_ext), ext) != std::end(code_ext)) return get("code");
	if (std::find(std::begin(data_ext), std::end(data_ext), ext) != std::end(data_ext)) return get("braces");
	return get("file");
}

} // namespace ed
