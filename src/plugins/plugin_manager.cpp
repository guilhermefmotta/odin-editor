#include "plugins/plugin_manager.hpp"

#include "account/http.hpp"
#include "app/editor_app.hpp"
#include "core/appearance.hpp"
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/raven.hpp"
#include "core/signals.hpp"
#include "core/theme_library.hpp"
#include "core/theme_xml.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"
#include "core/vscode_theme.hpp"
#include "debug/debugger.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "engine/engine_catalog.hpp"
#include "features/palette.hpp"
#include "lsp/lsp_manager.hpp"
#include "plugins/host_client.hpp"
#include "plugins/native_hub.hpp"
#include "plugins/plugin_ai.hpp"
#include "plugins/plugin_browse.hpp"
#include "plugins/plugin_consent.hpp"
#include "plugins/plugin_contrib.hpp"
#include "plugins/plugin_manager_modal.hpp"
#include "plugins/plugin_market.hpp"
#include "plugins/plugin_snippets.hpp"
#include "remote/host.hpp"
#include "routines/routine_center.hpp"
#include "run/run_center.hpp"
#include "team/team.hpp"
#include "team/teammate.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cstdio>
#include <ctime>
#include <format>
#include <utility>

namespace ed {

namespace {

constexpr const char* kSkillMark = ".odin-plugin"; // a skill folder in <config>/skills a plugin put there (its id inside)

fs::path skills_dir() { return files::config_dir() / "skills"; }
fs::path cache_dir(const std::string& id) { return files::config_dir() / "plugins" / ".cache" / id; }

std::string join(const std::vector<std::string>& list, std::string_view sep = ", ") {
	std::string out;
	for (const std::string& s : list) out += (out.empty() ? "" : std::string(sep)) + s;
	return out;
}

plugins::MarketPaths market_paths(const plugins::Store& store) {
	plugins::MarketPaths p;
	p.store = store.root();
	return p;
}

// the theme editor.toml names ("System": the light or dark one it stands for)
std::string theme_in_use(const Config& c) { return appearance::resolve_theme(c.theme, c.theme_light, c.theme_dark); }

// a skill folder's owner (the id in its mark; "" not a plugin's)
std::string skill_owner(const fs::path& dir) {
	std::string text;
	if (!files::read(dir / kSkillMark, text)) return {};
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' ')) text.pop_back();
	return text;
}

} // namespace

PluginManager::PluginManager(EditorApp& app) : Module(app) {
	store_ = std::make_unique<plugins::Store>(files::config_dir() / "plugins");
}

PluginManager::~PluginManager() { *alive_ = false; }

void PluginManager::init() {
	modal_ = std::make_unique<PluginsModal>(app_, *this);
	consent_ = std::make_unique<plugins::ConsentSheet>(app_);
	app_.commands().add("plugins.open", "Plugins\xE2\x80\xA6", "", [this] { open(); });
	app_.commands().add("plugins.install_file", "Plugins: Install from File\xE2\x80\xA6", "", [this] { install_from_file(); });
	app_.commands().add("plugins.install_url", "Plugins: Install from URL\xE2\x80\xA6", "", [this] { install_from_url(); });
	app_.commands().add("snippets.insert", "Insert Snippet\xE2\x80\xA6", "", [this] { app_.palette().open(">Snippet: "); },
		[this] { return !snippet_commands_.empty() && app_.docs().current() != nullptr; });

	// skill copies of plugins no longer enabled (an editor that closed before it could remove them)
	{
		std::error_code ec;
		for (fs::directory_iterator it(skills_dir(), ec), end; !ec && it != end; it.increment(ec)) {
			const std::string owner = skill_owner(it->path());
			if (owner.empty()) continue;
			const plugins::PluginState* s = store_->state_of(owner);
			if (!s || !s->enabled || !revoked(owner).empty()) {
				std::error_code e2;
				fs::remove_all(it->path(), e2);
			}
		}
	}

	// before the plugin host's own listener: a plugin an event starts gets that event too
	signal_id_ = signals::subscribe([this](const signals::Signal& s) {
		if (s.kind.empty() || s.kind == signals::kActivityChanged) return;
		// what a plugin would not be told does not start it either (host_client.hpp)
		activation_event("onEvent:" + s.kind, [&s](const plugins::Installed& p) {
			if (s.kind.starts_with("session_")) return std::find(p.state.granted.begin(), p.state.granted.end(), "ai:sessions") != p.state.granted.end();
			if (s.kind == signals::kConfigChanged) return s.get("config.section") == "plugins." + p.manifest.id;
			return true;
		});
	});
	plugins::HostClient& host = this->host();
	host.on_develop([this](const plugins::Installed& p) { apply_dev(p); });
	host.on_state([this] {
		if (modal_) modal_->refresh();
	});
	host.init();
	plugins::AiCenter::of(app_).init(); // after it: the ai.* handlers
	app_.plugin_browse().open_host = [this] { modal_->browse(); };
	app_.plugin_browse().on_changed = [this](const std::string& id) { sync(id); };
	follow_workspace();
	apply_all();
	app_.docs().on_opened([this, alive = std::weak_ptr<bool>(alive_)](Document& doc) {
		const auto a = alive.lock();
		if (a && *a) language_event(doc);
	});
	app_.workspace().on_changed([this](bool) {
		read_recommendations();
		follow_workspace();
		activation_event("workspaceContains");
	});
	read_recommendations();
	start_events();
}

void PluginManager::shutdown() {
	*alive_ = false;
	if (signal_id_ >= 0) signals::unsubscribe(signal_id_);
	signal_id_ = -1;
	machine_timer_.cancel();
	plugins::native_hub(app_).shutdown();
}

plugins::HostClient& PluginManager::host() const { return plugins::HostClient::of(app_); }

std::vector<plugins::Installed> PluginManager::list() const {
	std::vector<plugins::Installed> out = store_->list();
	std::erase_if(out, [this](const plugins::Installed& p) { return dev_.contains(p.manifest.id); });
	for (const auto& [id, p] : dev_) out.push_back(p);
	return out;
}

std::optional<plugins::Installed> PluginManager::installed(const std::string& id) const {
	if (const auto it = dev_.find(id); it != dev_.end()) return it->second;
	return store_->installed(id);
}

std::string PluginManager::revoked(const std::string& id) const {
	return dev_.contains(id) ? std::string() : plugins::revoked_reason(id, market_paths(*store_));
}

const PluginManager::Applied* PluginManager::applied(const std::string& id) const {
	const auto it = applied_.find(id);
	return it == applied_.end() ? nullptr : &it->second;
}

