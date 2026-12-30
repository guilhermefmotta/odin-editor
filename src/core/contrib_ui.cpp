#include "core/contrib_ui.hpp"

#include "app/editor_app.hpp"
#include "app/editor_bridge.hpp"
#include "core/command_registry.hpp"
#include "core/config.hpp"
#include "core/config_plugins.hpp"
#include "core/files.hpp"
#include "core/ipc.hpp"
#include "core/signals.hpp"
#include "core/signals_sources.hpp"
#include "mcp/mcp_server.hpp"
#include "mcp/tool_registry.hpp"
#include "panels/panel_model.hpp"
#include "workspace/explorer.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <format>
#include <thread>

namespace ed {

namespace {

Rid make(const std::string& xml) { return Rwidget_create_from_xml(xml.c_str(), xml.size()); }

// a tone of the registry -> the theme's class (Cupertino colours in every theme)
const char* tone_class(const std::string& tone, const char* fallback) {
	if (tone == "amber") return "t-amber";
	if (tone == "red") return "t-red";
	if (tone == "emerald") return "t-emerald";
	if (tone == "cyan" || tone == "accent") return "t-cyan";
	if (tone == "violet") return "t-violet";
	if (tone == "dim") return "dim";
	if (tone == "muted") return "muted";
	return fallback;
}

const char* state_class(panels::ItemState state) {
	switch (state) {
	case panels::ItemState::Attention: return "t-amber";
	case panels::ItemState::Error: return "t-red";
	case panels::ItemState::Running: return "t-cyan";
	case panels::ItemState::Done: return "t-emerald";
	case panels::ItemState::Idle: return "dim";
	}
	return "dim";
}

const char* state_glyph(panels::ItemState state) {
	switch (state) {
	case panels::ItemState::Attention: return "\xE2\x97\x86"; // ◆
	case panels::ItemState::Error: return "\xE2\x9C\x95";     // ✕
	case panels::ItemState::Running: return "\xE2\x97\x8F";   // ●
	case panels::ItemState::Done: return "\xE2\x9C\x93";      // ✓
	case panels::ItemState::Idle: return "\xE2\x97\x8B";      // ○
	}
	return "\xE2\x97\x8B";
}

std::string upper(std::string text) {
	std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
	return text;
}

// EDITOR_RUN splits its list at commas: "%2C" stands for one in a JSON argument
std::string unescape(std::string text) {
	for (size_t at; (at = text.find("%2C")) != std::string::npos;) text.replace(at, 3, ",");
	return text;
}

std::vector<std::string> split(const std::string& text, char sep) {
	std::vector<std::string> out;
	size_t start = 0;
	while (true) {
		const size_t at = text.find(sep, start);
		out.push_back(text.substr(start, at == std::string::npos ? std::string::npos : at - start));
		if (at == std::string::npos) break;
		start = at + 1;
	}
	return out;
}

Json parse_or_null(const std::string& text) {
	if (text.empty()) return Json();
	const auto v = Json::parse(unescape(text));
	return v ? *v : Json(unescape(text));
}

} // namespace

ContribUi::ContribUi(EditorApp& app) : Module(app) {}
ContribUi::~ContribUi() { *alive_ = false; }

void ContribUi::init() {
	status_left_ = Rwidget_find(app_.window(), "status.contrib.left");
	status_right_ = Rwidget_find(app_.window(), "status.contrib");
	title_ = Rwidget_find(app_.window(), "tb.contrib");
	listener_ = contrib::registry().subscribe([this] { schedule(); });
	signals_sources::install(app_);
	if (contrib::registry().size() > 0) schedule();
}

void ContribUi::shutdown() {
	*alive_ = false;
	contrib::registry().unsubscribe(listener_);
	signals_sources::uninstall();
}

void ContribUi::schedule() {
	if (pending_) return;
	pending_ = true;
	post_ui([this, alive = std::weak_ptr<bool>(alive_)] {
		if (const auto a = alive.lock(); !a || !*a) return;
		pending_ = false;
		redraw();
	});
}

void ContribUi::redraw() {
	const contrib::Registry& r = contrib::registry();
	std::vector<const contrib::Item*> left, right;
	for (const contrib::Item* i : r.items(contrib::Place::Status)) (i->align == "left" ? left : right).push_back(i);
	drawn_status_.clear();
	drawn_title_.clear();
	// the left and the right ones share one bindings list: both drawn into it
	status_bindings_.clear();
	draw_bar(contrib::Place::Status, status_left_, left, status_bindings_);
	draw_bar(contrib::Place::Status, status_right_, right, status_bindings_);
	title_bindings_.clear();
	draw_bar(contrib::Place::Title, title_, r.items(contrib::Place::Title), title_bindings_);
	sync_sections();
	Rwindow_request_redraw(app_.window());
}

Rid ContribUi::icon_texture(const std::string& icon) {
	if (icon.empty()) return R_INVALID_ID;
	// a built-in name: ui/icons/<name>.svg
	if (icon.find('/') == std::string::npos && icon.find('\\') == std::string::npos && icon.find('.') == std::string::npos)
		return app_.icons().get(icon);
	if (const auto it = textures_.find(icon); it != textures_.end()) return it->second;
	Rid texture = R_INVALID_ID;
	if (icon.ends_with(".svg")) {
		std::string svg;
		if (files::read(icon, svg)) texture = Rtexture_create_from_svg(svg.data(), svg.size(), 2.0f);
	} else {
		std::error_code error;
		if (fs::exists(icon, error)) texture = Rtexture_create_from_file(icon.c_str());
	}
	textures_[icon] = texture; // a missing one is not looked for again
	return texture;
}

void ContribUi::draw_bar(contrib::Place place, Rid holder, const std::vector<const contrib::Item*>& items, std::deque<Binding>& bindings) {
	if (holder == R_INVALID_ID) return;
	Rwidget_clear_children(holder);
	const bool title = place == contrib::Place::Title;
	for (const contrib::Item* item : items) {
		// the status bar's items read as its own labels (11.5 pt, muted); the header's as its chips
		const std::string xml = title
			? R"(<Button Style="Flat" Slot.VAlign="Center"><HBox Spacing="5">
					<Image Name="i" TintText="true" Width="17" Height="17" Visibility="Collapsed" Slot.VAlign="Center"/>
					<Border Name="c" Class="chip" Padding="8,2" Visibility="Collapsed" Slot.VAlign="Center"><Label Name="l" FontSize="11" Wrap="false"/></Border>
				</HBox></Button>)"
			: R"(<Button Style="Flat" Slot.VAlign="Center"><HBox Spacing="4">
					<Image Name="i" TintText="true" Width="13" Height="13" Visibility="Collapsed" Slot.VAlign="Center"/>
					<Label Name="l" FontSize="11.5" Wrap="false" Slot.VAlign="Center"/>
				</HBox></Button>)";
		const Rid button = make(xml);
		if (button == R_INVALID_ID) continue;
		const Rid label = Rwidget_find(button, "l");
		set_text(label, item->text);
		set_class(label, tone_class(item->tone, title ? "dim" : "muted"), true);
		if (title) set_visible(Rwidget_find(button, "c"), !item->text.empty());
		else set_visible(label, !item->text.empty());
		if (const Rid texture = icon_texture(item->icon); texture != R_INVALID_ID) {
			const Rid img = Rwidget_find(button, "i");
			Rimage_set_texture(img, texture);
			// a picture of the plugin's own (.png): its colours; an svg: drawn in the text's colour
			Rimage_set_tint_text(img, item->icon.ends_with(".png") ? R_FALSE : R_TRUE);
			set_visible(img, true);
		}
		const std::string tip = item->tooltip.empty() ? item->text : item->tooltip;
		if (!tip.empty()) Rwidget_set_tooltip(button, tip.c_str());
		Rwidget_add_child(holder, button);
		Rslot_set_valign(button, R_VALIGN_CENTER);
		bindings.push_back({ this, place, item->owner, item->id, {}, {} });
		Rbutton_set_clicked_callback(button, &ContribUi::on_clicked, &bindings.back());
		(title ? drawn_title_ : drawn_status_).push_back(item->owner + "/" + item->id + " " + item->text);
	}
	set_visible(holder, !items.empty());
}

