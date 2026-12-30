#include "plugins/host_ui.hpp"

#include "app/editor_app.hpp"
#include "core/files.hpp"
#include "core/fuzzy.hpp"
#include "core/modal_panel.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <format>

namespace ed::plugins {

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

std::string input_text(Rid input) {
	const char* raw = input != R_INVALID_ID ? Rtext_input_get_text(input) : nullptr;
	return raw ? std::string(raw) : std::string();
}

std::string lower(std::string s) {
	for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
	return s;
}

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

// plain, one line, not too long
std::string clean(std::string_view text, size_t max) {
	std::string out;
	for (char c : text) out += (c == '\n' || c == '\r' || c == '\t') ? ' ' : c;
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out = out.substr(0, cut) + "\xE2\x80\xA6";
	}
	return out;
}

std::string clock_text(int64_t t) {
	const std::time_t tt = static_cast<std::time_t>(t);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &tt);
#else
	localtime_r(&tt, &tm);
#endif
	char buf[16];
	std::snprintf(buf, sizeof(buf), "%02d:%02d:%02d", tm.tm_hour, tm.tm_min, tm.tm_sec);
	return buf;
}

} // namespace

// ---- one dialog at a time (quickpick, input, modal) ----

struct HostUi::Dialog {
	std::string kind, plugin;
	Answer done;
	bool answered = false;
	std::unique_ptr<ModalPanel> panel;
	Rid root = R_INVALID_ID, input = R_INVALID_ID;
	// quickpick
	std::unique_ptr<RichList> list;
	Json items = Json::array();
	std::vector<size_t> shown; // the items shown, in order
	// modal
	std::vector<std::pair<Rid, std::string>> buttons;
	HostUi* ui = nullptr;
};

HostUi::HostUi(EditorApp& app) : app_(app) {}

HostUi::~HostUi() { *alive_ = false; }

Rid HostUi::overlay() const {
	const Rid find = app_.widget("findwidget");
	return find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
}

void HostUi::answer(Json value) {
	if (!dialog_ || dialog_->answered) return;
	dialog_->answered = true;
	Answer done = std::move(dialog_->done);
	std::unique_ptr<Dialog> d = std::move(dialog_);
	if (d->panel && d->panel->visible()) {
		d->panel->on_close = nullptr;
		d->panel->close();
	}
	// the panel goes after this frame (we may be inside one of its callbacks)
	auto* raw = d.release();
	post_ui([raw] { delete raw; });
	if (done) done(std::move(value));
}

HostUi::Dialog* HostUi::begin(const std::string& kind, const std::string& plugin, const std::string& title, Answer done) {
	if (dialog_) return nullptr;
	const Rid over = overlay();
	if (over == R_INVALID_ID) return nullptr;
	auto d = std::make_unique<Dialog>();
	d->kind = kind;
	d->plugin = plugin;
	d->done = std::move(done);
	d->ui = this;
	static int seq = 0;
	const std::string content = std::format("plugin.dialog.{}", ++seq);
	d->panel = std::make_unique<ModalPanel>(over, files::generic(app_.ui_dir()), title.empty() ? std::string("Plugin") : title, "puzzle", content);
	dialog_ = std::move(d);
	Dialog* raw = dialog_.get();
	std::weak_ptr<bool> alive = alive_;
	raw->panel->on_close = [this, alive, raw] {
		const auto a = alive.lock();
		if (!a || !*a || dialog_.get() != raw) return;
		answer(Json()); // Esc, a click outside, the close button: nil
	};
	return raw;
}

void HostUi::fill_picks() {
	Dialog* d = dialog_.get();
	if (!d || !d->list) return;
	const std::string query = input_text(d->input);
	struct Ranked {
		size_t index;
		int score;
	};
	std::vector<Ranked> ranked;
	for (size_t i = 0; i < d->items.size(); ++i) {
		const Json& it = d->items[i];
		const std::string label = it.is_string() ? it.as_string() : it["label"].as_string();
		if (query.empty()) {
			ranked.push_back({ i, 0 });
			continue;
		}
		const std::string hay = label + " " + it["detail"].as_string() + " " + it["description"].as_string();
		if (const auto s = fuzzy::score(query, hay)) ranked.push_back({ i, *s });
	}
	if (!query.empty()) std::stable_sort(ranked.begin(), ranked.end(), [](const Ranked& a, const Ranked& b) { return a.score > b.score; });
	d->shown.clear();
	std::vector<RichList::Row> rows;
	for (const Ranked& r : ranked) {
		const Json& it = d->items[r.index];
		RichList::Row row;
		row.key = std::to_string(r.index);
		RichList::Seg name = seg(it.is_string() ? it.as_string() : it["label"].as_string());
		name.fill = true;
		row.line1.push_back(std::move(name));
		if (const std::string& desc = it["description"].as_string(); !desc.empty()) {
			RichList::Seg s = seg(desc, RichList::Tone::Dim);
			s.right = true;
			row.line1.push_back(std::move(s));
		}
		if (const std::string& detail = it["detail"].as_string(); !detail.empty()) row.line2.push_back(seg(detail, RichList::Tone::Dim));
		rows.push_back(std::move(row));
		d->shown.push_back(r.index);
	}
	d->list->set_rows(std::move(rows));
	if (!d->shown.empty()) d->list->select(0);
}