// ---------------------------------------------------------------------------
//  applying / removing
// ---------------------------------------------------------------------------

void PluginManager::apply_all() {
	for (const plugins::Installed& p : store_->list()) {
		if (p.state.enabled && p.error.empty() && !dev_.contains(p.manifest.id) && revoked(p.manifest.id).empty()) apply(p);
	}
	refresh_bots();
	refresh_loaders();
}

void PluginManager::apply(const plugins::Installed& p) {
	if (applied_.contains(p.manifest.id)) remove(p.manifest.id);
	Applied a;
	a.id = p.manifest.id;
	a.name = p.manifest.name;
	a.dir = p.dir;
	apply_themes(p, a);
	apply_snippets(p, a);
	apply_commands(p, a);    // before the keybindings: a plugin may give its own commands keys
	apply_keybindings(p, a);
	apply_engines(p, a);
	apply_skills(p, a);
	apply_live(p, a);
	apply_settings(p);
	plugins::native_hub(app_).load_languages(a.id, p.dir, p.manifest.contributes.languages, a.warnings);
	// bots: read here, handed to the team together (refresh_bots)
	for (const std::string& pattern : p.manifest.contributes.bots) {
		for (const fs::path& file : plugins::expand(p.dir, pattern)) {
			std::string text;
			if (!files::read(file, text)) continue;
			auto t = team::parse_markdown(text);
			if (!t) {
				a.warnings.push_back(std::format("{} is not a bot definition", files::generic(file.filename())));
				continue;
			}
			if (t->id.empty()) t->id = team::make_id(t->name);
			if (t->id.empty()) continue;
			a.bots.push_back(t->id);
		}
	}
	for (const std::string& w : check_files(p.manifest, p.dir)) a.warnings.push_back(w);
	for (const std::string& w : a.warnings) log::warn("plugin " + a.id + ": " + w);
	lsp_changed_.insert(lsp_changed_.end(), a.lsp.begin(), a.lsp.end());
	installed_[a.id] = p;
	applied_[a.id] = std::move(a);
}

void PluginManager::remove(const std::string& id) {
	const auto it = applied_.find(id);
	if (it == applied_.end()) return;
	Applied a = std::move(it->second);
	applied_.erase(it);
	installed_.erase(id);
	lsp_changed_.insert(lsp_changed_.end(), a.lsp.begin(), a.lsp.end());
	host().unload(id); // its code, the items and tools it registered
	plugins::native_hub(app_).stop_native(id);
	plugins::native_hub(app_).unload_languages(id);
	Settings::remove_plugin_schemas(id);
	// themes: out of the list; the one in use gives way to the default (and is back when the plugin is)
	const std::vector<std::string> gone = themes::remove_owned(id);
	if (std::find(gone.begin(), gone.end(), theme_in_use(app_.config())) != gone.end())
		app_.use_theme(appearance::system_prefers_dark() ? "MidnightCupertino" : "CupertinoLight"); // the choice stays in editor.toml
	for (const std::string& cmd : a.commands) app_.commands().remove(cmd);
	for (const std::string& cmd : a.snippets) {
		app_.commands().remove(cmd);
		snippet_commands_.erase(cmd);
	}
	// keybindings: the command's own keys again
	for (const std::string& cmd : a.keybound) {
		const auto from = keys_from_.find(cmd);
		if (from == keys_from_.end() || from->second.first != id) continue;
		keys_from_.erase(from);
		const auto before = keys_before_.find(cmd);
		const std::string keys = before == keys_before_.end() ? std::string() : before->second;
		if (before != keys_before_.end()) keys_before_.erase(before);
		app_.commands().set_default_keys(cmd, keys); // (one of its own is gone with it)
	}
	// engines
	for (const std::string& e : a.engines) {
		engine::Registry& r = engine::Registry::get();
		if (r.default_id() == e) r.set_default("claude");
		r.remove(e);
	}
	// skills: the copies it made
	for (const std::string& name : a.skills) {
		const fs::path dir = skills_dir() / name;
		if (skill_owner(dir) != id) continue;
		std::error_code ec;
		fs::remove_all(dir, ec);
	}
	plugins::clear_live(id);
}

void PluginManager::apply_themes(const plugins::Installed& p, Applied& a) {
	namespace vt = vscode_theme;
	for (const std::string& pattern : p.manifest.contributes.themes) {
		const std::vector<fs::path> found = plugins::expand(p.dir, pattern);
		if (found.empty()) a.warnings.push_back(std::format("themes: nothing matches {}", pattern));
		for (const fs::path& file : found) {
			std::string error;
			fs::path xml = file;
			const std::string ext = file.extension().string();
			if (ext == ".json" || ext == ".jsonc") {
				// a VS Code theme: converted as Settings › Appearance › Import Theme File… converts it
				std::string text;
				if (!files::read(file, text)) continue;
				const fs::path base = file.parent_path();
				const vt::Loader loader = [base](const std::string& rel) -> std::optional<std::string> {
					if (!plugins::safe_relative(rel)) return std::nullopt;
					std::string out;
					if (!files::read(base / rel, out)) return std::nullopt;
					return out;
				};
				const auto theme = vt::load(text, files::generic(file.filename()), loader, &error);
				if (!theme) {
					a.warnings.push_back(std::format("{}: {}", files::generic(file.filename()), error.empty() ? "not a VS Code theme" : error));
					continue;
				}
				std::string stem = file.stem().string();
				if (stem.ends_with("-color-theme")) stem.resize(stem.size() - 12);
				vt::Meta meta;
				meta.title = theme->name.empty() ? stem : theme->name;
				meta.author = p.manifest.publisher;
				meta.license = p.manifest.license;
				meta.source = "plugin:" + p.manifest.id;
				theme_xml::Palette palette = vt::convert(*theme, meta);
				palette.generated = std::format("From the plugin {} ({}): a VS Code theme on the macOS-style shapes of every theme.", p.manifest.name, p.manifest.id);
				xml = cache_dir(p.manifest.id) / "themes" / (palette.name + ".xml");
				std::error_code ec;
				fs::create_directories(xml.parent_path(), ec);
				if (!files::write(xml, theme_xml::render(palette))) {
					a.warnings.push_back("cannot write " + files::generic(xml));
					continue;
				}
			} else if (ext != ".xml") {
				a.warnings.push_back(std::format("{}: a theme is an Odin theme .xml or a VS Code theme .json", files::generic(file.filename())));
				continue;
			}
			if (auto name = themes::add_owned(xml, p.manifest.id, &error)) a.themes.push_back(*name);
			else a.warnings.push_back(error);
		}
	}
	// the theme chosen in Settings is one of them: in use now that it is loaded (startup, an update, enabled again)
	if (std::find(a.themes.begin(), a.themes.end(), theme_in_use(app_.config())) != a.themes.end()) app_.use_theme(app_.config().theme);
}

