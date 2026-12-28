// The sheet of a bot's move between engines (bot_sheet.hpp)
#include "team/bot_sheet.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"

#include <algorithm>
#include <cstdio>
#include <format>

namespace ed {

namespace {

std::string esc(std::string_view text) {
	std::string out;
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

std::string upper(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
	return s;
}

int fitted_lines(const std::string& text, int wanted) {
	if (wanted > 0) return wanted;
	const int n = 1 + static_cast<int>(std::count(text.begin(), text.end(), '\n'));
	return std::clamp(n, 3, 16);
}

} // namespace

BotSheet::BotSheet(EditorApp& app, Rid overlay) : app_(app), overlay_(overlay) {}

BotSheet::~BotSheet() { *alive_ = false; }

bool BotSheet::is_open() const { return modal_ && modal_->visible(); }

void BotSheet::close() {
	if (modal_) modal_->close();
}

std::string BotSheet::input() const {
	if (input_ == R_INVALID_ID) return {};
	const char* t = Rtext_editor_get_text(input_);
	return t ? t : "";
}

void BotSheet::show(const std::string& title, std::vector<Section> sections, std::vector<Button> buttons) {
	if (overlay_ == R_INVALID_ID) return;
	if (!modal_) {
		modal_ = std::make_unique<ModalPanel>(overlay_, files::generic(app_.ui_dir()), title, "sparkle", "botsheet.content");
		modal_->set_size_policy("botsheet", 0.58f, 0.62f);
	}
	modal_->set_title(title);
	title_ = title;
	sections_ = std::move(sections);
	buttons_ = std::move(buttons);
	if (root_ != R_INVALID_ID) Rwidget_destroy(root_);
	root_ = R_INVALID_ID;
	input_ = R_INVALID_ID;
	bindings_.clear();
	const float font = static_cast<float>(app_.config().font_size);
	const float line_h = font * 1.45f;
	std::string body;
	std::vector<std::pair<std::string, std::string>> code_slots; // slot name, text (an editor goes in each)
	std::vector<bool> code_input;
	for (size_t i = 0; i < sections_.size(); ++i) {
		const Section& s = sections_[i];
		if (!s.heading.empty()) body += std::format(R"x(<Label Class="section" FontSize="11">{}</Label>)x", esc(upper(s.heading)));
		switch (s.kind) {
		case Section::Kind::Text:
			body += s.warn ? std::format(R"x(<Border Class="chip-amber" Padding="8,6"><Label Class="t-amber" Wrap="true">{}</Label></Border>)x", esc(s.text))
						   : std::format(R"x(<Label Wrap="true">{}</Label>)x", esc(s.text));
			break;
		case Section::Kind::Code:
		case Section::Kind::Input: {
			const std::string slot = std::format("sh.code{}", code_slots.size());
			body += std::format(R"x(<Border Class="plate" Padding="2" Height="{}"><VBox Name="{}" Slot.Fill="1"/></Border>)x",
				static_cast<int>(fitted_lines(s.text, s.lines) * line_h + 8), slot);
			code_slots.emplace_back(slot, s.text);
			code_input.push_back(s.kind == Section::Kind::Input);
			break;
		}
		case Section::Kind::Columns: {
			const int h = static_cast<int>(fitted_lines(s.text.size() > s.right.size() ? s.text : s.right, s.lines) * line_h + 8);
			const std::string a = std::format("sh.code{}", code_slots.size()), b = std::format("sh.code{}", code_slots.size() + 1);
			body += std::format(
				R"x(<HBox Spacing="10"><VBox Spacing="4" Slot.Fill="1"><Label Class="dim" FontSize="12" Wrap="true">{}</Label><Border Class="plate" Padding="2" Height="{}"><VBox Name="{}" Slot.Fill="1"/></Border></VBox>)x"
				R"x(<VBox Spacing="4" Slot.Fill="1"><Label Class="dim" FontSize="12" Wrap="true">{}</Label><Border Class="plate" Padding="2" Height="{}"><VBox Name="{}" Slot.Fill="1"/></Border></VBox></HBox>)x",
				esc(s.left_title), h, a, esc(s.right_title), h, b);
			code_slots.emplace_back(a, s.text);
			code_slots.emplace_back(b, s.right);
			code_input.push_back(false);
			code_input.push_back(false);
			break;
		}
		}
	}
	std::string row;
	for (size_t i = 0; i < buttons_.size(); ++i)
		row += std::format(R"x(<Button Name="sh.b{}"{}>{}</Button>)x", i, buttons_[i].primary ? " Style=\"Primary\"" : "", esc(buttons_[i].label));
	const std::string xml = std::format(
		R"x(<VBox Spacing="10" Slot.Fill="1" Slot.Padding="14,10,14,12"><ScrollBox Slot.Fill="1"><VBox Spacing="8" Slot.Padding="2,2,8,2">{}</VBox></ScrollBox>)x"
		R"x(<HBox Spacing="8"><Label Slot.Fill="1"/>{}</HBox></VBox>)x",
		body, row);
	root_ = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (root_ == R_INVALID_ID) return;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	for (size_t i = 0; i < code_slots.size(); ++i) {
		const Rid slot = Rwidget_find(root_, code_slots[i].first.c_str());
		if (slot == R_INVALID_ID) continue;
		const Rid ed = Rtext_editor_create(nullptr);
		Rtext_editor_set_line_numbers(ed, R_FALSE);
		Rtext_editor_set_word_wrap(ed, R_TRUE);
		if (app_.code_font() != R_INVALID_ID) Rtext_editor_set_font(ed, app_.code_font(), font);
		Rtext_editor_set_text(ed, code_slots[i].second.c_str());
		if (code_input[i]) {
			input_ = ed;
			Rtext_editor_set_placeholder(ed, "Paste a sample: a diff, a ticket, a file to review");
		} else {
			Rtext_editor_set_read_only(ed, R_TRUE);
		}
		Rwidget_add_child(slot, ed);
		Rslot_set_fill(ed, 1.0f);
	}
	for (size_t i = 0; i < buttons_.size(); ++i) {
		const Rid b = Rwidget_find(root_, std::format("sh.b{}", i).c_str());
		if (b == R_INVALID_ID) continue;
		bindings_.push_back(std::make_unique<Binding>(Binding{ this, i }));
		Rbutton_set_clicked_callback(b, &BotSheet::on_click, bindings_.back().get());
	}
	if (!modal_->visible()) modal_->open();
}

void BotSheet::on_click(Rid, void* user_data) {
	const auto* b = static_cast<Binding*>(user_data);
	BotSheet* self = b->self;
	const size_t index = b->index;
	std::weak_ptr<bool> alive = self->alive_;
	post_ui([self, alive, index] {
		const auto a = alive.lock();
		if (!a || !*a || index >= self->buttons_.size()) return;
		const Button button = self->buttons_[index];
		if (!button.keep_open) self->close();
		if (button.action) button.action();
	});
}

bool BotSheet::press(const std::string& label) {
	for (size_t i = 0; i < buttons_.size(); ++i) {
		if (buttons_[i].label != label) continue;
		const Button button = buttons_[i];
		if (!button.keep_open) close();
		if (button.action) button.action();
		return true;
	}
	return false;
}

void BotSheet::dump() const {
	std::fprintf(stderr, "[botsheet] open=%d title=%s\n", is_open() ? 1 : 0, title_.c_str());
	for (const Section& s : sections_) {
		std::string text = s.kind == Section::Kind::Columns ? s.left_title + " || " + s.right_title + "\n" + s.text + "\n||\n" + s.right : s.text;
		if (s.kind == Section::Kind::Input) text = input();
		std::fprintf(stderr, "[botsheet] section heading=%s warn=%d\n%s\n[botsheet] end\n", s.heading.c_str(), s.warn ? 1 : 0, text.c_str());
	}
	for (const Button& b : buttons_) std::fprintf(stderr, "[botsheet] button %s\n", b.label.c_str());
}

} // namespace ed