bool HostUi::quickpick(const std::string& plugin, const std::string& who, const Json& params, Answer done) {
	Dialog* d = begin("quickpick", plugin, params["title"].as_string_or(who), std::move(done));
	if (!d) return false;
	for (const Json& it : params["items"].items())
		if (it.is_string() || (it.is_object() && it["label"].is_string())) d->items.push(it);
	const std::string xml = std::format(
		R"(<VBox Spacing="8" Slot.Padding="12,8,12,10">
			<TextInput Name="pick.filter" Placeholder="{}"/>
			<VBox Name="pick.list" Slot.Fill="1" MinHeight="160"/>
			<Label Class="dim" FontSize="11" Wrap="false">↑↓ move · Enter choose · Esc cancel · from {}</Label>
		</VBox>)",
		xml_escape(params["placeholder"].as_string_or("Type to filter…")), xml_escape(who));
	d->root = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (d->root == R_INVALID_ID) {
		dialog_.reset();
		return false;
	}
	Rwidget_add_child(d->panel->content(), d->root);
	Rslot_set_fill(d->root, 1.0f);
	d->panel->set_size_policy("plugin-quickpick", 0.42f, 0.5f);
	d->input = Rwidget_find(d->root, "pick.filter");
	d->list = std::make_unique<RichList>();
	d->list->set_empty_text("Nothing matches.");
	if (const Rid box = Rwidget_find(d->root, "pick.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, d->list->widget());
		Rslot_set_fill(d->list->widget(), 1.0f);
	}
	d->list->on_activate = [this](int index) {
		Dialog* dd = dialog_.get();
		if (!dd || index < 0 || static_cast<size_t>(index) >= dd->shown.size()) return;
		const Json chosen = dd->items[dd->shown[static_cast<size_t>(index)]];
		post_ui([this, chosen, alive = std::weak_ptr<bool>(alive_)] {
			if (const auto a = alive.lock(); a && *a) answer(chosen);
		});
	};
	if (d->input != R_INVALID_ID) {
		Rtext_input_set_changed_callback(d->input, [](Rid, const char*, void* user) { static_cast<HostUi*>(user)->fill_picks(); }, this);
		Rwidget_set_event_callback(d->input, [](Rid, const REvent* event, void* user) -> int {
			auto* self = static_cast<HostUi*>(user);
			Dialog* dd = self->dialog_.get();
			if (!dd || !dd->list || event->type != R_EVENT_KEY_DOWN) return R_FALSE;
			const int n = static_cast<int>(dd->shown.size());
			if (event->key == R_KEY_DOWN || event->key == R_KEY_UP) {
				if (n == 0) return R_TRUE;
				int sel = dd->list->selected() + (event->key == R_KEY_DOWN ? 1 : -1);
				dd->list->select(std::clamp(sel, 0, n - 1));
				return R_TRUE;
			}
			if (event->key == R_KEY_ENTER || event->key == R_KEY_KP_ENTER) {
				const int sel = dd->list->selected();
				if (sel >= 0 && sel < n) dd->list->on_activate(sel);
				return R_TRUE;
			}
			return R_FALSE;
		}, this);
	}
	fill_picks();
	d->panel->open();
	if (d->input != R_INVALID_ID) Rwidget_focus(d->input);
	return true;
}