void PluginManager::apply_snippets(const plugins::Installed& p, Applied& a) {
	int n = 0;
	for (const plugins::SnippetFile& file : p.manifest.contributes.snippets) {
		std::string text, error;
		const fs::path path = p.dir / fs::path(file.path);
		if (!files::read(path, text)) {
			a.warnings.push_back("snippets: cannot read " + file.path);
			continue;
		}
		const std::vector<plugins::Snippet> list = plugins::parse_snippets(text, file.language, &error);
		if (!error.empty()) a.warnings.push_back(file.path + ": " + error);
		for (const plugins::Snippet& s : list) {
			const std::string id = std::format("snippet.{}.{}", p.manifest.id, n++);
			const std::string prefix = s.prefixes.empty() ? std::string() : "  " + s.prefixes.front();
			snippet_commands_[id] = SnippetCommand{ p.manifest.id, s.languages, s.body };
			app_.commands().add(id, "Snippet: " + s.name + prefix, "", [this, id] { insert_snippet(id); }, [this, id] {
				const auto it = snippet_commands_.find(id);
				const Document* doc = app_.docs().current();
				if (it == snippet_commands_.end() || !doc) return false;
				return plugins::snippet_language_matches(it->second.languages, doc->language(), doc->path().extension().string());
			});
			a.snippets.push_back(id);
		}
	}
}

void PluginManager::insert_snippet(const std::string& command_id) {
	const auto it = snippet_commands_.find(command_id);
	Document* doc = app_.docs().current();
	if (it == snippet_commands_.end() || !doc) return;
	TextRange range;
	const bool selected = doc->selection(range);
	const TextPos start = selected ? std::min(range.from, range.to) : doc->cursor();
	const std::string selected_text = selected ? doc->selected_text() : std::string();
	const std::string line(start.line < doc->line_count() ? doc->line(start.line) : std::string_view());
	const fs::path path = doc->path();
	const auto variable = [&](std::string_view name) -> std::string {
		if (name == "TM_FILENAME") return path.filename().string();
		if (name == "TM_FILENAME_BASE") return path.stem().string();
		if (name == "TM_DIRECTORY") return files::generic(path.parent_path());
		if (name == "TM_FILEPATH") return files::generic(path);
		if (name == "TM_SELECTED_TEXT" || name == "SELECTION") return selected_text;
		if (name == "TM_CURRENT_LINE") return line;
		if (name == "TM_LINE_NUMBER") return std::to_string(start.line + 1);
		const std::time_t now = std::time(nullptr);
		std::tm tm{};
#ifdef _WIN32
		localtime_s(&tm, &now);
#else
		localtime_r(&now, &tm);
#endif
		if (name == "CURRENT_YEAR") return std::format("{:04}", tm.tm_year + 1900);
		if (name == "CURRENT_MONTH") return std::format("{:02}", tm.tm_mon + 1);
		if (name == "CURRENT_DATE") return std::format("{:02}", tm.tm_mday);
		if (name == "CURRENT_HOUR") return std::format("{:02}", tm.tm_hour);
		if (name == "CURRENT_MINUTE") return std::format("{:02}", tm.tm_min);
		return {};
	};
	size_t lead = 0;
	while (lead < line.size() && (line[lead] == ' ' || line[lead] == '\t')) ++lead;
	plugins::Expansion e = plugins::indent_snippet(plugins::expand_snippet(it->second.body, variable), std::string_view(line).substr(0, lead));
	doc->insert(e.text);
	// the caret where the snippet says
	TextPos caret = start;
	for (size_t i = 0; i < e.caret && i < e.text.size(); ++i) {
		if (e.text[i] == '\n') {
			++caret.line;
			caret.column = 0;
		} else {
			++caret.column;
		}
	}
	doc->set_cursor(caret);
	doc->focus();
}

void PluginManager::apply_commands(const plugins::Installed& p, Applied& a) {
	const std::string plugin = p.manifest.id;
	for (const plugins::CommandDecl& d : p.manifest.contributes.commands) {
		std::string keys;
		for (const plugins::Keybinding& b : p.manifest.contributes.keybindings)
			if (b.command == d.id) keys = b.keys;
		const std::string when = d.when;
		const std::string cmd = d.id;
		app_.commands().add_async(cmd, d.title, keys, [this, plugin, cmd](const Json& args, CommandRegistry::Done done) { run_command(plugin, cmd, args, std::move(done)); }, [this, plugin, when] {
			return applied_.contains(plugin) && plugins::when_holds(when, [this](std::string_view g) { return workspace_contains(g); });
		});
		if (!keys.empty()) {
			keys_from_[cmd] = { plugin, keys };
			a.keybound.push_back(cmd);
		}
		a.commands.push_back(cmd);
	}
}

void PluginManager::apply_keybindings(const plugins::Installed& p, Applied& a) {
	for (const plugins::Keybinding& b : p.manifest.contributes.keybindings) {
		if (std::find(a.commands.begin(), a.commands.end(), b.command) != a.commands.end()) continue; // its own: given at add
		const Command* c = app_.commands().find(b.command);
		if (!c || c->title.empty()) {
			a.warnings.push_back(std::format("keybinding {}: no command {}", b.keys, b.command));
			continue;
		}
		if (const auto from = keys_from_.find(b.command); from != keys_from_.end() && from->second.first != p.manifest.id) {
			a.warnings.push_back(std::format("keybinding {}: {} has keys from {} already", b.keys, b.command, from->second.first));
			continue;
		}
		if (!keys_before_.contains(b.command)) keys_before_[b.command] = c->default_keys;
		app_.commands().set_default_keys(b.command, b.keys);
		keys_from_[b.command] = { p.manifest.id, b.keys };
		a.keybound.push_back(b.command);
	}
}

