#include "app/shortcuts_page.hpp"

#include "app/editor_app.hpp"
#include "core/crash.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "core/keybindings.hpp"
#include "core/raven.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"

#include <algorithm>
#include <cctype>
#include <format>
#include <map>

namespace ed {

ShortcutsPage* ShortcutsPage::active_ = nullptr;

namespace {

std::string lower(std::string_view text) {
	std::string out(text);
	for (char& c : out) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return out;
}

std::string upper(std::string_view text) {
	std::string out(text);
	for (char& c : out) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
	return out;
}

// the flag of a modifier key ("" combos while it is held)
Ruint modifier_of_key(RKey key) {
	switch (key) {
	case R_KEY_LEFT_SHIFT: case R_KEY_RIGHT_SHIFT: return R_MOD_SHIFT;
	case R_KEY_LEFT_CTRL: case R_KEY_RIGHT_CTRL: return R_MOD_CTRL;
	case R_KEY_LEFT_ALT: case R_KEY_RIGHT_ALT: return R_MOD_ALT;
	case R_KEY_LEFT_SUPER: case R_KEY_RIGHT_SUPER: return R_MOD_SUPER;
	default: return 0;
	}
}

} // namespace

ShortcutsPage::ShortcutsPage(EditorApp& app, Rid scope) : app_(app), scope_(scope) {
	if (const Rid holder = find("set.kb.list"); holder != R_INVALID_ID) {
		Rwidget_add_child(holder, list_.widget());
		Rslot_set_fill(list_.widget(), 1.0f);
	}
	list_.set_grouped(true);
	list_.set_empty_text("No command matches.");
	list_.on_click = [this](int index) {
		const auto& rows = list_.rows();
		if (index < 0 || static_cast<size_t>(index) >= rows.size() || rows[static_cast<size_t>(index)].header) return;
		const std::string id = rows[static_cast<size_t>(index)].key;
		const Command* c = app_.commands().find(id);
		start_capture(id, c && !c->bindings.empty() ? 0 : -1);
	};
	list_.on_action = [this](int index, const std::string& action) {
		const auto& rows = list_.rows();
		if (index < 0 || static_cast<size_t>(index) >= rows.size()) return;
		const std::string id = rows[static_cast<size_t>(index)].key;
		if (action == "add") start_capture(id, -1);
		else if (action.starts_with("edit:")) start_capture(id, std::atoi(action.c_str() + 5));
		else if (action == "reset") {
			app_.commands().reset(id);
			save();
			if (const Command* c = app_.commands().find(id)) app_.status("{}: back to its default", c->title);
		}
	};
	bind("set.kb.record", kRecord);
	bind("set.kb.cancel", kCancel);
	bind("set.kb.both", kBoth);
	bind("set.kb.replace", kReplace);
	bind("set.kb.import", kImport);
	bind("set.kb.export", kExport);
	bind("set.kb.open", kOpen);
	bind("set.kb.resetall", kResetAll);
	Rtext_input_set_changed_callback(find("set.kb.search"), [](Rid, const char* text, void* user_data) {
		auto* self = static_cast<ShortcutsPage*>(user_data);
		if (self->setting_text_) return;
		self->filter_ = lower(text ? text : "");
		self->fill();
	}, this);
	// a change from anywhere (keybindings.json saved by hand, an import): the list follows
	app_.commands().on_changed([this, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); a && *a) fill();
	});
}

ShortcutsPage::~ShortcutsPage() {
	*alive_ = false;
	if (active_ == this) active_ = nullptr;
}

Rid ShortcutsPage::find(const char* name) const { return Rwidget_find(scope_, name); }

void ShortcutsPage::bind(const char* name, Button button) {
	const Rid b = find(name);
	if (b == R_INVALID_ID) return;
	bindings_.push_back(std::make_unique<Binding>(Binding{ this, button }));
	Rbutton_set_clicked_callback(b, [](Rid, void* user_data) {
		auto* binding = static_cast<Binding*>(user_data);
		binding->self->clicked(binding->button);
	}, bindings_.back().get());
}