bool HostUi::input(const std::string& plugin, const std::string& who, const Json& params, Answer done) {
	Dialog* d = begin("input", plugin, params["title"].as_string_or(who), std::move(done));
	if (!d) return false;
	const std::string xml = std::format(
		R"(<VBox Spacing="10" Slot.Padding="16,8,16,12">
			<Label Wrap="true">{}</Label>
			<TextInput Name="input.field" Placeholder="{}"/>
			<HBox Spacing="8">
				<Label Class="dim" FontSize="11" Slot.VAlign="Center" Slot.Fill="1" Wrap="false">from {}</Label>
				<Button Name="input.cancel" Style="Flat">Cancel</Button>
				<Button Name="input.ok" Style="Primary">OK</Button>
			</HBox>
		</VBox>)",
		xml_escape(params["prompt"].as_string_or("Enter a value")), xml_escape(params["placeholder"].as_string()), xml_escape(who));
	d->root = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (d->root == R_INVALID_ID) {
		dialog_.reset();
		return false;
	}
	Rwidget_add_child(d->panel->content(), d->root);
	d->panel->set_size_policy("plugin-input", 0.36f, 0.0f);
	d->input = Rwidget_find(d->root, "input.field");
	if (d->input != R_INVALID_ID) {
		Rtext_input_set_text(d->input, params["value"].as_string().c_str());
		if (params["password"].as_bool()) Rtext_input_set_password(d->input, R_TRUE);
		Rtext_input_set_committed_callback(d->input, [](Rid input, const char*, void* user) {
			auto* self = static_cast<HostUi*>(user);
			const std::string text = input_text(input);
			post_ui([self, text, alive = std::weak_ptr<bool>(self->alive_)] {
				if (const auto a = alive.lock(); a && *a) self->answer(Json(text));
			});
		}, this);
	}
	auto bind = [&](const char* name, bool ok) {
		const Rid b = Rwidget_find(d->root, name);
		if (b == R_INVALID_ID) return;
		d->buttons.emplace_back(b, ok ? "ok" : "cancel");
		Rbutton_set_clicked_callback(b, [](Rid button, void* user) {
			auto* self = static_cast<HostUi*>(user);
			Dialog* dd = self->dialog_.get();
			if (!dd) return;
			bool ok = false;
			for (const auto& [rid, what] : dd->buttons)
				if (rid == button) ok = what == "ok";
			const Json value = ok ? Json(input_text(dd->input)) : Json();
			post_ui([self, value, alive = std::weak_ptr<bool>(self->alive_)] {
				if (const auto a = alive.lock(); a && *a) self->answer(value);
			});
		}, this);
	};
	bind("input.ok", true);
	bind("input.cancel", false);
	d->panel->open();
	if (d->input != R_INVALID_ID) {
		Rwidget_focus(d->input);
		Rtext_input_select_all(d->input);
	}
	return true;
}

bool HostUi::modal(const std::string& plugin, const std::string& who, const Json& params, Answer done) {
	Dialog* d = begin("modal", plugin, params["title"].as_string_or(who), std::move(done));
	if (!d) return false;
	std::vector<std::string> labels;
	for (const Json& b : params["buttons"].items())
		if (b.is_string() && !b.as_string().empty() && labels.size() < 4) labels.push_back(b.as_string());
	if (labels.empty()) labels.push_back("OK");
	std::string buttons;
	for (size_t i = 0; i < labels.size(); ++i)
		buttons += std::format(R"(<Button Name="modal.b{}" Style="{}">{}</Button>)", i, i + 1 == labels.size() ? "Primary" : "Flat", xml_escape(labels[i]));
	const std::string xml = std::format(
		R"(<VBox Spacing="12" Slot.Padding="16,8,16,12">
			<Label Wrap="true">{}</Label>
			<HBox Spacing="8">
				<Label Class="dim" FontSize="11" Slot.VAlign="Center" Slot.Fill="1" Wrap="false">from {}</Label>
				{}
			</HBox>
		</VBox>)",
		xml_escape(clean(params["body"].as_string(), 4000)), xml_escape(who), buttons);
	d->root = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (d->root == R_INVALID_ID) {
		dialog_.reset();
		return false;
	}
	Rwidget_add_child(d->panel->content(), d->root);
	d->panel->set_size_policy("plugin-modal", 0.4f, 0.0f);
	for (size_t i = 0; i < labels.size(); ++i) {
		const Rid b = Rwidget_find(d->root, std::format("modal.b{}", i).c_str());
		if (b == R_INVALID_ID) continue;
		d->buttons.emplace_back(b, labels[i]);
		Rbutton_set_clicked_callback(b, [](Rid button, void* user) {
			auto* self = static_cast<HostUi*>(user);
			Dialog* dd = self->dialog_.get();
			if (!dd) return;
			std::string label;
			for (const auto& [rid, what] : dd->buttons)
				if (rid == button) label = what;
			post_ui([self, label, alive = std::weak_ptr<bool>(self->alive_)] {
				if (const auto a = alive.lock(); a && *a) self->answer(Json(label));
			});
		}, this);
	}
	d->panel->open();
	if (!d->buttons.empty()) Rwidget_focus(d->buttons.back().first);
	return true;
}