void PluginManager::apply_engines(const plugins::Installed& p, Applied& a) {
	engine::Registry& r = engine::Registry::get();
	for (const plugins::AcpEngine& e : p.manifest.contributes.engines) {
		const bool taken = std::any_of(r.all().begin(), r.all().end(), [&](const auto& x) { return x->id() == e.id; });
		if (taken) {
			a.warnings.push_back(std::format("engine {}: an engine of that id exists already", e.id));
			continue;
		}
		engine::EngineProfile profile;
		profile.id = e.id;
		profile.name = e.name.empty() ? e.id : e.name;
		profile.kind = engine::EngineKind::Acp;
		profile.command = plugins::resolve_command(p.dir, e.command);
		profile.args = plugins::resolve_args(p.dir, e.args);
		profile.env = e.env;
		profile.configured = true;
		profile.install = std::format("Comes with the plugin {} ({})", p.manifest.name, p.manifest.id);
		profile.docs = p.manifest.repository;
		engine::register_engines({ profile });
		a.engines.push_back(e.id);
		if (app_.config().ai_engine == e.id) r.set_default(e.id); // the user's default, back with its plugin
	}
}

void PluginManager::apply_skills(const plugins::Installed& p, Applied& a) {
	for (const std::string& pattern : p.manifest.contributes.skills) {
		for (const fs::path& dir : plugins::expand(p.dir, pattern, true)) {
			std::error_code ec;
			if (!fs::is_regular_file(dir / "SKILL.md", ec)) {
				a.warnings.push_back(std::format("skills: {} has no SKILL.md", files::generic(dir.filename())));
				continue;
			}
			const std::string name = dir.filename().string();
			const fs::path target = skills_dir() / name;
			if (fs::exists(target, ec)) {
				const std::string owner = skill_owner(target);
				if (owner != p.manifest.id) {
					a.warnings.push_back(std::format("skill {}: {} has one of that name", name, owner.empty() ? "you" : owner));
					continue;
				}
				fs::remove_all(target, ec);
			}
			std::string error;
			if (!plugins::copy_folder(dir, target, error) || !files::write(target / kSkillMark, p.manifest.id + "\n")) {
				a.warnings.push_back(std::format("skill {}: {}", name, error.empty() ? "cannot copy it" : error));
				fs::remove_all(target, ec);
				continue;
			}
			a.skills.push_back(name);
		}
	}
}

void PluginManager::apply_live(const plugins::Installed& p, Applied& a) {
	const plugins::Contributes& c = p.manifest.contributes;
	plugins::Live live;
	live.owner = p.manifest.id;
	live.name = p.manifest.name;
	live.dir = p.dir;
	live.lsp = c.lsp;
	live.languages = c.languages;
	live.dap = c.dap;
	live.run = c.run;
	live.mcp = c.mcp;
	for (const auto& s : c.lsp) a.lsp.push_back(s.id);
	for (const auto& d : c.dap) a.dap.push_back(d.type);
	for (const auto& r : c.run) a.run.push_back(r.name);
	for (const auto& m : c.mcp) a.mcp.push_back(m.name);
	for (const std::string& pattern : c.flows) {
		for (const fs::path& file : plugins::expand(p.dir, pattern)) {
			const fs::path dir = file.parent_path();
			if (std::find(live.flow_dirs.begin(), live.flow_dirs.end(), dir) == live.flow_dirs.end()) live.flow_dirs.push_back(dir);
			a.flows.push_back(file.stem().string());
		}
	}
	if (!c.routines.empty()) {
		std::error_code ec;
		const fs::path file = p.dir / fs::path(c.routines);
		if (fs::is_regular_file(file, ec)) {
			live.routines = file;
			a.routines = c.routines;
		}
	}
	plugins::set_live(std::move(live));
}

// its [settings] as Settings › Plugins reads a schema (core/config_plugins)
void PluginManager::apply_settings(const plugins::Installed& p) {
	if (p.manifest.settings.empty()) return;
	Json schema = Json::object();
	for (const plugins::Setting& s : p.manifest.settings) {
		Json field = Json::object({ { "type", s.type }, { "default", s.default_value }, { "description", s.description } });
		if (!s.choices.empty()) {
			Json values = Json::array();
			for (const std::string& c : s.choices) values.push(c);
			field.set("enum", std::move(values));
		}
		schema.set(s.key, std::move(field));
	}
	Settings::set_plugin_schemas(p.manifest.id, schema, p.manifest.name);
}

void PluginManager::refresh_bots() {
	std::vector<team::Teammate> bots;
	for (const auto& [id, a] : applied_) {
		const auto installed = installed_.find(id);
		if (installed == installed_.end()) continue;
		for (const std::string& pattern : installed->second.manifest.contributes.bots) {
			for (const fs::path& file : plugins::expand(a.dir, pattern)) {
				std::string text;
				if (!files::read(file, text)) continue;
				auto t = team::parse_markdown(text);
				if (!t) continue;
				if (t->id.empty()) t->id = team::make_id(t->name);
				if (t->id.empty()) continue;
				t->scope = team::Scope::Personal; // the editor's own: handed to every engine as the user's are
				t->plugin = id;
				t->file.clear(); // never written back: an edit is saved as the user's own bot
				if (t->role.empty()) t->role = "from " + a.name;
				bots.push_back(std::move(*t));
			}
		}
	}
	app_.team().set_plugin_bots(std::move(bots));
}

void PluginManager::refresh_loaders() {
	app_.run_center().rescan();
	app_.routines().reload();
	app_.debugger().refresh_configs();
	app_.lsp().servers_changed(std::exchange(lsp_changed_, {}));
}

std::vector<std::string> PluginManager::check_files(const plugins::Manifest& m, const fs::path& dir) {
	std::vector<std::string> out;
	const plugins::Contributes& c = m.contributes;
	auto any = [&](const std::vector<std::string>& patterns, const char* what, bool dirs) {
		for (const std::string& p : patterns)
			if (plugins::expand(dir, p, dirs).empty()) out.push_back(std::format("{}: nothing matches {}", what, p));
	};
	any(c.bots, "bots", false);
	any(c.skills, "skills", true);
	any(c.flows, "flows", false);
	std::error_code ec;
	if (!c.routines.empty() && !fs::is_regular_file(dir / fs::path(c.routines), ec)) out.push_back("routines: no " + c.routines);
	for (const auto& s : c.snippets)
		if (!fs::is_regular_file(dir / fs::path(s.path), ec)) out.push_back("snippets: no " + s.path);
	if (!m.main.empty() && !fs::is_regular_file(dir / fs::path(m.main), ec)) out.push_back("main: no " + m.main);
	return out;
}

// ---------------------------------------------------------------------------
//  commands, activation, recommendations
// ---------------------------------------------------------------------------