void ShortcutsPage::fill() {
	CommandRegistry& registry = app_.commands();
	struct Entry {
		std::string category;
		const Command* command;
	};
	std::vector<Entry> entries;
	size_t modified = 0, total = 0;
	for (const auto& c : registry.all()) {
		if (c->title.empty()) continue; // the old ids, kept for buttons and muscle memory
		++total;
		if (registry.modified(c->id)) ++modified;
		std::string category = keybindings::category(c->id, c->title);
		if (mode_ == Mode::Record && !record_combo_.empty()) {
			if (std::none_of(c->bindings.begin(), c->bindings.end(), [&](const std::string& b) { return keybindings::same(b, record_combo_); }))
				continue;
		} else if (!filter_.empty()) {
			std::string hay = lower(c->title + "\n" + c->id + "\n" + category + "\n" + CommandRegistry::display_all(*c));
			for (const std::string& b : c->bindings) hay += "\n" + lower(b);
			if (registry.modified(c->id)) hay += "\nmodified user";
			if (hay.find(filter_) == std::string::npos) continue;
		}
		entries.push_back({ std::move(category), c.get() });
	}
	std::stable_sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) {
		const std::string ca = lower(a.category), cb = lower(b.category);
		if (ca != cb) return ca < cb;
		return lower(a.command->title) < lower(b.command->title);
	});
	std::vector<RichList::Row> rows;
	std::string group;
	for (const Entry& e : entries) {
		if (rows.empty() || e.category != group) {
			group = e.category;
			RichList::Row header;
			header.key = "#" + group;
			header.header = true;
			RichList::Seg caption{ upper(group), RichList::Tone::Dim };
			caption.size = -2.0f;
			header.line1.push_back(std::move(caption));
			rows.push_back(std::move(header));
		}
		const Command& c = *e.command;
		const bool user = registry.modified(c.id);
		RichList::Row row;
		row.key = c.id;
		// a dot marks what the user changed
		RichList::Seg mark{ user ? "\xE2\x97\x8F" : "", RichList::Tone::Accent };
		mark.width = 10.0f;
		mark.size = -4.0f;
		mark.tip = user ? "Changed (keybindings.json)" : "";
		row.line1.push_back(std::move(mark));
		RichList::Seg title{ c.title, RichList::Tone::Text };
		title.fill = true;
		row.line1.push_back(std::move(title));
		for (size_t i = 0; i < c.bindings.size(); ++i) {
			RichList::Seg cap{ CommandRegistry::display(c.bindings[i]), RichList::Tone::Text };
			cap.keycap = true;
			cap.right = true;
			cap.action = "edit:" + std::to_string(i);
			cap.tip = "Change this shortcut";
			row.line1.push_back(std::move(cap));
		}
		if (c.bindings.empty()) {
			RichList::Seg none{ user ? "Removed" : "No shortcut", RichList::Tone::Faint };
			none.right = true;
			row.line1.push_back(std::move(none));
		}
		RichList::Seg add{ "+", RichList::Tone::Dim };
		add.right = true;
		add.action = "add";
		add.tip = "Add a shortcut";
		row.line1.push_back(std::move(add));
		if (user) {
			RichList::Seg reset{ "Reset", RichList::Tone::Dim };
			reset.right = true;
			reset.action = "reset";
			reset.tip = c.default_keys.empty() ? "Reset (no shortcut by default)" : "Reset to " + CommandRegistry::display(c.default_keys);
			row.line1.push_back(std::move(reset));
		}
		RichList::Seg pad{ "", RichList::Tone::Faint };
		pad.width = 10.0f;
		row.line2.push_back(std::move(pad));
		RichList::Seg id{ c.id, RichList::Tone::Faint };
		id.size = -1.0f;
		row.line2.push_back(std::move(id));
		RichList::Seg source{ user ? "User" : "Default", user ? RichList::Tone::Accent : RichList::Tone::Faint };
		source.size = -1.0f;
		row.line2.push_back(std::move(source));
		rows.push_back(std::move(row));
	}
	list_.set_rows(std::move(rows));
	std::string count = std::format("{} commands", total);
	if (entries.size() != total) count = std::format("{} of {}", entries.size(), count);
	if (modified) count += std::format(" \xC2\xB7 {} changed", modified);
	set_text(find("set.kb.count"), count);
}