void HostUi::close_modal(const std::string& plugin) {
	if (dialog_ && dialog_->plugin == plugin && dialog_->kind == "modal") answer(Json());
}

void HostUi::forget(const std::string& plugin) {
	if (dialog_ && dialog_->plugin == plugin) answer(Json());
}

std::string HostUi::open_dialog() const { return dialog_ ? dialog_->kind : std::string(); }

void HostUi::test(const std::string& what) {
	Dialog* d = dialog_.get();
	if (!d) {
		std::fprintf(stderr, "[plugins] no dialog open\n");
		return;
	}
	if (what == "cancel") answer(Json());
	else if (what.starts_with("pick:") && d->list) {
		const int n = std::atoi(what.c_str() + 5);
		if (n >= 0 && static_cast<size_t>(n) < d->shown.size()) answer(d->items[d->shown[static_cast<size_t>(n)]]);
	} else if (what.starts_with("filter:") && d->input != R_INVALID_ID) {
		Rtext_input_set_text(d->input, what.substr(7).c_str());
		fill_picks();
	} else if (what.starts_with("input:")) answer(Json(what.substr(6)));
	else if (what.starts_with("modal:")) answer(Json(what.substr(6)));
	else if (what == "dialog") {
		std::fprintf(stderr, "[plugins] dialog %s of %s\n", d->kind.c_str(), d->plugin.c_str());
		for (size_t i = 0; i < d->shown.size(); ++i) {
			const Json& it = d->items[d->shown[i]];
			std::fprintf(stderr, "[plugins]   pick %zu: %s\n", i, (it.is_string() ? it.as_string() : it["label"].as_string()).c_str());
		}
	}
}

// ---- the Plugin Log ----

bool HostUi::build_log() {
	if (log_modal_) return log_root_ != R_INVALID_ID;
	const Rid over = overlay();
	if (over == R_INVALID_ID) return false;
	log_modal_ = std::make_unique<ModalPanel>(over, files::generic(app_.ui_dir()), "Plugin Log", "puzzle", "pluginlog.content");
	log_modal_->set_size_policy("plugin-log", 0.62f, 0.66f);
	log_root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "plugin_log.xml").c_str());
	if (log_root_ == R_INVALID_ID) return false;
	Rwidget_add_child(log_modal_->content(), log_root_);
	Rslot_set_fill(log_root_, 1.0f);
	log_filter_ = find_widget(log_root_, "pluginlog.filter");
	log_count_ = find_widget(log_root_, "pluginlog.count");
	log_host_ = find_widget(log_root_, "pluginlog.host");
	log_all_ = find_widget(log_root_, "pluginlog.all");
	log_errors_ = find_widget(log_root_, "pluginlog.errors");
	log_list_ = std::make_unique<RichList>();
	log_list_->set_grouped(true);
	log_list_->set_empty_text("No plugin has run yet. Start one with odin-editor --plugin-dev <folder>.");
	if (const Rid box = find_widget(log_root_, "pluginlog.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, log_list_->widget());
		Rslot_set_fill(log_list_->widget(), 1.0f);
	}
	if (log_filter_ != R_INVALID_ID)
		Rtext_input_set_changed_callback(log_filter_, [](Rid, const char*, void* user) { static_cast<HostUi*>(user)->fill_log(); }, this);
	struct Bind {
		const char* name;
		const char* action;
	};
	for (const Bind& b : { Bind{ "pluginlog.reload", "reload" }, Bind{ "pluginlog.restart", "restart" }, Bind{ "pluginlog.clear", "clear" },
			 Bind{ "pluginlog.all", "all" }, Bind{ "pluginlog.errors", "errors" } }) {
		const Rid w = find_widget(log_root_, b.name);
		if (w == R_INVALID_ID) continue;
		log_actions_[w] = b.action;
		Rbutton_set_clicked_callback(w, [](Rid button, void* user) {
			auto* self = static_cast<HostUi*>(user);
			const auto found = self->log_actions_.find(button);
			if (found == self->log_actions_.end()) return;
			const std::string action = found->second;
			post_ui([self, action, alive = std::weak_ptr<bool>(self->alive_)] {
				const auto a = alive.lock();
				if (!a || !*a) return;
				if (action == "all" || action == "errors") {
					self->errors_only_ = action == "errors";
					set_class(self->log_all_, "active", !self->errors_only_);
					set_class(self->log_errors_, "active", self->errors_only_);
					self->fill_log();
				} else if (self->on_log_action) {
					self->on_log_action(action);
				}
			});
		}, this);
	}
	return true;
}