void PluginManager::run_command(const std::string& plugin, const std::string& command, const Json& args, CommandRegistry::Done done) {
	auto refuse = [&](const std::string& why) {
		if (done) done(Json(), why);
		else app_.status("{}", why);
	};
	const auto found = installed_.find(plugin);
	if (found == installed_.end()) return refuse(std::format("{} is not enabled", plugin));
	const plugins::Installed p = found->second;
	if (!p.manifest.has_code()) return refuse(std::format("{} has no code to run {}", p.manifest.name, command));
	// the user asked for it: started whatever its activation events are
	if (!applied_[plugin].activated) start_code(p, "onCommand:" + command);
	host().run(plugin, command, args, std::move(done));
}

// its code loaded in the plugin host (asynchronous: the host tells its failure once, the Plugins modal shows it)
void PluginManager::start_code(const plugins::Installed& p, const std::string& why) {
	const plugins::Manifest& m = p.manifest;
	const auto a = applied_.find(m.id);
	if (a == applied_.end()) return;
	a->second.activated = true;
	if (!m.has_code()) return;
	plugins::LoadSpec spec;
	spec.id = m.id;
	spec.name = m.name;
	spec.version = m.version;
	spec.dir = p.dir;
	spec.main = m.main;
	spec.source = p.state.source;
	spec.granted = p.state.granted;
	for (const plugins::Setting& s : m.settings) spec.settings.set(s.key, s.default_value);
	for (const plugins::CommandDecl& c : m.contributes.commands) spec.commands.push_back({ c.id, c.title, {} });
	log::info(std::format("plugin {} starts ({})", m.id, why));
	if (!m.main.empty()) {
		host().load(std::move(spec));
		return;
	}
	auto start = [this, spec, native = m.native, declared = m.permissions] {
		std::string error;
		if (!plugins::native_hub(app_).start_native(spec, native, declared, error))
			app_.toast().show(Toast::Kind::Error, std::format("Plugin {} did not start: {}", spec.name, error));
	};
	// an installed one was asked for at its install; a --plugin-dev one is asked for here, once a run
	if (p.state.source != "dev" || native_allowed_.contains(m.id)) return start();
	plugins::native_hub(app_).ask_native_approval(*consent_, m, p.dir, [this, id = m.id, start](bool allowed) {
		log::info(std::format("plugin {}: native code {}", id, allowed ? "allowed" : "not allowed"));
		if (std::getenv("EDITOR_FRAMES")) std::fprintf(stderr, "[plugins] native code of %s: %s\n", id.c_str(), allowed ? "allowed" : "not allowed");
		const auto a = applied_.find(id);
		if (a == applied_.end()) return;
		if (allowed) {
			native_allowed_.insert(id);
			start();
		} else {
			a->second.activated = false;
		}
	});
}

// the plugins' code runs on the workspace's machine: loaded again when that is another one, or back
void PluginManager::follow_workspace() {
	const std::vector<WorkspaceRoot> roots = app_.workspace().roots().list();
	const bool remote = !roots.empty() && files::is_remote(roots.front().path);
	const std::shared_ptr<remote::Host> machine = remote ? remote::host_for(roots.front().path).host : nullptr;
	const bool connected = !remote || (machine && machine->connected());
	if (remote && !machine_timer_.active()) machine_timer_.start(2.0, true, [this] { follow_workspace(); });
	if (!remote) machine_timer_.cancel();
	if (!connected) { // what runs there ends with it
		machine_connected_ = false;
		return;
	}
	const bool moved = host().run_on(machine);
	const bool back = !std::exchange(machine_connected_, true);
	if (!moved && !back) return;
	std::vector<plugins::Installed> again;
	for (const auto& [id, a] : applied_)
		if (const auto p = installed_.find(id); a.activated && p != installed_.end() && p->second.manifest.has_code()) again.push_back(p->second);
	for (const plugins::Installed& p : again) start_code(p, moved ? "another machine" : "connected again");
}

void PluginManager::restart(const std::string& id) {
	const auto p = installed_.find(id);
	if (p == installed_.end()) return;
	if (host().disabled() && !p->second.manifest.main.empty()) host().restart_host(); // the host gave up: every plugin's code again
	else start_code(plugins::Installed(p->second), "restart");
	changed();
}

// a --plugin-dev folder read (again)
void PluginManager::apply_dev(const plugins::Installed& p) {
	dev_[p.manifest.id] = p;
	apply(p);
	refresh_bots();
	refresh_loaders();
	if (p.manifest.has_code()) start_code(p, "--plugin-dev");
	changed();
}

void PluginManager::activation_event(const std::string& event, const std::function<bool(const plugins::Installed&)>& wants) {
	std::vector<plugins::Installed> start;
	for (const auto& [id, a] : applied_) {
		if (a.activated) continue;
		const auto found = installed_.find(id);
		if (found == installed_.end() || !found->second.manifest.has_code() || (wants && !wants(found->second))) continue;
		if (plugins::activates_on(found->second.manifest, event, [this](std::string_view g) { return workspace_contains(g); })) start.push_back(found->second);
	}
	for (const plugins::Installed& p : start) start_code(p, event);
}

void PluginManager::start_events() {
	activation_event("onStartup");
	activation_event("workspaceContains");
	for (const auto& doc : app_.docs().all()) language_event(*doc);
}

void PluginManager::language_event(const Document& doc) {
	std::set<std::string> events; // "onLanguage:<id>" as the manifests write it, for this file
	for (const auto& [id, p] : installed_) {
		for (const std::string& e : p.manifest.activation) {
			if (e.starts_with("onLanguage:") && plugins::snippet_language_matches({ e.substr(11) }, doc.language(), doc.path().extension().string())) events.insert(e);
		}
	}
	for (const std::string& e : events) activation_event(e);
}

bool PluginManager::workspace_contains(std::string_view glob) const {
	std::string_view g = glob;
	while (g.starts_with("**/")) g.remove_prefix(3);
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) {
		if (files::is_remote(r.path)) continue;
		if (!plugins::expand(r.path, g).empty() || !plugins::expand(r.path, g, true).empty()) return true;
	}
	return false;
}

void PluginManager::read_recommendations() {
	std::vector<std::string> all;
	std::vector<std::pair<std::string, std::vector<std::string>>> per_root;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) {
		if (files::is_remote(r.path)) continue;
		std::string text;
		if (!files::read(r.path / ".odin" / "plugins.toml", text)) continue;
		std::vector<std::string> ids = plugins::parse_recommendations(text);
		for (const std::string& id : ids)
			if (std::find(all.begin(), all.end(), id) == all.end()) all.push_back(id);
		per_root.emplace_back(files::generic(r.path), std::move(ids));
	}
	recommended_ = std::move(all);
	changed();
	// offered once per folder and run, never installed by itself
	std::vector<std::string> missing;
	for (const auto& [root, ids] : per_root) {
		if (offered_roots_.contains(root)) continue;
		offered_roots_.insert(root);
		for (const std::string& id : ids)
			if (!store_->state_of(id) && std::find(missing.begin(), missing.end(), id) == missing.end()) missing.push_back(id);
	}
	if (missing.empty() || std::getenv("EDITOR_FRAMES")) {
		if (!missing.empty()) std::fprintf(stderr, "[plugins] recommended: %s\n", join(missing).c_str());
		return;
	}
	app_.toast().show(Toast::Kind::Info,
		missing.size() == 1 ? std::format("This project recommends the plugin {}", missing.front()) : std::format("This project recommends {} plugins", missing.size()),
		"Show", [this] { open(); }, 8.0);
}