void ShortcutsPage::focus_search() {
	if (const Rid search = find("set.kb.search"); search != R_INVALID_ID) Rwidget_focus(search);
}

void ShortcutsPage::stop() {
	if (mode_ == Mode::Capture) end_capture();
	if (mode_ == Mode::Record) set_recording(false);
}

bool ShortcutsPage::on_window_event(const REvent& event) { return active_ && active_->key_event(event); }

bool ShortcutsPage::key_event(const REvent& event) {
	if (event.type == R_EVENT_TEXT) return true; // nothing typed while keys are taken
	const Ruint mods = event.modifiers & (R_MOD_SHIFT | R_MOD_CTRL | R_MOD_ALT | R_MOD_SUPER);
	if (event.type == R_EVENT_KEY_UP) {
		// the modifiers still held, live
		const Ruint held = mods & ~modifier_of_key(event.key);
		if (mode_ == Mode::Capture && captured_.empty()) set_live(keybindings::display_modifiers(held));
		return false;
	}
	if (event.type != R_EVENT_KEY_DOWN) return false;
	if (mode_ == Mode::Record) {
		if (event.key == R_KEY_ESCAPE && !mods) {
			set_recording(false);
			return true;
		}
		const std::string combo = keybindings::from_event(event.key, mods);
		setting_text_ = true;
		if (combo.empty()) {
			Rtext_input_set_text(find("set.kb.search"), keybindings::display_modifiers(mods | modifier_of_key(event.key)).c_str());
		} else {
			record_combo_ = combo;
			Rtext_input_set_text(find("set.kb.search"), CommandRegistry::display(combo).c_str());
			fill();
		}
		setting_text_ = false;
		return true;
	}
	if (mode_ != Mode::Capture) return false;
	if (event.key == R_KEY_ESCAPE && !mods) {
		end_capture();
		return true;
	}
	if (event.key == R_KEY_ENTER && !mods && !captured_.empty()) {
		commit(!conflicts_.empty()); // the primary button: Replace (or Use Anyway)
		return true;
	}
	if ((event.key == R_KEY_BACKSPACE || event.key == R_KEY_DELETE) && !mods) {
		// this shortcut goes (adding one: nothing to remove)
		const Command* c = app_.commands().find(capture_id_);
		if (c && capture_index_ >= 0 && static_cast<size_t>(capture_index_) < c->bindings.size()) {
			std::vector<std::string> list = c->bindings;
			const std::string gone = list[static_cast<size_t>(capture_index_)];
			list.erase(list.begin() + capture_index_);
			const std::string title = c->title;
			app_.commands().set_bindings(capture_id_, std::move(list));
			save();
			app_.status("{}: {} removed", title, CommandRegistry::display(gone));
		}
		end_capture();
		return true;
	}
	const std::string combo = keybindings::from_event(event.key, mods);
	if (combo.empty()) {
		if (captured_.empty()) set_live(keybindings::display_modifiers(mods | modifier_of_key(event.key)));
		return true;
	}
	show_captured(combo);
	return true;
}

void ShortcutsPage::set_live(const std::string& text) {
	set_text(find("set.kb.capture.keys"), text.empty() ? std::string("\xE2\x80\xA6") : text);
}

void ShortcutsPage::start_capture(const std::string& id, int index) {
	const Command* c = app_.commands().find(id);
	if (!c) return;
	if (mode_ == Mode::Record) set_recording(false);
	mode_ = Mode::Capture;
	active_ = this;
	capture_id_ = id;
	capture_index_ = index >= 0 && static_cast<size_t>(index) < c->bindings.size() ? index : -1;
	captured_.clear();
	conflicts_.clear();
	set_text(find("set.kb.capture.title"), std::format("Press the new shortcut for \xE2\x80\x9C{}\xE2\x80\x9D", c->title));
	set_live("");
	const std::string now = capture_index_ >= 0 ? CommandRegistry::display(c->bindings[static_cast<size_t>(capture_index_)]) : std::string();
	set_text(find("set.kb.capture.hint"), capture_index_ >= 0
		? std::format("Replaces {} \xC2\xB7 Esc cancels \xC2\xB7 \xE2\x8C\xAB removes it", now)
		: std::string("Adds a shortcut \xC2\xB7 Esc cancels"));
	set_visible(find("set.kb.capture.conflict"), false);
	set_visible(find("set.kb.capture.reserved"), false);
	set_visible(find("set.kb.capture.actions"), false);
	set_visible(find("set.kb.capture"), true);
	list_.select_key(id);
}