void HostUi::fill_log() {
	if (!log_list_ || !log_) return;
	const std::string query = lower(input_text(log_filter_));
	std::vector<RichList::Row> rows;
	size_t shown = 0;
	// one group per plugin (the host's own lines last), its state on its header
	std::vector<LogPlugin> groups = log_->plugins;
	bool host_lines = false;
	for (const LogLine& l : log_->lines) host_lines = host_lines || l.plugin.empty();
	if (host_lines) groups.push_back(LogPlugin{ "", "odin-plugin-host", "", "host", "", false });
	for (const LogPlugin& p : groups) {
		std::vector<RichList::Row> lines;
		for (const LogLine& l : log_->lines) {
			if (l.plugin != p.id) continue;
			if (errors_only_ && l.level != "error" && l.level != "warn") continue;
			if (!query.empty() && lower(l.text).find(query) == std::string::npos && lower(p.id + " " + p.name).find(query) == std::string::npos) continue;
			const RichList::Tone tone = l.level == "error" ? RichList::Tone::Danger : l.level == "warn" ? RichList::Tone::Warning
				: l.level == "debug" ? RichList::Tone::Faint : RichList::Tone::Dim;
			size_t start = 0;
			bool first = true;
			while (start <= l.text.size()) {
				const size_t nl = std::min(l.text.find('\n', start), l.text.size());
				RichList::Row row;
				row.key = std::to_string(rows.size() + lines.size());
				RichList::Seg time = seg(first ? clock_text(l.time) : std::string(), RichList::Tone::Faint);
				time.width = 64.0f;
				time.size = -1.0f;
				row.line1.push_back(std::move(time));
				RichList::Seg level = seg(first ? l.level : std::string(), tone);
				level.width = 44.0f;
				level.size = -1.0f;
				row.line1.push_back(std::move(level));
				RichList::Seg text = seg(clean(std::string_view(l.text).substr(start, nl - start), 400),
					l.level == "error" ? RichList::Tone::Danger : RichList::Tone::Text);
				text.fill = true;
				row.line1.push_back(std::move(text));
				if (!first) row.indent = 12.0f;
				lines.push_back(std::move(row));
				first = false;
				start = nl + 1;
				if (nl == l.text.size()) break;
			}
			++shown;
		}
		if (lines.empty() && !query.empty()) continue;
		RichList::Row header;
		header.header = true;
		header.key = "h:" + p.id;
		header.line1.push_back(seg(p.name.empty() ? p.id : p.name, RichList::Tone::Text));
		if (!p.id.empty() && p.name != p.id) header.line1.push_back(seg(p.id, RichList::Tone::Faint));
		if (!p.state.empty()) {
			RichList::Seg st = seg(p.state + (p.dev ? " \xC2\xB7 dev" : ""),
				p.state == "failed" ? RichList::Tone::Danger : p.state == "loaded" ? RichList::Tone::Success : RichList::Tone::Dim);
			st.chip = true;
			st.right = true;
			st.size = -1.0f;
			header.line1.push_back(std::move(st));
		}
		if (!p.detail.empty()) header.line2.push_back(seg(clean(p.detail, 300), p.state == "failed" ? RichList::Tone::Danger : RichList::Tone::Dim));
		rows.push_back(std::move(header));
		for (RichList::Row& r : lines) rows.push_back(std::move(r));
	}
	const bool at_end = log_list_->size() == 0 || log_list_->last_visible() + 1 >= static_cast<int>(log_list_->size());
	log_list_->set_rows(std::move(rows));
	if (at_end && log_list_->size() > 0) log_list_->scroll_to(static_cast<int>(log_list_->size()) - 1);
	set_text(log_count_, std::format("{} line{} \xC2\xB7 {} plugin{}", shown, shown == 1 ? "" : "s", log_->plugins.size(), log_->plugins.size() == 1 ? "" : "s"));
	set_text(log_host_, "Plugin host: " + (log_->host_state.empty() ? std::string("not started") : log_->host_state));
}

void HostUi::open_log() {
	if (!build_log()) return;
	log_modal_->open();
	fill_log();
}

void HostUi::close_log() {
	if (log_modal_ && log_modal_->visible()) log_modal_->close();
}

bool HostUi::log_open() const { return log_modal_ && log_modal_->visible(); }

void HostUi::refresh_log() {
	if (log_open()) fill_log();
}

} // namespace ed::plugins