std::vector<std::string> PluginManager::recommended_missing() const {
	std::vector<std::string> out;
	for (const std::string& id : recommended_)
		if (!store_->state_of(id)) out.push_back(id);
	return out;
}

void PluginManager::changed() {
	if (modal_) modal_->refresh();
	app_.plugin_browse().installed_changed();
}

bool PluginManager::asking() const { return consent_ && consent_->open(); }

void PluginManager::open() {
	if (modal_) modal_->open();
}

// ---------------------------------------------------------------------------
//  install / enable / disable / uninstall
// ---------------------------------------------------------------------------

namespace {

// what the sheet shows of a staged package (`before`: the version it replaces)
plugins::ConsentRequest consent_of(const plugins::Staged& staged, const plugins::Installed* before, const std::string& note) {
	const plugins::Manifest& m = staged.manifest;
	plugins::ConsentRequest r;
	r.title = before ? std::format("Update {}?", m.name) : std::format("Install {}?", m.name);
	r.subtitle = before ? std::format("Version {} replaces {} \xC2\xB7 by {}", m.version, before->manifest.version, m.publisher)
						: std::format("Version {} \xC2\xB7 by {}{}", m.version, m.publisher, m.license.empty() ? "" : " \xC2\xB7 " + m.license);
	r.allow = before ? "Update" : "Install";
	const std::vector<std::string> fresh = plugins::new_permissions(m.permissions, before ? before->state.granted : std::vector<std::string>{});
	plugins::ConsentRequest::Section asks{ before ? "IT ASKS FOR MORE" : "IT ASKS TO", {}, true };
	plugins::ConsentRequest::Section kept{ "YOU APPROVED BEFORE", {}, false };
	for (const std::string& p : m.permissions)
		(std::find(fresh.begin(), fresh.end(), p) != fresh.end() ? asks : kept).lines.push_back(std::format("{}  ({})", plugins::permission_label(p), p));
	if (m.permissions.empty()) {
		asks.header = "PERMISSIONS";
		asks.warning = false;
		asks.lines.push_back("None: it only adds the things below");
	}
	r.sections.push_back(std::move(asks));
	r.sections.push_back(std::move(kept));
	r.sections.push_back({ "IT ADDS", plugins::describe_contributions(m), false });
	r.sections.push_back({ "NOTES", staged.warnings, true });
	if (!m.main.empty()) r.note = "Its code runs in Odin's plugin host, only with the permissions above.";
	else if (!m.native.empty()) {
		const plugins::NativeResolution program = plugins::resolve_native(m.native, plugins::native_platform(), staged.dir, false);
		r.badge = plugins::kNativeBadge;
		r.note = plugins::native_approval_text(m.name, m.publisher, plugins::native_platform(), program.ok() ? program.relative : program.error);
	}
	const plugins::Contributes& c = m.contributes;
	if (!c.lsp.empty() || !c.dap.empty() || !c.engines.empty() || !c.mcp.empty() || !c.run.empty())
		r.note += (r.note.empty() ? "" : " ") + std::string("The servers and programs it adds run on this computer like any program of yours: the permissions do not limit them.");
	if (!note.empty()) r.note += (r.note.empty() ? "" : "\n") + note;
	return r;
}

} // namespace

std::string PluginManager::cannot_install(const plugins::Manifest& m) const {
	if (dev_.contains(m.id)) return m.name + " is loaded from its folder (--plugin-dev)";
	// a version the index revoked does not come in by another door
	const plugins::LoadResult index = plugins::cached_index(app_.plugin_browse().index_url(), plugins::default_cache_dir());
	if (index.index)
		if (const auto why = index.index->revoked_reason(m.id, m.version)) return std::format("the plugin index revoked {} {}: {}", m.id, m.version, *why);
	if (const plugins::PluginState* s = store_->state_of(m.id); s && s->version == m.version)
		if (const std::string why = revoked(m.id); !why.empty()) return std::format("the plugin index revoked {} {}: {}", m.id, m.version, why);
	return {};
}

void PluginManager::install_staged(plugins::Staged staged_in, InstallOptions options) {
	auto staged = std::make_shared<plugins::Staged>(std::move(staged_in));
	const std::string id = staged->manifest.id;
	auto refuse = [&](const std::string& why) {
		store_->discard(*staged);
		if (options.done) options.done(false, why);
	};
	if (const std::string why = cannot_install(staged->manifest); !why.empty()) return refuse(why);
	store_->reload();
	const auto before = store_->installed(id);
	const bool update = before && before->error.empty();
	const std::vector<std::string> fresh = plugins::new_permissions(staged->manifest.permissions, before ? before->state.granted : std::vector<std::string>{});
	if (!plugins::must_ask(options.source, options.ask, update, fresh)) return finish_install(std::move(*staged), options);
	const bool showing = modal_->visible(); // the sheet takes its place meanwhile
	consent_->ask(consent_of(*staged, update ? &*before : nullptr, options.note), [this, staged, showing, options = std::move(options)](bool allowed) {
		if (allowed) finish_install(std::move(*staged), options);
		else {
			store_->discard(*staged);
			if (options.done) options.done(false, "cancelled");
		}
		if (showing) modal_->open();
	});
}

void PluginManager::finish_install(plugins::Staged staged, const InstallOptions& options) {
	const std::string id = staged.manifest.id;
	std::vector<std::string> granted = staged.manifest.permissions; // what the sheet showed
	std::string error;
	if (options.before_commit && !options.before_commit(error)) {
		store_->discard(staged);
		if (options.done) options.done(false, error);
		return;
	}
	plugins::native_hub(app_).stop_native(id, true);
	remove(id); // its files are replaced: what it applied goes first
	const bool ok = store_->commit(std::move(staged), std::move(granted), options.source, options.origin, error);
	if (ok) plugins::installed_from_index(id, market_paths(*store_)); // off by the kill switch before: on again
	sync(id);
	if (options.done) options.done(ok, error);
}

