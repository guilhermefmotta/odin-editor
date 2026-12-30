#include "app/settings_plugins.hpp"

#include "app/editor_app.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/raven.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <format>

namespace ed {

namespace {

Rid make(const std::string& xml) { return Rwidget_create_from_xml(xml.c_str(), xml.size()); }

// "compose.file" -> "Compose file" (a field without its own title)
std::string title_of(const plugin_settings::Field& f) {
	if (!f.title.empty()) return f.title;
	std::string out;
	for (char c : f.key) out += c == '.' || c == '_' || c == '-' ? ' ' : c;
	if (!out.empty()) out[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(out[0])));
	return out;
}

std::string as_text(const Json& v) {
	if (v.is_string()) return v.as_string();
	if (v.is_null()) return {};
	if (v.is_number()) {
		const double n = v.as_number();
		return std::fabs(n - std::round(n)) < 1e-9 ? std::to_string(static_cast<long long>(std::llround(n))) : std::format("{}", n);
	}
	if (v.is_array()) {
		std::string out;
		for (const Json& one : v.items()) out += (out.empty() ? "" : ", ") + as_text(one);
		return out;
	}
	return v.dump();
}

} // namespace

SettingsPluginsPage::SettingsPluginsPage(EditorApp& app, Rid pages) : app_(app) {
	const std::string path = files::generic(app_.ui_dir() / "panels" / "settings_plugins.xml");
	root_ = Rwidget_create_from_xml_file(path.c_str());
	if (root_ == R_INVALID_ID || pages == R_INVALID_ID) return;
	Rwidget_add_child(pages, root_);
	list_ = Rwidget_find(root_, "set.plugins.list");
	empty_ = Rwidget_find(root_, "set.plugins.empty");
	index_ = Rwidget_find(root_, "set.plugins.index");
	if (index_ != R_INVALID_ID) Rtext_input_set_committed_callback(index_, &SettingsPluginsPage::on_index, this);
	if (const Rid d = Rwidget_find(root_, "set.plugins.index.default"); d != R_INVALID_ID)
		Rbutton_set_clicked_callback(d, &SettingsPluginsPage::on_index_default, this);
	// a plugin installed / removed while Settings is open: its group comes / goes
	listener_ = plugin_settings::subscribe([this, alive = std::weak_ptr<bool>(alive_)] {
		post_ui([this, alive] {
			if (const auto a = alive.lock(); a && *a) fill();
		});
	});
}

SettingsPluginsPage::~SettingsPluginsPage() {
	*alive_ = false;
	plugin_settings::unsubscribe(listener_);
}