void ShortcutsPage::show_captured(const std::string& combo) {
	const Command* self = app_.commands().find(capture_id_);
	if (!self) return end_capture();
	captured_ = combo;
	set_live(CommandRegistry::display(combo));
	// already one of its own
	for (size_t i = 0; i < self->bindings.size(); ++i) {
		if (static_cast<int>(i) != capture_index_ && keybindings::same(self->bindings[i], combo)) {
			set_text(find("set.kb.capture.conflict"), "That is already one of its shortcuts: press other keys.");
			set_visible(find("set.kb.capture.conflict"), true);
			set_visible(find("set.kb.capture.reserved"), false);
			set_visible(find("set.kb.capture.actions"), false);
			captured_.clear();
			return;
		}
	}
	conflicts_.clear();
	std::string names;
	for (const Command* other : app_.commands().using_keys(combo, capture_id_)) {
		if (conflicts_.size() < 3) names += std::format("{}\xE2\x80\x9C{}\xE2\x80\x9D ({})", names.empty() ? "" : ", ", other->title, other->id);
		conflicts_.push_back(other->id);
	}
	if (conflicts_.size() > 3) names += std::format(" and {} more", conflicts_.size() - 3);
	const std::string reserved = keybindings::reserved(combo);
	if (conflicts_.empty() && reserved.empty()) return commit(false);
	set_visible(find("set.kb.capture.conflict"), !conflicts_.empty());
	if (!conflicts_.empty()) set_text(find("set.kb.capture.conflict"), std::format("{} is already used by {}.", CommandRegistry::display(combo), names));
	set_visible(find("set.kb.capture.reserved"), !reserved.empty());
	if (!reserved.empty()) set_text(find("set.kb.capture.reserved"), reserved);
	set_visible(find("set.kb.both"), !conflicts_.empty());
	if (const Rid primary = find("set.kb.replace"); primary != R_INVALID_ID) Rbutton_set_text(primary, conflicts_.empty() ? "Use Anyway" : "Replace");
	set_visible(find("set.kb.capture.actions"), true);
	set_text(find("set.kb.capture.hint"), conflicts_.empty() ? "Enter uses it \xC2\xB7 Esc cancels \xC2\xB7 or press other keys"
		: "Enter replaces \xC2\xB7 Esc cancels \xC2\xB7 or press other keys");
}

void ShortcutsPage::commit(bool take) {
	if (captured_.empty() || capture_id_.empty()) return end_capture();
	CommandRegistry& registry = app_.commands();
	const std::string combo = captured_, id = capture_id_;
	const int index = capture_index_;
	if (take) {
		for (const std::string& other : conflicts_) {
			const Command* c = registry.find(other);
			if (!c) continue;
			std::vector<std::string> list;
			for (const std::string& b : c->bindings) {
				if (!keybindings::same(b, combo)) list.push_back(b);
			}
			registry.set_bindings(other, std::move(list));
		}
	}
	const Command* c = registry.find(id);
	if (!c) return end_capture();
	std::vector<std::string> list = c->bindings;
	if (index >= 0 && static_cast<size_t>(index) < list.size()) list[static_cast<size_t>(index)] = combo;
	else list.push_back(combo);
	const std::string title = c->title;
	end_capture();
	registry.set_bindings(id, std::move(list));
	save();
	app_.status("{}: {}", title, CommandRegistry::display(combo));
}

void ShortcutsPage::end_capture() {
	if (mode_ == Mode::Capture) mode_ = Mode::None;
	if (active_ == this && mode_ == Mode::None) active_ = nullptr;
	captured_.clear();
	conflicts_.clear();
	capture_id_.clear();
	capture_index_ = -1;
	set_visible(find("set.kb.capture"), false);
}