void PluginManager::sync(const std::string& id) {
	if (dev_.contains(id)) return;
	store_->reload();
	remove(id);
	const auto now = store_->installed(id);
	const bool on = now && now->state.enabled && now->error.empty() && revoked(id).empty();
	if (on) apply(*now);
	refresh_bots();
	refresh_loaders();
	if (on) start_events();
	changed();
}

void PluginManager::install(const fs::path& path, InstallOptions options) {
	std::string error;
	auto staged = store_->stage_path(path.filename() == plugins::kManifestFile ? path.parent_path() : path, error); // (its manifest: the folder)
	if (!staged) {
		if (options.done) options.done(false, error);
		return;
	}
	if (options.origin.empty()) options.origin = files::generic(path);
	install_staged(std::move(*staged), std::move(options));
}

void PluginManager::install_from_file(const std::string& path_in) {
	std::string path = path_in;
	if (path.empty()) {
		static const RFileFilter filter{ "Odin plugins, or a plugin folder's odin-plugin.toml", "*.odinplugin;*.zip;*.toml" };
		RFileDialogDesc desc{};
		desc.parent = app_.window();
		desc.title = "Install a plugin (.odinplugin, or the odin-plugin.toml of a plugin folder)";
		desc.filters = &filter;
		desc.filter_count = 1;
		const crash::UiWait ui_wait;
		const char* chosen = Rfile_dialog_open(&desc);
		if (!chosen) return;
		path = chosen;
	}
	InstallOptions options;
	std::error_code ec;
	const fs::path file(path);
	options.source = fs::is_directory(file, ec) || file.filename() == plugins::kManifestFile ? "folder" : "file";
	options.done = [this, path](bool ok, const std::string& error) {
		if (ok) app_.status("Plugin installed: {}", path);
		else if (error != "cancelled") app_.toast().show(Toast::Kind::Error, "Cannot install the plugin: " + error);
	};
	install(file, std::move(options));
}

void PluginManager::install_from_url(const std::string& url_in, bool ask) {
	std::string url = url_in;
	if (url.empty()) {
		const auto typed = prompt_text(app_.window(), "Install from URL", "The address of a .odinplugin (https://…)", "https://");
		if (!typed || typed->empty() || *typed == "https://") return;
		url = *typed;
	}
	const bool this_computer = url.starts_with("file://") || url.starts_with("http://localhost:") || url.starts_with("http://127.0.0.1:");
	if (!url.starts_with("https://") && !this_computer) { // no code over plain http
		app_.toast().show(Toast::Kind::Error, "A plugin's URL starts with https://");
		return;
	}
	app_.status("Downloading {}\xE2\x80\xA6", url);
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, url, ask] {
		account::HttpRequest req;
		req.url = url;
		req.follow_redirects = true;
		req.timeout_seconds = 120;
		req.max_bytes = static_cast<long long>(plugins::kMaxPackageBytes);
		account::HttpResponse res = account::curl_http(req);
		// file:// answers with no HTTP status
		if (url.starts_with("file://") && res.status == 0 && res.error.empty() && !res.body.empty()) res.status = 200;
		post_ui([this, alive, url, ask, res = std::move(res)]() mutable {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (!res.ok()) {
				const std::string why = res.error.empty() ? std::format("the server answered {}", res.status) : res.error;
				std::fprintf(stderr, "[plugins] download failed: %s\n", why.c_str());
				app_.toast().show(Toast::Kind::Error, "Cannot download the plugin: " + why);
				return;
			}
			auto done = [this, url](const std::string& id, bool ok, const std::string& error) {
				if (ok) {
					std::fprintf(stderr, "[plugins] installed %s from %s\n", id.c_str(), url.c_str());
					app_.status("Plugin installed from {}", url);
				} else if (error != "cancelled") {
					std::fprintf(stderr, "[plugins] install failed: %s\n", error.c_str());
					app_.toast().show(Toast::Kind::Error, "Cannot install the plugin: " + error);
				}
			};
			std::string error;
			auto staged = store_->stage_bytes(res.body, error);
			if (!staged) return done({}, false, error);
			InstallOptions options;
			options.source = "url";
			options.origin = url;
			options.ask = ask;
			options.done = [done, id = staged->manifest.id](bool ok, const std::string& why) { done(id, ok, why); };
			install_staged(std::move(*staged), std::move(options));
		});
	});
}

bool PluginManager::set_enabled(const std::string& id, bool enabled) {
	if (dev_.contains(id)) {
		app_.status("{} is loaded from its folder (--plugin-dev)", id);
		return false;
	}
	store_->reload();
	const auto installed = store_->installed(id);
	if (!installed) return false;
	if (enabled && !installed->error.empty()) {
		app_.status("{}: {}", id, installed->error);
		return false;
	}
	if (const std::string why = revoked(id); enabled && !why.empty()) {
		app_.toast().show(Toast::Kind::Error, std::format("{} {} was revoked by the plugin index: {}", installed->manifest.name, installed->manifest.version, why));
		return false;
	}
	if (!plugins::set_enabled(id, enabled, market_paths(*store_))) return false; // (it refuses a revoked one too)
	sync(id);
	return true;
}

bool PluginManager::uninstall(const std::string& id, bool ask) {
	store_->reload();
	const auto installed = dev_.contains(id) ? std::nullopt : store_->installed(id);
	if (!installed) return false;
	if (ask && !confirm(app_.window(), std::format("Uninstall {}?", installed->manifest.name),
				   std::format("{} and everything it adds (themes, bots, skills, servers…) are removed from Odin.", installed->manifest.name)))
		return false;
	plugins::native_hub(app_).stop_native(id, true);
	remove(id);
	std::string error;
	if (!store_->uninstall(id, error)) {
		app_.toast().show(Toast::Kind::Error, error);
		sync(id);
		return false;
	}
	plugins::forget_revoked(id, market_paths(*store_));
	std::error_code ec;
	fs::remove_all(cache_dir(id), ec);
	refresh_bots();
	refresh_loaders();
	changed();
	return true;
}

// ---------------------------------------------------------------------------
//  tests (EDITOR_RUN "plugins:…")
// ---------------------------------------------------------------------------