void SettingsPluginsPage::fill() {
	if (root_ == R_INVALID_ID) return;
	filling_ = true;
	const Config& c = app_.config();
	if (index_ != R_INVALID_ID) Rtext_input_set_text(index_, c.plugins_index.c_str());
	if (list_ != R_INVALID_ID) Rwidget_clear_children(list_);
	bindings_.clear();
	std::vector<const plugin_settings::Schema*> schemas;
	for (const plugin_settings::Schema& s : plugin_settings::all())
		if (!s.fields.empty()) schemas.push_back(&s);
	std::sort(schemas.begin(), schemas.end(), [](const plugin_settings::Schema* a, const plugin_settings::Schema* b) {
		return (a->name.empty() ? a->id : a->name) < (b->name.empty() ? b->id : b->name);
	});
	set_visible(empty_, schemas.empty());
	for (const plugin_settings::Schema* s : schemas) {
		const Json values = c.plugin_settings(s->id);
		// a group per plugin (System Settings' look): its name and id above, a row per setting
		const Rid block = make(R"(<VBox Spacing="6">
				<HBox Spacing="8" Slot.Padding="4,0">
					<Label Name="n" Class="group-title" Slot.VAlign="Center"/>
					<Label Name="i" Class="dim" FontSize="11" Slot.VAlign="Center"/>
				</HBox>
				<Border Class="group" Padding="0"><VBox Name="rows" Spacing="0"/></Border>
			</VBox>)");
		if (block == R_INVALID_ID) continue;
		set_text(Rwidget_find(block, "n"), s->name.empty() ? s->id : s->name);
		set_text(Rwidget_find(block, "i"), s->name.empty() ? std::string() : s->id);
		const Rid rows = Rwidget_find(block, "rows");
		Rwidget_add_child(list_, block);
		bool first = true;
		for (const plugin_settings::Field& f : s->fields) {
			if (!first) Rwidget_add_child(rows, make(R"(<Separator Slot.Padding="14,0,0,0"/>)"));
			first = false;
			const char* control = f.type == plugin_settings::Type::Bool ? R"(<Checkbox Name="c" Style="Switch" Slot.VAlign="Center"/>)"
				: f.type == plugin_settings::Type::Number              ? R"(<SpinBox Name="c" Width="130" Slot.VAlign="Center"/>)"
				: f.type == plugin_settings::Type::Enum                ? R"(<ComboBox Name="c" Width="220" Slot.VAlign="Center"/>)"
																	   : R"(<TextInput Name="c" Width="280" Slot.VAlign="Center"/>)";
			const Rid row = make(std::format(R"(<HBox Spacing="12" Slot.Padding="14,9,12,9">
					<VBox Spacing="2" Slot.Fill="1" Slot.VAlign="Center">
						<Label Name="t" Wrap="true"/>
						<Label Name="d" Class="dim" FontSize="11" Wrap="true"/>
					</VBox>
					{}
				</HBox>)", control));
			if (row == R_INVALID_ID) continue;
			set_text(Rwidget_find(row, "t"), title_of(f));
			set_text(Rwidget_find(row, "d"), f.description);
			set_visible(Rwidget_find(row, "d"), !f.description.empty());
			Rwidget_set_tooltip(row, (s->id + " \xC2\xB7 " + f.key).c_str());
			Rwidget_add_child(rows, row);
			const Rid w = Rwidget_find(row, "c");
			const Json v = values[f.key];
			bindings_.push_back({ this, s->id, f });
			Binding* b = &bindings_.back();
			switch (f.type) {
			case plugin_settings::Type::Bool:
				Rcheckbox_set_checked(w, v.as_bool(false) ? R_TRUE : R_FALSE);
				Rcheckbox_set_changed_callback(w, &SettingsPluginsPage::on_check, b);
				break;
			case plugin_settings::Type::Number:
				Rspin_box_set_range(w, f.has_min ? f.min : -1e9, f.has_max ? f.max : 1e9);
				Rspin_box_set_step(w, 1);
				Rspin_box_set_decimals(w, f.integer ? 0 : 2);
				Rspin_box_set_value(w, v.as_number(0));
				Rspin_box_set_changed_callback(w, &SettingsPluginsPage::on_spin, b);
				break;
			case plugin_settings::Type::Enum: {
				int selected = -1;
				for (size_t i = 0; i < f.options.size(); ++i) {
					Rcombo_box_add_item(w, f.options[i].c_str());
					if (as_text(v) == f.options[i]) selected = static_cast<int>(i);
				}
				if (selected >= 0) Rcombo_box_set_selected(w, selected);
				Rcombo_box_set_changed_callback(w, &SettingsPluginsPage::on_combo, b);
				break;
			}
			case plugin_settings::Type::List:
			case plugin_settings::Type::String:
				Rtext_input_set_text(w, as_text(v).c_str());
				if (f.default_value.is_string() && !f.default_value.as_string().empty())
					Rtext_input_set_placeholder(w, f.default_value.as_string().c_str());
				Rtext_input_set_committed_callback(w, &SettingsPluginsPage::on_text, b);
				break;
			}
		}
	}
	filling_ = false;
}

void SettingsPluginsPage::changed(const Binding& b, const Json& value) {
	if (filling_) return;
	std::string error;
	if (!app_.config().set_plugin_setting(b.plugin, b.field.key, value, &error)) {
		app_.status("Plugins: {}", error);
		return;
	}
	app_.status("{}: {} saved", b.plugin, title_of(b.field));
}

void SettingsPluginsPage::on_check(Rid, int checked, void* user_data) {
	const auto* b = static_cast<const Binding*>(user_data);
	b->self->changed(*b, Json(checked != 0));
}

void SettingsPluginsPage::on_text(Rid, const char* text, void* user_data) {
	const auto* b = static_cast<const Binding*>(user_data);
	b->self->changed(*b, Json(std::string(text ? text : "")));
}

void SettingsPluginsPage::on_spin(Rid, double value, void* user_data) {
	const auto* b = static_cast<const Binding*>(user_data);
	b->self->changed(*b, Json(value));
}

void SettingsPluginsPage::on_combo(Rid, int index, void* user_data) {
	const auto* b = static_cast<const Binding*>(user_data);
	if (index < 0 || static_cast<size_t>(index) >= b->field.options.size()) return;
	b->self->changed(*b, Json(b->field.options[static_cast<size_t>(index)]));
}

void SettingsPluginsPage::on_index(Rid, const char* text, void* user_data) {
	auto* self = static_cast<SettingsPluginsPage*>(user_data);
	if (self->filling_) return;
	std::string url = text ? text : "";
	while (!url.empty() && (url.back() == ' ' || url.back() == '\n')) url.pop_back();
	while (!url.empty() && url.front() == ' ') url.erase(0, 1);
	self->app_.config().set_plugins_index(url);
	self->app_.status("Plugins: the index is {}", self->app_.config().plugins_index);
}

void SettingsPluginsPage::on_index_default(Rid, void* user_data) {
	auto* self = static_cast<SettingsPluginsPage*>(user_data);
	self->app_.config().set_plugins_index({});
	self->fill();
	self->app_.status("Plugins: the default index again");
}

} // namespace ed