void ContribUi::sync_sections() {
	const contrib::Registry& r = contrib::registry();
	Explorer& ex = app_.explorer();
	// gone from the registry (or hidden by its owner): out of the sidebar
	for (auto it = sections_.begin(); it != sections_.end();) {
		const contrib::Item* item = r.find((*it)->owner, contrib::Place::Sidebar, (*it)->id);
		if (item && item->visible) {
			++it;
			continue;
		}
		ex.remove_section((*it)->layout_id);
		app_.commands().remove("contrib.toggle." + (*it)->layout_id);
		it = sections_.erase(it);
	}
	for (const contrib::Item* item : r.items(contrib::Place::Sidebar)) {
		Section* s = nullptr;
		for (auto& existing : sections_)
			if (existing->owner == item->owner && existing->id == item->id) s = existing.get();
		if (!s) {
			auto added = std::make_unique<Section>();
			added->owner = item->owner;
			added->id = item->id;
			added->layout_id = contrib::layout_id(item->owner, item->id);
			added->content = make(R"(<ScrollBox Slot.Fill="1" Slot.Padding="4,0"><VBox Name="list" Spacing="2" Slot.Padding="0,0,0,6"/></ScrollBox>)");
			if (added->content == R_INVALID_ID) continue;
			added->list = Rwidget_find(added->content, "list");
			// the header's click: collapse / expand (a hidden section: shown again)
			const std::string toggle = "contrib.toggle." + added->layout_id;
			const std::string layout = added->layout_id;
			app_.commands().add(toggle, "", "", [this, layout] {
				Explorer& e = app_.explorer();
				if (!e.panel_shown(layout)) e.set_panel_hidden(layout, false);
				else e.set_section_collapsed(layout, !e.section_collapsed(layout));
			});
			ex.add_section(added->layout_id, upper(item->title), added->content, toggle);
			sections_.push_back(std::move(added));
			s = sections_.back().get();
		}
		draw_section(*s, *item);
	}
}