void ShortcutsPage::set_recording(bool on) {
	const Rid button = find("set.kb.record");
	const Rid search = find("set.kb.search");
	if (on) {
		if (mode_ == Mode::Capture) end_capture();
		mode_ = Mode::Record;
		active_ = this;
		record_combo_.clear();
		setting_text_ = true;
		Rtext_input_set_text(search, "");
		setting_text_ = false;
		Rtext_input_set_placeholder(search, "Press the keys to look for\xE2\x80\xA6 (Esc stops)");
		Rbutton_set_text(button, "Stop Recording");
		set_class(button, "active", true);
		fill();
		return;
	}
	if (mode_ != Mode::Record) return;
	mode_ = Mode::None;
	if (active_ == this) active_ = nullptr;
	Rtext_input_set_placeholder(search, "Search by name, id or keys");
	Rbutton_set_text(button, "Record Keys");
	set_class(button, "active", false);
	// the keys found stay as the search's text (their glyphs match the list's)
	const char* text = Rtext_input_get_text(search);
	filter_ = lower(text ? text : "");
	record_combo_.clear();
	fill();
}

void ShortcutsPage::save() {
	if (!keybindings::save(keybindings::file(), app_.commands().overrides()))
		app_.status("Cannot write {}", files::generic(keybindings::file()));
}

void ShortcutsPage::clicked(Button button) {
	CommandRegistry& registry = app_.commands();
	switch (button) {
	case kRecord: set_recording(mode_ != Mode::Record); break;
	case kCancel: end_capture(); break;
	case kBoth: commit(false); break;
	case kReplace: commit(!conflicts_.empty()); break;
	case kImport: {
		static const RFileFilter filter{ "Keybindings", "*.json" };
		RFileDialogDesc desc{};
		desc.parent = app_.window();
		desc.title = "Import Keyboard Shortcuts";
		desc.filters = &filter;
		desc.filter_count = 1;
		const crash::UiWait ui_wait; // a native modal: no hang report while it is open
		const char* chosen = Rfile_dialog_open(&desc);
		if (!chosen) break;
		std::string text;
		std::vector<std::string> problems;
		std::optional<keybindings::Overrides> parsed;
		if (files::read(chosen, text)) parsed = keybindings::parse(text, &problems);
		if (!parsed) {
			app_.status("{} is not a keybindings.json (a JSON object: command id -> list of keys)", chosen);
			break;
		}
		const size_t count = parsed->size();
		registry.set_overrides(std::move(*parsed));
		save();
		app_.status(problems.empty() ? std::format("Imported {} shortcut changes.", count)
			: std::format("Imported {} shortcut changes ({} left out: {}).", count, problems.size(), problems.front()));
		break;
	}
	case kExport: {
		static const RFileFilter filter{ "Keybindings", "*.json" };
		RFileDialogDesc desc{};
		desc.parent = app_.window();
		desc.title = "Export Keyboard Shortcuts";
		desc.file_name = "keybindings.json";
		desc.default_extension = "json";
		desc.filters = &filter;
		desc.filter_count = 1;
		const crash::UiWait ui_wait; // a native modal: no hang report while it is open
		const char* chosen = Rfile_dialog_save(&desc);
		if (!chosen) break;
		if (files::write(chosen, keybindings::serialize(registry.overrides()))) app_.status("Exported to {}", chosen);
		else app_.status("Cannot write {}", chosen);
		break;
	}
	case kOpen: {
		const fs::path path = keybindings::file();
		std::error_code error;
		if (!fs::exists(path, error)) save(); // "{}": a file to start from
		stop();
		if (on_close_request) on_close_request();
		app_.docs().open(path);
		break;
	}
	case kResetAll:
		if (registry.overrides().empty()) {
			app_.status("Every shortcut is already its default.");
			break;
		}
		if (!confirm(app_.window(), "Reset All Shortcuts",
				std::format("The {} changed shortcuts go back to their defaults and keybindings.json is emptied.", registry.overrides().size())))
			break;
		registry.reset_all();
		save();
		app_.status("Every shortcut is back to its default.");
		break;
	}
}

} // namespace ed