void PluginManager::test(const std::string& command) {
	auto arg = [&](std::string_view prefix) { return command.substr(prefix.size()); };
	auto test_install = [this](const fs::path& path, bool ask) {
		InstallOptions options;
		std::error_code ec;
		options.source = fs::is_directory(path, ec) ? "folder" : "file";
		options.ask = ask;
		options.done = [path](bool ok, const std::string& error) {
			if (ok) std::fprintf(stderr, "[plugins] installed %s\n", files::generic(path).c_str());
			else std::fprintf(stderr, "[plugins] install failed: %s\n", error.c_str());
		};
		install(path, std::move(options));
	};
	if (command.starts_with("install:")) {
		test_install(arg("install:"), false);
	} else if (command.starts_with("ask:")) {
		test_install(arg("ask:"), true);
	} else if (command.starts_with("url:")) {
		install_from_url(arg("url:"), false);
	} else if (command.starts_with("askurl:")) {
		install_from_url(arg("askurl:"));
	} else if (consent_ && consent_->test(command)) {
	} else if (plugins::native_hub(app_).test(command)) {
	} else if (command.starts_with("restart:")) {
		restart(arg("restart:"));
	} else if (command.starts_with("disable:") || command.starts_with("enable:")) {
		const bool on = command.starts_with("enable:");
		const std::string id = arg(on ? "enable:" : "disable:");
		std::fprintf(stderr, "[plugins] %s %s: %s\n", on ? "enable" : "disable", id.c_str(), set_enabled(id, on) ? "ok" : "failed");
	} else if (command.starts_with("uninstall:")) {
		const std::string id = arg("uninstall:");
		std::fprintf(stderr, "[plugins] uninstall %s: %s\n", id.c_str(), uninstall(id, false) ? "ok" : "failed");
	} else if (command == "list") {
		const std::vector<plugins::Installed> all = list();
		std::fprintf(stderr, "[plugins] list: %zu installed\n", all.size());
		const std::vector<std::string> servers = app_.lsp().server_ids();
		const std::vector<std::string> adapters = app_.debugger().adapter_ids();
		for (const plugins::Installed& p : all) {
			std::fprintf(stderr, "[plugins] %s %s enabled=%d source=%s granted=[%s]%s\n", p.manifest.id.c_str(), p.manifest.version.c_str(), p.state.enabled ? 1 : 0,
				p.state.source.c_str(), join(p.state.granted).c_str(), p.error.empty() ? "" : (" error=" + p.error).c_str());
			const Applied* a = applied(p.manifest.id);
			if (!a) continue;
			std::string line;
			for (const std::string& t : a->themes) line += std::format(" theme:{}={}", t, themes::find(t) ? "listed" : "missing");
			for (const std::string& b : a->bots) line += std::format(" bot:{}={}", b, app_.team().find(b) ? "listed" : "missing");
			for (const std::string& s : a->lsp) line += std::format(" lsp:{}={}", s, std::find(servers.begin(), servers.end(), s) != servers.end() ? "present" : "missing");
			for (const std::string& d : a->dap) line += std::format(" dap:{}={}", d, std::find(adapters.begin(), adapters.end(), d) != adapters.end() ? "present" : "missing");
			for (const std::string& c : a->commands) {
				const Command* cmd = app_.commands().find(c);
				line += std::format(" command:{}={}", c, cmd && !cmd->title.empty() && (!cmd->available || cmd->available()) ? "palette" : "hidden");
			}
			for (const std::string& c : a->snippets) {
				const Command* cmd = app_.commands().find(c);
				line += std::format(" snippet:{}=\"{}\"", c, cmd ? cmd->title : std::string());
			}
			for (const std::string& c : a->keybound) line += std::format(" keys:{}={}", c, app_.commands().shortcut(c));
			for (const std::string& e : a->engines) {
				const auto& all_engines = engine::Registry::get().all();
				line += std::format(" engine:{}={}", e, std::any_of(all_engines.begin(), all_engines.end(), [&](const auto& x) { return x->id() == e; }) ? "registered" : "missing");
			}
			for (const std::string& s : a->skills) line += std::format(" skill:{}={}", s, fs::exists(skills_dir() / s / "SKILL.md") ? "copied" : "missing");
			for (const std::string& f : a->flows) line += " flow:" + f;
			if (!a->routines.empty()) line += " routines:" + a->routines;
			for (const std::string& r : a->run) line += " run:" + r;
			for (const std::string& m : a->mcp) line += " mcp:" + m;
			if (a->activated) line += " activated:" + host().state(p.manifest.id);
			std::fprintf(stderr, "[plugins]   live:%s\n", line.c_str());
			for (const std::string& w : a->warnings) std::fprintf(stderr, "[plugins]   warning: %s\n", w.c_str());
		}
		const std::string mcp = plugins::claude_mcp_config();
		std::fprintf(stderr, "[plugins] mcp-config: %s\n", mcp.empty() ? "(none)" : mcp.c_str());
		std::fprintf(stderr, "[plugins] run targets: %s\n", app_.run_center().targets_json().dump().c_str());
		// what Settings › Plugins shows
		for (const plugin_settings::Schema& s : plugin_settings::all()) {
			std::string keys;
			for (const plugin_settings::Field& k : s.fields) keys += (keys.empty() ? "" : ",") + k.key;
			std::fprintf(stderr, "[plugins] settings %s: %s\n", s.id.c_str(), keys.c_str());
		}
		// the team as the roster lists it, and what is missing of the recommendations
		std::string bots;
		for (const team::Teammate& t : app_.team().members())
			if (!t.plugin.empty() && t.scope == team::Scope::Personal) bots += (bots.empty() ? "" : ",") + t.id + "(" + t.plugin + ")";
		std::fprintf(stderr, "[plugins] plugin bots in team: %s\n", bots.empty() ? "(none)" : bots.c_str());
		std::fprintf(stderr, "[plugins] recommended missing: %s\n", join(recommended_missing()).c_str());
		std::string theme_names;
		for (const themes::Info& t : themes::all())
			if (!t.owner.empty()) theme_names += (theme_names.empty() ? "" : ",") + t.name;
		std::fprintf(stderr, "[plugins] plugin themes: %s\n", theme_names.empty() ? "(none)" : theme_names.c_str());
	} else if (command.starts_with("palette:")) {
		app_.palette().open(">" + arg("palette:"));
	} else if (command.starts_with("snippet:")) {
		insert_snippet(arg("snippet:"));
		if (Document* d = app_.docs().current()) std::fprintf(stderr, "[plugins] snippet: text now <<%s>>\n", std::string(d->text()).c_str());
	} else if (command.starts_with("event:on") || command.starts_with("event:workspaceContains")) {
		activation_event(arg("event:"));
	} else if (command == "dump" || !modal_ || !modal_->test(command)) {
		if (command == "dump" && modal_) modal_->test(command);
		host().test(command);
	}
}

} // namespace ed