void ContribUi::draw_section(Section& s, const contrib::Item& item) {
	const std::string drawn = contrib::to_json(item).dump();
	if (drawn == s.drawn || s.list == R_INVALID_ID) return;
	s.drawn = drawn;
	Rwidget_clear_children(s.list);
	s.bindings.clear();
	const panels::PanelState st = item.panel.is_null() ? panels::PanelState{} : panels::parse_panel(item.panel.dump());
	auto note = [&](const std::string& text, const char* cls) {
		const Rid l = make(R"(<Label Wrap="true" FontSize="12" Slot.Padding="8,4"/>)");
		set_text(l, text);
		set_class(l, cls, true);
		Rwidget_add_child(s.list, l);
	};
	if (item.panel.is_null() || st.status == panels::PanelState::Status::Missing) {
		note(item.text.empty() ? std::string("Nothing here yet.") : item.text, "muted");
		app_.explorer().set_section_count(s.layout_id, "");
		return;
	}
	if (st.status == panels::PanelState::Status::Invalid) {
		note("Cannot read the section: " + st.error, "t-red");
		return;
	}
	if (!item.text.empty()) note(item.text, "muted");
	if (st.items.empty()) note("Nothing here.", "muted");
	for (const panels::Item& it : st.items) {
		const Rid row = make(R"(<Button Style="Flat" Slot.HAlign="Fill">
				<HBox Spacing="6">
					<Label Name="g" Width="14" Slot.VAlign="Top"/>
					<VBox Slot.Fill="1" Spacing="1">
						<Label Name="l" Wrap="true"/>
						<Label Name="s" Class="dim" FontSize="11" Wrap="true"/>
					</VBox>
					<Label Name="d" Class="dim" FontSize="11" Slot.VAlign="Top"/>
				</HBox>
			</Button>)");
		if (row == R_INVALID_ID) continue;
		const Rid glyph = Rwidget_find(row, "g");
		set_text(glyph, state_glyph(it.state));
		set_class(glyph, state_class(it.state), true);
		set_text(Rwidget_find(row, "l"), it.label);
		set_text(Rwidget_find(row, "s"), it.subtitle);
		set_visible(Rwidget_find(row, "s"), !it.subtitle.empty());
		set_text(Rwidget_find(row, "d"), it.detail);
		const std::string tip = it.message.empty() ? it.label : it.label + "\n" + it.message;
		Rwidget_set_tooltip(row, tip.c_str());
		Rwidget_add_child(s.list, row);
		s.bindings.push_back({ this, contrib::Place::Sidebar, item.owner, item.id, it.id, {} });
		Rbutton_set_clicked_callback(row, &ContribUi::on_clicked, &s.bindings.back());
		if (it.actions.empty()) continue;
		const Rid actions = make(R"(<WrapBox Spacing="4" Slot.Padding="24,0,6,4"/>)");
		Rwidget_add_child(s.list, actions);
		for (const panels::ItemAction& a : it.actions) {
			const Rid b = make(R"(<Button Style="Flat"/>)");
			Rbutton_set_text(b, a.label.c_str());
			set_class(b, "t-cyan", true);
			Rwidget_add_child(actions, b);
			s.bindings.push_back({ this, contrib::Place::Sidebar, item.owner, item.id, it.id, a.id });
			Rbutton_set_clicked_callback(b, &ContribUi::on_clicked, &s.bindings.back());
		}
	}
	const std::string count = item.panel["count"].is_string() ? item.panel["count"].as_string()
		: st.items.empty()                                     ? std::string()
		: st.attention() > 0                                   ? std::format("{} \xC2\xB7 {}", st.items.size(), st.attention())
															   : std::to_string(st.items.size());
	app_.explorer().set_section_count(s.layout_id, count);
}

void ContribUi::on_clicked(Rid, void* user_data) {
	const Binding b = *static_cast<const Binding*>(user_data);
	// after the click's own event (the command may redraw what holds the binding)
	post_ui([b, alive = std::weak_ptr<bool>(b.self->alive_)] {
		if (const auto a = alive.lock(); a && *a) b.self->clicked(b);
	});
}

void ContribUi::clicked(const Binding& b) {
	const contrib::Item* item = contrib::registry().find(b.owner, b.place, b.id);
	if (!item) return;
	std::string command = item->command;
	Json args = item->args;
	if (b.place == contrib::Place::Sidebar) {
		// an item's own command / args win over the section's ({ section, item[, action] })
		for (const Json& raw : item->panel["items"].items()) {
			if (raw["id"].as_string() != b.item) continue;
			if (raw["command"].is_string() && b.action.empty()) {
				command = raw["command"].as_string();
				args = raw["args"];
			}
		}
		if (args.is_null() || !args.is_object()) {
			Json a = Json::object({ { "section", item->id }, { "item", b.item } });
			if (!b.action.empty()) a.set("action", b.action);
			if (!item->args.is_null() && command == item->command) a.set("args", item->args);
			args = std::move(a);
		}
	}
	if (command.empty()) return;
	const std::string label = item->title.empty() ? item->text : item->title;
	app_.commands().execute_async(command, args, [this, alive = std::weak_ptr<bool>(alive_), b, command, label](const Json& result, const std::string& error) {
		if (const auto a = alive.lock(); !a || !*a) return;
		if (!error.empty()) app_.status("{}: {}", label, error);
		std::fprintf(stderr, "[test] contrib:click %s/%s -> %s %s\n", b.owner.c_str(), b.id.c_str(), command.c_str(),
			error.empty() ? result.dump().c_str() : ("error: " + error).c_str());
	});
}

void ContribUi::dump() const {
	std::fprintf(stderr, "contrib:dump %s\n", contrib::registry().dump().dump().c_str());
	for (const std::string& s : drawn_status_) std::fprintf(stderr, "contrib:dump drawn status %s\n", s.c_str());
	for (const std::string& s : drawn_title_) std::fprintf(stderr, "contrib:dump drawn title %s\n", s.c_str());
	const Explorer& ex = app_.explorer();
	const std::vector<std::string> order = ex.layout().arrange(ex.panel_ids());
	for (const auto& s : sections_) {
		const auto at = std::find(order.begin(), order.end(), s->layout_id);
		std::fprintf(stderr, "contrib:dump drawn sidebar %s shown=%d at=%d title=%s rows=%d\n", s->layout_id.c_str(), ex.panel_shown(s->layout_id) ? 1 : 0,
			at == order.end() ? -1 : static_cast<int>(at - order.begin()), ex.panel_title(s->layout_id).c_str(),
			s->list == R_INVALID_ID ? 0 : Rwidget_get_child_count(s->list));
	}
	std::string ids;
	for (const std::string& id : order) ids += (ids.empty() ? "" : ",") + id;
	std::fprintf(stderr, "contrib:dump sidebar order %s\n", ids.c_str());
}

bool ContribUi::test(const std::string& command) {
	if (command.starts_with("contrib:add-status:") || command.starts_with("contrib:add-title:")) {
		const bool status = command.starts_with("contrib:add-status:");
		const std::vector<std::string> f = split(command.substr(status ? 19 : 18), '|');
		auto at = [&](size_t i) { return i < f.size() ? f[i] : std::string(); };
		Json j = Json::object({ { "id", at(1) }, { "text", at(2) }, { "tooltip", at(3) }, { "icon", at(4) }, { "command", at(5) } });
		if (!at(6).empty()) j.set("args", parse_or_null(at(6)));
		if (!at(7).empty()) j.set(status ? "align" : "tone", at(7));
		if (!at(8).empty()) j.set("tone", at(8));
		contrib::Item item;
		std::string error;
		if (!contrib::from_json(at(0), status ? contrib::Place::Status : contrib::Place::Title, j, item, error) ||
			!contrib::registry().set(std::move(item), &error))
			std::fprintf(stderr, "[test] contrib: %s\n", error.c_str());
		return true;
	}
	if (command.starts_with("contrib:add-sidebar:")) {
		const std::vector<std::string> f = split(command.substr(20), '|');
		auto at = [&](size_t i) { return i < f.size() ? f[i] : std::string(); };
		Json panel;
		if (at(3).starts_with("@")) {
			std::string text;
			if (files::read(at(3).substr(1), text))
				if (const auto v = Json::parse(text)) panel = *v;
		} else if (!at(3).empty()) {
			panel = parse_or_null(at(3));
		}
		Json j = Json::object({ { "id", at(1) }, { "title", at(2) }, { "panel", panel }, { "command", at(4) } });
		contrib::Item item;
		std::string error;
		if (!contrib::from_json(at(0), contrib::Place::Sidebar, j, item, error) || !contrib::registry().set(std::move(item), &error))
			std::fprintf(stderr, "[test] contrib: %s\n", error.c_str());
		return true;
	}
	if (command.starts_with("contrib:remove:")) {
		const std::vector<std::string> f = split(command.substr(15), '|');
		contrib::Place place;
		if (f.size() >= 3 && contrib::place_from(f[1], place)) contrib::registry().remove(f[0], place, f[2]);
		else std::fprintf(stderr, "[test] contrib:remove %s: %zu items\n", f[0].c_str(), contrib::registry().remove_owner(f[0]));
		return true;
	}
	if (command.starts_with("contrib:click:")) {
		const std::vector<std::string> f = split(command.substr(14), '|');
		contrib::Place place;
		if (f.size() >= 3 && contrib::place_from(f[0], place)) clicked({ this, place, f[1], f[2], f.size() > 3 ? f[3] : std::string(), f.size() > 4 ? f[4] : std::string() });
		return true;
	}
	if (command == "contrib:dump") {
		redraw(); // what is drawn now (a change posted a moment ago included)
		dump();
		return true;
	}
	if (command == "contrib:signals") { // every signal of the bus from here on, printed
		signals::subscribe([](const signals::Signal& s) {
			std::string vars;
			for (const auto& [k, v] : s.vars) vars += " " + k + "=" + v;
			std::fprintf(stderr, "[test] signal %s dir=%s%s\n", s.kind.c_str(), s.dir.c_str(), vars.c_str());
		});
		return true;
	}
	if (command.starts_with("cmd:add-echo:")) { // a command with args and a result: its args back, with who it is
		const std::string id = command.substr(13);
		app_.commands().add_ex(id, "Test: Echo", "", [id](const Json& args) {
			return Json::object({ { "command", id }, { "args", args } });
		});
		return true;
	}
	if (command.starts_with("cmd:exec:")) {
		const std::string rest = command.substr(9);
		const size_t colon = rest.find(':');
		const std::string id = rest.substr(0, colon);
		const Json args = colon == std::string::npos ? Json::object() : parse_or_null(rest.substr(colon + 1));
		app_.commands().execute_async(id, args, [id](const Json& result, const std::string& error) {
			std::fprintf(stderr, "[test] cmd:exec %s -> %s\n", id.c_str(), error.empty() ? result.dump().c_str() : ("error: " + error).c_str());
		}, 60.0);
		return true;
	}
	if (command.starts_with("mcp:add-echo:")) { // a run-time tool (as a plugin's): its arguments back
		mcp::Tool t;
		t.name = command.substr(13);
		t.owner = "odin.test";
		t.definition = Json::object({ { "name", t.name }, { "description", "Test: answers its arguments" },
			{ "inputSchema", Json::object({ { "type", "object" }, { "properties", Json::object({ { "text", Json::object({ { "type", "string" } }) } }) } }) } });
		t.handler = [name = t.name](const Json& arguments, const Json& context, mcp::ToolReply reply) {
			reply(Json::object({ { "text", name + " got " + arguments.dump() + (context["session"].is_string() ? " from " + context["session"].as_string() : std::string()) } }));
		};
		std::string error;
		if (!mcp::editor_tools().add(std::move(t), &error)) std::fprintf(stderr, "[test] mcp:add-echo: %s\n", error.c_str());
		return true;
	}
	// Settings › Plugins: schema:<id>|<name>|@<file> (the manifest's [settings] as JSON, what the plugin
	// manager registers), set:<id>|<key>|<json value>, dump
	if (command.starts_with("settings-plugins:")) {
		const std::string rest = command.substr(17);
		auto three = [](const std::string& text, std::string& a, std::string& b, std::string& c) {
			const size_t i = text.find('|'), j = i == std::string::npos ? i : text.find('|', i + 1);
			if (j == std::string::npos) return false;
			a = text.substr(0, i);
			b = text.substr(i + 1, j - i - 1);
			c = text.substr(j + 1);
			return true;
		};
		std::string a, b, c;
		if (rest.starts_with("schema:") && three(rest.substr(7), a, b, c)) {
			if (c.starts_with("@")) files::read(c.substr(1), c);
			const auto v = Json::parse(unescape(c));
			Settings::set_plugin_schemas(a, v ? *v : Json::object(), b);
		} else if (rest.starts_with("set:") && three(rest.substr(4), a, b, c)) {
			const auto v = Json::parse(unescape(c));
			std::string error;
			const bool ok = app_.config().set_plugin_setting(a, b, v ? *v : Json(c), &error);
			std::fprintf(stderr, "[test] settings-plugins:set %s %s\n", ok ? "ok" : "error:", error.c_str());
		} else if (rest == "dump") {
			const Config& cfg = app_.config();
			std::fprintf(stderr, "settings-plugins:dump index=%s\n", cfg.plugins_index.c_str());
			for (const plugin_settings::Schema& s : plugin_settings::all())
				std::fprintf(stderr, "settings-plugins:dump %s fields=%zu values=%s\n", s.id.c_str(), s.fields.size(), cfg.plugin_settings(s.id).dump().c_str());
		}
		return true;
	}
	if (command.starts_with("mcp:remove:")) {
		mcp::editor_tools().remove(command.substr(11));
		return true;
	}
	if (command == "mcp:tools" || command.starts_with("mcp:call:")) {
		// the --mcp server's own code, against this editor over its IPC endpoint, on a worker (the
		// bridge answers on the UI thread, which this frame must not hold)
		const std::string endpoint = app_.bridge().endpoint();
		std::string call;
		if (command.starts_with("mcp:call:")) {
			const std::string rest = command.substr(9);
			const size_t colon = rest.find(':');
			const Json args = colon == std::string::npos ? Json::object() : parse_or_null(rest.substr(colon + 1));
			call = Json::object({ { "jsonrpc", "2.0" }, { "id", 2 }, { "method", "tools/call" },
				{ "params", Json::object({ { "name", rest.substr(0, colon) }, { "arguments", args } }) } }).dump();
		}
		std::thread([endpoint, call] {
			class Link final : public mcp::EditorLink {
			public:
				explicit Link(std::string e) : client_(std::move(e)) {}
				std::optional<Json> call(const std::string& method, const Json& params, std::string& error) override {
					return client_.call(method, params, error);
				}
			private:
				ipc::Client client_;
			} link(endpoint);
			mcp::Server server(link, "mcp-test", {});
			if (call.empty()) {
				const auto out = server.handle(R"({"jsonrpc":"2.0","id":1,"method":"tools/list"})");
				const auto v = out ? Json::parse(*out) : std::nullopt;
				std::string names;
				size_t n = 0;
				if (v)
					for (const Json& t : (*v)["result"]["tools"].items()) {
						++n;
						names += (names.empty() ? "" : " ") + t["name"].as_string();
					}
				std::fprintf(stderr, "[test] mcp:tools %zu: %s\n", n, names.c_str());
			} else {
				const auto out = server.handle(call);
				std::fprintf(stderr, "[test] mcp:call %s\n", out ? out->c_str() : "(none)");
			}
		}).detach();
		return true;
	}
	return false;
}

} // namespace ed
