#include "hub/hub.hpp"
#include "account/account.hpp"
#include "app/layout.hpp"
#include "app/settings_modal.hpp"
#include "core/crash.hpp"
#include "core/brand.hpp"
#include "claude/skill_use.hpp"

#include "app/editor_app.hpp"
#include "claude/agent_protocol.hpp"
#include "claude/agent_session.hpp"
#include "claude/agent_view.hpp"
#include "claude/chat_view.hpp"
#include "claude/claude_sessions.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/rich_list.hpp"
#include "core/toast.hpp"
#include "routines/routine_center.hpp"
#include "claude/approvals.hpp"
#include "core/ui_kit.hpp"
#include "editor/document_manager.hpp"
#include "claude/approval_rules.hpp"
#include "engine/engine.hpp"
#include "engine/slash_commands.hpp"
#include "hub/preview.hpp"
#include "panels/claude_integration.hpp"
#include "team/claude_config.hpp"
#include "team/team.hpp"
#include "terminal/terminal_panel.hpp"
#include "workspace/workspace.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <set>

namespace ed {

namespace {

constexpr size_t kHeader = static_cast<size_t>(-1);

std::string lower(std::string s) {
	std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return s;
}

bool matches(const std::string& query, std::initializer_list<std::string_view> fields) {
	if (query.empty()) return true;
	for (std::string_view f : fields)
		if (lower(std::string(f)).find(query) != std::string::npos) return true;
	return false;
}

std::string md_escape(std::string_view s) {
	std::string out;
	for (char c : s) {
		if (c == '|' || c == '*' || c == '_' || c == '`') out += '\\';
		out += c;
	}
	return out;
}

std::string ago(int64_t when) {
	const int64_t now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
	const int64_t d = now - when;
	if (d < 60) return "just now";
	if (d < 3600) return std::format("{} min ago", d / 60);
	if (d < 86400) return std::format("{} h ago", d / 3600);
	return std::format("{} d ago", d / 86400);
}

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

RichList::Seg chip(std::string text, RichList::Tone tone) {
	RichList::Seg s = seg(std::move(text), tone);
	s.chip = true;
	s.right = true;
	return s;
}

RichList::Row header_row(const std::string& key, const std::string& text) {
	RichList::Row r;
	r.key = key;
	r.header = true;
	RichList::Seg s = seg(text, RichList::Tone::Dim);
	s.bold = true;
	r.line1.push_back(std::move(s));
	return r;
}

fs::path personal_agents_dir() { return files::config_dir() / "teammates"; }

Rid g_window = R_INVALID_ID;

// a confirmation (OK / Cancel); automated runs (EDITOR_FRAMES: tests, screenshots) answer OK
bool ask(std::string_view title, std::string_view text) {
	if (std::getenv("EDITOR_FRAMES")) return true;
	return confirm(g_window, title, text);
}

// the editor's own skills as plugin files: skills/<name>/<file>
std::vector<std::pair<std::string, std::string>> plugin_skill_files() {
	std::vector<std::pair<std::string, std::string>> out;
	std::error_code error;
	const fs::path dir = Hub::editor_skills_dir();
	if (!fs::is_directory(dir, error)) return out;
	std::vector<fs::path> dirs;
	for (const auto& e : fs::directory_iterator(dir, error)) {
		std::error_code ec;
		if (e.is_directory(ec)) dirs.push_back(e.path());
	}
	std::sort(dirs.begin(), dirs.end());
	for (const fs::path& d : dirs) {
		const hub::PackSkill s = hub::read_skill_folder(d, d.filename().string());
		if (s.files.empty() || s.files.front().first != "SKILL.md") continue;
		for (const auto& [path, text] : s.files) out.emplace_back(s.name + "/" + path, text);
	}
	return out;
}

} // namespace

Hub::Hub(EditorApp& app) : Module(app) {}

Hub::~Hub() { *alive_ = false; }

fs::path Hub::editor_skills_dir() { return files::config_dir() / "skills"; }

void Hub::init() {
	g_window = app_.window();
	CommandRegistry& c = app_.commands();
	c.add("claude.connectors", "Claude: Connectors (MCP servers, their status)...", "", [this] { open(Tab::Connectors); });
	c.add("claude.skills", "Claude: Skills...", "", [this] { open(Tab::Skills); });
	c.add("claude.save_skill", "Claude: Save Last Turn as Skill...", "", [this] { save_turn_as_skill(); });
	c.add("team.memory", "Team: Bots' Memory (notes)...", "", [this] { open(Tab::Memory); });
	c.add("team.packs", "Team: Packs & Templates (export, import, templates)...", "", [this] { open(Tab::Packs); });
	c.add("team.workspace", "Team: Team Workspace (shared bots, skills, rules, routines)...", "", [this] { open(Tab::Team); });
	c.add("team.pull", "Team: Pull Team Assets", "", [this] { pull_team(); });
	c.add("kiro.specs", "Kiro: Specs, Steering & Agents...", "", [this] { open(Tab::Kiro); });
	c.add("kiro.publish", "Kiro: Publish the Team as Kiro Agents", "", [this] { publish_kiro_team(true); });
	c.add("kiro.unpublish", "Kiro: Remove the Team's Kiro Agents", "", [this] { publish_kiro_team(false); });
	c.add("file.preview", "File: Preview (HTML report, CSV table, PDF)", "", [this] {
		Document* doc = app_.docs().current();
		if (!doc || doc->path().empty() || (!preview(doc->path()) && !open_binary_deliverable(doc->path())))
			app_.status("Preview: open an .html, .csv / .tsv or .pdf file first.");
	});
	// signed in / out, a new license: the Team tab follows
	app_.account().on_changed([this, alive = std::weak_ptr<bool>(alive_)] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		team_loaded_ = false;
		if (modal_ && modal_->visible() && tab_ == Tab::Team) fill();
	});
	// the editor's own skills go to Claude Code with its plugin
	panels::set_plugin_skills([] { return plugin_skill_files(); });
}

bool Hub::build() {
	if (root_ != R_INVALID_ID) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Claude", "sparkle", "hub.content");
	modal_->set_size_policy("hub", 0.82f, 0.82f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "hub.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	filter_ = Rwidget_find(root_, "hub.filter");
	title_ = Rwidget_find(root_, "hub.title");
	status_ = Rwidget_find(root_, "hub.status");
	detail_box_ = Rwidget_find(root_, "hub.detail.box");
	editor_box_ = Rwidget_find(root_, "hub.editor.box");
	const std::pair<const char*, Tab> tabs[] = { { "hub.tab.connectors", Tab::Connectors }, { "hub.tab.skills", Tab::Skills },
		{ "hub.tab.memory", Tab::Memory }, { "hub.tab.packs", Tab::Packs }, { "hub.tab.kiro", Tab::Kiro }, { "hub.tab.team", Tab::Team } };
	for (const auto& [name, tab] : tabs) {
		const Rid b = Rwidget_find(root_, name);
		tabs_.emplace_back(b, tab);
		Rbutton_set_clicked_callback(b, &Hub::on_button, this);
	}
	for (int i = 1; i <= 5; ++i) {
		item_buttons_.push_back(Rwidget_find(root_, std::format("hub.a{}", i).c_str()));
		global_buttons_.push_back(Rwidget_find(root_, std::format("hub.g{}", i).c_str()));
	}
	for (Rid b : item_buttons_) Rbutton_set_clicked_callback(b, &Hub::on_button, this);
	for (Rid b : global_buttons_) Rbutton_set_clicked_callback(b, &Hub::on_button, this);
	Rbutton_set_clicked_callback(Rwidget_find(root_, "hub.refresh"), &Hub::on_button, this);
	Rtext_input_set_changed_callback(filter_, &Hub::on_filter, this);

	list_ = std::make_unique<RichList>();
	Rwidget_add_child(Rwidget_find(root_, "hub.list.box"), list_->widget());
	Rslot_set_fill(list_->widget(), 1.0f);
	list_->on_select = [this](int) { select_changed(); };
	list_->on_action = [this](int index, const std::string& action) {
		if (index < 0 || static_cast<size_t>(index) >= shown_.size()) return;
		const size_t at = shown_[static_cast<size_t>(index)];
		if (action == "include" && importing_ && at < include_.size()) {
			include_[at] = !include_[at];
			fill();
		} else if (action == "tick" && tab_ == Tab::Team) {
			if (at >= 5000000 && at - 5000000 < team_ticks_.size()) team_ticks_[at - 5000000] = !team_ticks_[at - 5000000];
			fill();
		} else if (action == "tick" && exporting_) {
			if (at < export_agents_.size()) export_agents_[at].second = !export_agents_[at].second;
			else if (at - export_agents_.size() < export_skills_.size()) export_skills_[at - export_agents_.size()].second = !export_skills_[at - export_agents_.size()].second;
			fill();
		}
	};

	doc_conv_ = std::make_unique<claude::Conversation>();
	doc_view_ = std::make_unique<claude::ChatView>(Rfont_get_default(), app_.code_font(), app_.config().font_size);
	doc_view_->set_conversation(doc_conv_.get());
	doc_view_->fold_steps = false;
	doc_view_->document = true;
	doc_view_->on_open_location = [this](const fs::path& path, int line, int column, int, bool) {
		app_.docs().open_at(path, { std::max(0, line - 1), std::max(0, column - 1) });
	};
	Rwidget_add_child(detail_box_, doc_view_->widget());
	Rslot_set_fill(doc_view_->widget(), 1.0f);

	editor_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_line_numbers(editor_, R_FALSE);
	Rtext_editor_set_word_wrap(editor_, R_TRUE);
	Rtext_editor_set_completion(editor_, R_FALSE);
	Rtext_editor_set_auto_pairs(editor_, R_FALSE);
	if (app_.code_font() != R_INVALID_ID) Rtext_editor_set_font(editor_, app_.code_font(), app_.config().font_size);
	Rwidget_add_child(editor_box_, editor_);
	Rslot_set_fill(editor_, 1.0f);
	modal_->on_open = [this] { list_->focus(); };
	return true;
}

void Hub::open(Tab tab) {
	if (!build()) return;
	drafting_ = importing_ = exporting_ = false;
	mcp_tools_of_.clear();
	show_tab(tab);
	modal_->open();
	// the servers' status now, from the session in front when it runs (a sign-in done in a
	// terminal meanwhile shows at once)
	if (tab == Tab::Connectors) {
		if (claude::AgentView* v = app_.claude().focus_view(); v && v->session().running() && v->session().capabilities().mcp_status) v->session().mcp_refresh();
	}
}

bool Hub::open_skill(const std::string& name, const fs::path& dir) {
	open(Tab::Skills);
	if (!list_) return false;
	const hub::SkillFile* s = claude::find_skill(skills_, name, dir.empty() ? std::string() : files::generic(dir));
	if (!s) {
		// not listed (a remote session's, a built-in one): the filter says which
		Rtext_input_set_text(filter_, name.substr(name.find(':') == std::string::npos ? 0 : name.find(':') + 1).c_str());
		fill();
		return false;
	}
	const size_t at = static_cast<size_t>(s - skills_.data());
	for (size_t r = 0; r < shown_.size(); ++r) {
		if (shown_[r] != at) continue;
		list_->select(static_cast<int>(r), true);
		list_->scroll_to(static_cast<int>(r));
		return true;
	}
	return false;
}

void Hub::show_tab(Tab tab) {
	tab_ = tab;
	for (const auto& [b, t] : tabs_) set_class(b, "active", t == tab);
	static const char* titles[] = { "Claude \xC2\xB7 Connectors", "Claude \xC2\xB7 Skills", "Team \xC2\xB7 Memory", "Team \xC2\xB7 Packs & templates",
		"Kiro \xC2\xB7 Specs, steering & agents", "Team \xC2\xB7 Team Workspace" };
	modal_->set_title(titles[static_cast<int>(tab)]);
	Rtext_input_set_text(filter_, "");
	fill();
}

std::string Hub::filter() const {
	const char* raw = filter_ != R_INVALID_ID ? Rtext_input_get_text(filter_) : nullptr;
	return lower(raw ? raw : "");
}

std::vector<fs::path> Hub::project_roots() const {
	std::vector<fs::path> roots;
	for (const WorkspaceRoot& r : app_.workspace().roots().list()) roots.push_back(r.path);
	if (claude::AgentView* v = app_.claude().focus_view()) {
		const fs::path& cwd = v->session().cwd();
		if (!cwd.empty() && std::find(roots.begin(), roots.end(), cwd) == roots.end()) roots.push_back(cwd);
	}
	return roots;
}

fs::path Hub::project_root() const {
	if (claude::AgentView* v = app_.claude().focus_view(); v && !v->session().cwd().empty()) return v->session().cwd();
	return app_.workspace().current_root();
}

void Hub::set_status(const std::string& text) { set_text(status_, text); }

void Hub::fill() {
	if (!list_) return;
	set_visible(editor_box_, false);
	set_visible(detail_box_, true);
	// a skill draft takes the whole width; the list is back otherwise
	set_visible(Rwidget_find(root_, "hub.list.box"), !(tab_ == Tab::Skills && drafting_));
	switch (tab_) {
	case Tab::Connectors: fill_connectors(); break;
	case Tab::Skills: fill_skills(); break;
	case Tab::Memory: fill_memory(); break;
	case Tab::Packs: importing_ ? fill_import() : fill_packs(); break;
	case Tab::Kiro: fill_kiro(); break;
	case Tab::Team: fill_team(); break;
	}
}

void Hub::select_changed() {
	const int index = list_ ? list_->selected() : -1;
	if (index < 0 || static_cast<size_t>(index) >= shown_.size() || shown_[static_cast<size_t>(index)] == kHeader) {
		if (!drafting_) set_actions({}, global_actions_);
		return;
	}
	const size_t at = shown_[static_cast<size_t>(index)];
	switch (tab_) {
	case Tab::Connectors: mcp_detail(at); break;
	case Tab::Skills:
		if (!drafting_) skill_detail(at);
		break;
	case Tab::Memory: memory_detail(at); break;
	case Tab::Kiro: kiro_detail(at); break;
	case Tab::Team: team_detail(at); break;
	case Tab::Packs:
		if (importing_) {
			if (at < plan_.size()) {
				const hub::ImportItem& item = plan_[at];
				std::string md;
				if (item.kind == hub::ImportItem::Kind::Agent) md = "```markdown\n" + pack_.agents[item.index].text + "\n```\n";
				else
					for (const auto& [path, text] : pack_.skills[item.index].files)
						md += "### " + path + "\n\n```" + (path.ends_with(".md") ? "markdown" : "") + "\n" + text + "\n```\n\n";
				show_markdown(item.name + " \xC2\xB7 " + item.note, md);
			}
		} else if (!exporting_) {
			template_detail(at);
		}
		break;
	}
}

void Hub::set_actions(std::vector<Action> item, std::vector<Action> global) {
	item_actions_ = std::move(item);
	global_actions_ = std::move(global);
	auto apply = [](const std::vector<Rid>& buttons, const std::vector<Action>& actions) {
		for (size_t i = 0; i < buttons.size(); ++i) {
			const bool on = i < actions.size();
			set_visible(buttons[i], on);
			if (!on) continue;
			Rbutton_set_text(buttons[i], actions[i].label.c_str());
			Rwidget_set_tooltip(buttons[i], actions[i].tip.c_str());
			set_class(buttons[i], "active", actions[i].primary);
		}
	};
	apply(item_buttons_, item_actions_);
	apply(global_buttons_, global_actions_);
}

void Hub::show_markdown(const std::string& title, const std::string& markdown) {
	set_text(title_, title);
	set_visible(editor_box_, false);
	set_visible(detail_box_, true);
	doc_view_->set_link_roots(project_roots());
	doc_conv_->clear();
	Json content = Json::array();
	content.push(Json::object({ { "type", "text" }, { "text", markdown } }));
	doc_conv_->apply(Json::object({ { "type", "assistant" },
		{ "message", Json::object({ { "id", "hub" }, { "role", "assistant" }, { "content", std::move(content) } }) } }));
	doc_conv_->settle();
	for (size_t i = 0; i < doc_conv_->size(); ++i) doc_conv_->block(i).revision = ++revision_;
	doc_view_->refresh();
	doc_view_->scroll_to_top();
}

void Hub::show_editor(const std::string& title, const std::string& text) {
	set_text(title_, title);
	set_visible(detail_box_, false);
	set_visible(editor_box_, true);
	Rtext_editor_set_text(editor_, text.c_str());
}

std::string Hub::editor_text() const {
	const char* t = Rtext_editor_get_text(editor_);
	return t ? t : "";
}

// ------------------------------------------------------------------ connectors

void Hub::fill_connectors() {
	const fs::path home = files::home();
	servers_ = hub::mcp_servers(team::claude_dir(home), team::claude_json(home), project_roots());
	// Kiro's servers too (read only, like the rest)
	for (const engine::kiro::McpEntry& k : engine::kiro::mcp_servers(engine::kiro::kiro_dir(home), project_roots())) {
		hub::McpServer m;
		m.name = k.name;
		m.scope = k.scope;
		m.transport = k.transport;
		m.target = k.target;
		m.source = k.source;
		m.project = k.project;
		m.disabled = k.disabled;
		m.env_keys = k.env_keys;
		servers_.push_back(std::move(m));
	}
	const auto live = hub::mcp_live();
	// the servers a session reported that no file here declares (claude.ai connectors, --mcp-config, a
	// remote's): listed too, under what the session said
	for (const auto& [name, l] : live) {
		const bool known = std::any_of(servers_.begin(), servers_.end(), [&](const hub::McpServer& s) { return s.name == name; });
		if (known || name == "odin" || name == "odin-assistant") continue;
		hub::McpServer m;
		m.name = name;
		m.scope = "session";
		m.transport = l.transport.empty() ? std::string("?") : l.transport;
		m.target = l.scope.empty() ? std::string("reported by a session") : "reported by a session \xC2\xB7 " + l.scope;
		servers_.push_back(std::move(m));
	}
	const std::string q = filter();
	std::vector<RichList::Row> rows;
	shown_.clear();
	std::string scope;
	size_t connected = 0, problems = 0;
	static const std::map<std::string, std::string> scope_titles = { { "user", "YOUR SERVERS (~/.claude.json)" },
		{ "local", "THIS PROJECT, ONLY YOU (~/.claude.json)" }, { "project", "THE PROJECT'S (.mcp.json, shared)" }, { "plugin", "FROM PLUGINS" },
		{ "session", "REPORTED BY THE SESSIONS (claude.ai connectors, command line)" },
		{ "kiro", "KIRO (~/.kiro/settings/mcp.json)" }, { "kiro project", "KIRO, THE PROJECT'S (.kiro/settings/mcp.json)" } };
	for (size_t i = 0; i < servers_.size(); ++i) {
		const hub::McpServer& s = servers_[i];
		const auto it = live.find(s.name);
		const std::string status = it != live.end() ? it->second.status : std::string();
		if (status == "connected") ++connected;
		else if (status == "failed" || status == "needs-auth") ++problems;
		if (!matches(q, { s.name, s.target, s.scope, status })) continue;
		if (s.scope != scope) {
			scope = s.scope;
			rows.push_back(header_row("h-" + scope, scope_titles.count(scope) ? scope_titles.at(scope) : scope));
			shown_.push_back(kHeader);
		}
		RichList::Row r;
		r.key = s.scope + ":" + s.name + ":" + files::generic(s.project);
		RichList::Seg dot = seg("", RichList::Tone::Faint);
		dot.dot = true;
		if (status == "connected") dot.tone = RichList::Tone::Success;
		else if (status == "failed") dot.tone = RichList::Tone::Danger;
		else if (status == "needs-auth" || status == "pending") dot.tone = RichList::Tone::Warning;
		dot.tip = status.empty() ? "No running session reported it yet" : engine::slash::status_label(status);
		r.line1.push_back(dot);
		RichList::Seg name = seg(s.plugin.empty() ? s.name : s.name.substr(s.name.rfind(':') + 1));
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		if (status == "disabled" || (s.disabled && status.empty())) r.line1.push_back(chip("off", RichList::Tone::Dim));
		else if (s.needs_approval && status.empty()) r.line1.push_back(chip("needs approval", RichList::Tone::Warning));
		else if (status == "needs-auth") r.line1.push_back(chip("needs sign-in", RichList::Tone::Warning));
		else if (status == "failed") r.line1.push_back(chip("failed", RichList::Tone::Danger));
		else if (status == "pending") r.line1.push_back(chip("connecting", RichList::Tone::Warning));
		else if (it != live.end() && it->second.tools > 0) r.line1.push_back(chip(std::format("{} tools", it->second.tools), RichList::Tone::SuccessDim));
		else if (status == "connected") r.line1.push_back(chip("connected", RichList::Tone::SuccessDim));
		r.line2.push_back(seg(s.transport, RichList::Tone::Accent));
		RichList::Seg target = seg(s.plugin.empty() ? s.target : s.plugin + " \xC2\xB7 " + s.target, RichList::Tone::Dim);
		target.fill = true;
		r.line2.push_back(target);
		if (s.scope == "local" || s.scope == "project" || s.scope == "kiro project") r.line2.push_back(chip(s.project.filename().string(), RichList::Tone::Faint));
		rows.push_back(std::move(r));
		shown_.push_back(i);
	}
	list_->set_empty_text(servers_.empty() ? "No MCP server in your Claude Code yet (claude mcp add …)." : "Nothing matches the filter.");
	const int keep = list_->selected();
	list_->set_rows(std::move(rows));
	claude::AgentView* v = app_.claude().focus_view();
	const bool live_session = v && v->session().running() && v->session().capabilities().mcp_status;
	set_status(std::format("{} server{} \xC2\xB7 {} connected{} \xC2\xB7 {}", servers_.size(), servers_.size() == 1 ? "" : "s", connected,
		problems ? std::format(" \xC2\xB7 {} need you", problems) : std::string(),
		live_session ? "live from the session in front" : "status from the sessions the editor ran"));
	global_actions_.clear();
	if (v) global_actions_.push_back({ "Refresh status", "Ask the session in front for every server's status now (it starts the session when it is not running)",
		[this] {
			if (claude::AgentView* f = app_.claude().focus_view()) f->session().mcp_refresh();
		} });
	global_actions_.push_back({ "Check all in a terminal", "claude mcp list: every server's health, as Claude Code sees it", [this] { open_terminal("MCP servers", "claude mcp list"); } });
	global_actions_.push_back({ "Add a server\xE2\x80\xA6", "A terminal with `claude mcp add` typed: finish the command", [this] {
		 open_terminal("Add MCP server", "claude mcp add --scope user ");
	 } });
	if (keep >= 0 && static_cast<size_t>(keep) < shown_.size() && shown_[static_cast<size_t>(keep)] != kHeader) list_->select(keep);
	if (list_->selected() < 0) {
		for (size_t r = 0; r < shown_.size(); ++r)
			if (shown_[r] != kHeader) {
				list_->select(static_cast<int>(r));
				break;
			}
	}
	select_changed();
	if (shown_.empty()) {
		set_actions({}, global_actions_);
		show_markdown("Connectors",
			"The MCP servers of your Claude Code show here: the ones in `~/.claude.json`, the projects' `.mcp.json` and the plugins'. "
			"The editor only reads them; add or remove one with `claude mcp`.");
	}
}

void Hub::mcp_changed() {
	if (!modal_ || !modal_->visible() || tab_ != Tab::Connectors || drafting_) return;
	fill();
}

void Hub::mcp_detail(size_t index) {
	if (index >= servers_.size()) return;
	const hub::McpServer s = servers_[index];
	const auto live = hub::mcp_live();
	const auto it = live.find(s.name);
	const std::string status = it != live.end() ? it->second.status : std::string();
	claude::AgentView* view = app_.claude().focus_view();
	// what the session in front can do (its engine's capabilities; before it runs: Claude Code's)
	engine::Capabilities caps;
	if (view) caps = view->session().running() ? view->session().capabilities() : engine::Registry::get().engine(view->session().engine_id()).new_session()->capabilities();
	if (mcp_tools_of_ == s.name && it != live.end()) {
		std::string md = "| Tool |\n| --- |\n";
		for (const std::string& t : it->second.tool_names) md += "| `" + md_escape(t) + "` |\n";
		if (it->second.tool_names.empty()) md = it->second.tools > 0 ? std::format("{} tools (their names were not reported).\n", it->second.tools) : "No tools reported.\n";
		show_markdown(s.name + " \xC2\xB7 tools", md);
		set_actions({ { "Back", "The server's details", [this, index] { mcp_tools_of_.clear(); mcp_detail(index); } } }, global_actions_);
		return;
	}
	mcp_tools_of_.clear();
	std::string md = "| Server | " + md_escape(s.name) + " |\n| --- | --- |\n";
	md += "| Scope | " + s.scope + (s.plugin.empty() ? "" : " (plugin " + s.plugin + ")") + " |\n";
	md += "| Transport | " + s.transport + " |\n";
	if (s.scope != "session") {
		md += "| Runs | `" + md_escape(s.target) + "` |\n";
		md += "| Declared in | `" + files::generic(s.source) + "` |\n";
	}
	if (!s.project.empty()) md += "| Project | `" + files::generic(s.project) + "` |\n";
	if (!s.env_keys.empty()) {
		std::string keys;
		for (const auto& k : s.env_keys) keys += (keys.empty() ? "" : ", ") + ("`" + k + "`");
		md += "| Environment | " + keys + " (values not shown) |\n";
	}
	if (it != live.end())
		md += std::format("| Status | **{}** \xC2\xB7 {} tool{} \xC2\xB7 {} |\n", engine::slash::status_label(status), it->second.tools, it->second.tools == 1 ? "" : "s", ago(it->second.when));
	else md += "| Status | no session the editor ran reported it yet |\n";
	if (it != live.end() && !it->second.error.empty()) md += "| Error | " + md_escape(it->second.error) + " |\n";
	const auto users = hub::teammates_using(s, app_.team().members());
	if (!users.empty()) {
		std::string names;
		for (const auto& n : users) names += (names.empty() ? "" : ", ") + n;
		md += "| Bots naming its tools | " + names + " |\n";
	}
	md += "\n";
	if (s.scope.starts_with("kiro")) {
		md += "Kiro's server: Kiro reads `" + files::generic(s.source) + "` itself. Change it there (or with `kiro-cli mcp`); the editor only reads it.\n";
		show_markdown(s.name, md);
		std::vector<Action> item;
		item.push_back({ "Open file", "The file it is declared in", [this, s] { app_.docs().open(s.source); modal_->close(); } });
		set_actions(std::move(item), global_actions_);
		return;
	}
	if (s.disabled && status.empty()) md += "> Turned off for this project (disabledMcpjsonServers).\n\n";
	if (s.needs_approval && status.empty()) md += "> Claude Code asks to approve the project's servers the first time it runs there (or `enableAllProjectMcpServers`).\n\n";
	if (status == "needs-auth") {
		md += caps.mcp_auth ? "> **It needs you to sign in.** *Authenticate* opens its sign-in page in your browser; the session reconnects it once you are done. "
							  "The token is Claude Code's: every session (and `claude` in a terminal) uses it.\n\n"
							: "> **It needs you to sign in.** *Sign in in a terminal* runs `claude mcp login` there; the session in front reconnects it once you are done.\n\n";
	}
	if (status == "failed") md += "> **It failed to connect.** *Reconnect* tries again; *Logs* runs `claude mcp get` in a terminal (its command and the error).\n\n";
	if (status == "disabled") md += "> **Turned off.** *Enable* turns it on again (Claude Code keeps the choice for this project).\n\n";
	if (s.scope != "session")
		md += "Commands (the editor does not change your setup files; run them yourself):\n\n```sh\n" + hub::mcp_get_command(s) + "\n" + hub::mcp_remove_command(s) + "\n```\n";
	else md += "A session reported it; no file here declares it (a claude.ai connector, a server given on the command line, a remote's).\n";
	show_markdown(s.name, md);
	std::vector<Action> item;
	auto act = [this](std::function<void(claude::AgentView&)> fn) {
		return [this, fn] {
			if (claude::AgentView* v = app_.claude().focus_view()) fn(*v);
			else app_.status("Open a session first: the actions go through it.");
		};
	};
	const std::string name = s.name;
	const bool remote_server = s.transport != "stdio";
	if (view && status == "needs-auth" && caps.mcp_auth)
		item.push_back({ "Authenticate", "Its sign-in page in your browser; the session reconnects it once you are done", act([name](claude::AgentView& v) { v.mcp_authenticate(name); }), true });
	if (view && (status == "needs-auth" || (status.empty() && remote_server)))
		item.push_back({ "Sign in in a terminal", "claude mcp login in a terminal; the session in front reconnects it after", act([name](claude::AgentView& v) { v.mcp_login_in_terminal(name); }), status == "needs-auth" && !caps.mcp_auth });
	if (view && caps.mcp_reconnect && status != "disabled")
		item.push_back({ "Reconnect", "Connect it again in the session in front (after a sign-in elsewhere, a server restarted)", act([name](claude::AgentView& v) { v.mcp_reconnect(name); }), status == "failed" });
	if (view && caps.mcp_toggle && !status.empty()) {
		if (status == "disabled") item.push_back({ "Enable", "Turn it on (Claude Code keeps it for this project)", act([name](claude::AgentView& v) { v.mcp_toggle(name, true); }), true });
		else item.push_back({ "Disable", "Turn it off (Claude Code keeps it off for this project)", act([name](claude::AgentView& v) { v.mcp_toggle(name, false); }) });
	}
	if (it != live.end() && (it->second.tools > 0 || !it->second.tool_names.empty()))
		item.push_back({ "View tools", "The tools it gives the session", [this, index, name] { mcp_tools_of_ = name; mcp_detail(index); } });
	if (s.scope != "session") {
		item.push_back({ "Logs", "claude mcp get in a terminal: its command, its health, the error", [this, s] { open_terminal("MCP " + s.name, hub::mcp_get_command(s)); } });
		item.push_back({ "Open file", "The file it is declared in", [this, s] { app_.docs().open(s.source); modal_->close(); } });
	}
	if (!view && status == "needs-auth") item.push_back({ "Log in", "Claude Code with /mcp in a terminal: authenticate the server", [this] { open_terminal("Claude /mcp", "claude"); }, true });
	set_actions(std::move(item), global_actions_);
}

void Hub::open_terminal(const std::string& title, const std::string& typed) {
	const Rid t = app_.terminal().open(title, {}, project_root());
	if (t == R_INVALID_ID) {
		app_.status("Cannot open a terminal.");
		return;
	}
	modal_->close();
	// typed, not run: Enter is the user's
	app_.terminal().paste(t, typed);
	if (typed == "claude") app_.toast().show(Toast::Kind::Info, "In Claude Code, type /mcp and pick the server to log in.", {}, {}, 8.0);
}

// ------------------------------------------------------------------ skills

void Hub::fill_skills() {
	if (drafting_) {
		shown_.clear();
		list_->set_rows({});
		return;
	}
	skills_ = hub::all_skills(team::claude_dir(files::home()), project_roots(), editor_skills_dir());
	const std::string q = filter();
	std::vector<RichList::Row> rows;
	shown_.clear();
	std::string source;
	auto group = [](const std::string& s) {
		if (s == "user") return std::string("YOURS (~/.claude/skills)");
		if (s == "project") return std::string("THE PROJECT'S (.claude/skills)");
		if (s == "editor") return std::string("THE EDITOR'S (published with its plugin)");
		return "PLUGIN " + s;
	};
	for (size_t i = 0; i < skills_.size(); ++i) {
		const hub::SkillFile& s = skills_[i];
		if (!matches(q, { s.name, s.description, s.source })) continue;
		if (s.source != source) {
			source = s.source;
			rows.push_back(header_row("h-" + source, group(source)));
			shown_.push_back(kHeader);
		}
		RichList::Row r;
		r.key = files::generic(s.dir);
		RichList::Seg name = seg(s.name);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		RichList::Seg d = seg(s.description, RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		rows.push_back(std::move(r));
		shown_.push_back(i);
	}
	list_->set_empty_text(skills_.empty() ? "No skill yet. Finish a piece of work with Claude, then \"Save last turn as skill\"." : "Nothing matches the filter.");
	list_->set_rows(std::move(rows));
	set_status(std::format("{} skill{}", skills_.size(), skills_.size() == 1 ? "" : "s"));
	global_actions_ = { { "Save last turn as skill\xE2\x80\xA6", "A skill drafted from what Claude just did in the session in front", [this] { save_turn_as_skill(); }, true } };
	if (list_->selected() < 0) {
		for (size_t r = 0; r < shown_.size(); ++r)
			if (shown_[r] != kHeader) {
				list_->select(static_cast<int>(r));
				break;
			}
	}
	select_changed();
	if (shown_.empty()) {
		set_actions({}, global_actions_);
		show_markdown("Skills", "A **skill** is a procedure Claude follows when it applies (a `SKILL.md`: its name, when to use it, the steps).\n\n"
								"When a piece of work went well, **Save last turn as skill** drafts one from what Claude did; you review it and keep it "
								"in the project (`.claude/skills`, shared through git) or as yours (published with the editor's plugin).");
	}
}

void Hub::skill_detail(size_t index) {
	if (index >= skills_.size()) return;
	const hub::SkillFile s = skills_[index];
	std::string text;
	files::read(s.dir / "SKILL.md", text);
	// the frontmatter as a table, the body as it is
	std::string body = text;
	if (body.starts_with("---")) {
		const size_t end = body.find("\n---", 3);
		if (end != std::string::npos) body = body.substr(body.find('\n', end + 1) == std::string::npos ? body.size() : body.find('\n', end + 1) + 1);
	}
	const std::string md = "*" + md_escape(s.description) + "*\n\n`" + files::generic(s.dir / "SKILL.md") + "`\n\n---\n\n" + body;
	show_markdown(s.name + " \xC2\xB7 " + s.source, md);
	std::vector<Action> item{ { "Open SKILL.md", "Edit it in a tab", [this, s] {
								   app_.docs().open(s.dir / "SKILL.md");
								   modal_->close();
							   } } };
	if (s.source == "editor" || s.source == "project")
		item.push_back({ "Delete\xE2\x80\xA6", "Remove the skill's folder (asks first)", [this, s] {
							if (!ask("Delete skill", "Delete the skill " + s.name + " (" + files::generic(s.dir) + ")?")) return;
							std::error_code ec;
							fs::remove_all(s.dir, ec);
							fill();
						} });
	set_actions(std::move(item), global_actions_);
}

void Hub::save_turn_as_skill() {
	claude::AgentView* v = app_.claude().focus_view();
	if (!v) {
		app_.status("Save as skill: open the Claude session whose work you want to keep.");
		return;
	}
	const claude::Conversation& conv = v->session().conversation();
	const auto& blocks = conv.blocks();
	const auto turns = claude::turns_of(blocks);
	const claude::TurnInfo* turn = nullptr;
	for (auto it = turns.rbegin(); it != turns.rend(); ++it)
		if (it->finished() && it->steps > 0) {
			turn = &*it;
			break;
		}
	if (!turn) {
		app_.status("Save as skill: no finished turn with steps in this session yet.");
		return;
	}
	hub::TurnDigest d;
	for (size_t i = turn->first; i-- > 0;) {
		if (blocks[i].kind == claude::Block::Kind::User) {
			d.prompt = claude::without_image_lines(blocks[i].text);
			break;
		}
	}
	std::set<std::string> files_seen;
	for (size_t i = turn->first; i < turn->end && i < blocks.size(); ++i) {
		const claude::Block& b = blocks[i];
		if (b.kind == claude::Block::Kind::Tool) {
			if (b.tool_name == "TodoWrite" || b.tool_name == "TaskUpdate" || b.tool_name == "TaskCreate") continue;
			d.steps.emplace_back(b.tool_name, b.tool_arg);
			if (b.tool_name == "Bash" && !b.tool_arg.empty()) d.commands.push_back(b.tool_arg);
			if ((b.tool_name == "Edit" || b.tool_name == "Write" || b.tool_name == "MultiEdit") && files_seen.insert(b.tool_arg).second) d.files.push_back(b.tool_arg);
		}
	}
	if (turn->answer != claude::TurnInfo::kNone && turn->answer < blocks.size()) d.answer = blocks[turn->answer].text;
	draft_turn_ = d;
	if (!build()) return;
	importing_ = exporting_ = false;
	tab_ = Tab::Skills;
	for (const auto& [b, t] : tabs_) set_class(b, "active", t == Tab::Skills);
	modal_->set_title("Claude \xC2\xB7 New skill");
	modal_->open();
	start_draft(hub::skill_template(d), "from the last turn of " + v->session().cwd().filename().string());
}

void Hub::start_draft(std::string text, std::string origin) {
	drafting_ = true;
	draft_origin_ = std::move(origin);
	set_visible(Rwidget_find(root_, "hub.list.box"), false);
	shown_.clear();
	list_->set_empty_text("Review the draft on the right: the name, when to use it, the steps. Then save it.");
	list_->set_rows({});
	show_editor("New skill \xC2\xB7 " + draft_origin_, text);
	set_status("A template from the steps; \"Improve with Haiku\" asks a cheap model to generalize it (a few cents at most).");
	set_actions({ { "Save to project", "Into <project>/.claude/skills: shared through git", [this] { save_draft(true); }, true },
					{ "Save as mine", "Into the editor's skills: published to Claude Code with its plugin", [this] { save_draft(false); } },
					{ improving_ ? "Improving\xE2\x80\xA6" : "Improve with Haiku", "Asks claude -p --model haiku to write it from the turn", [this] { improve_draft(); } },
					{ "Cancel", "Drop the draft", [this] {
						 drafting_ = false;
						 fill();
					 } } },
		{});
}

void Hub::improve_draft() {
	if (improving_) return;
	const char* stand_in = brand::env("CLAUDE_CMD");
	if ((stand_in && *stand_in) || Process::which("claude").empty()) {
		set_status("Claude Code is not on the PATH: the template stays.");
		return;
	}
	improving_ = true;
	set_status("Haiku is writing the skill\xE2\x80\xA6");
	const std::string prompt = hub::skill_prompt(draft_turn_);
	const fs::path cwd = files::config_dir() / "cache" / "skill-draft";
	std::weak_ptr<bool> alive = alive_;
	run_async_slow([this, alive, prompt, cwd] {
		std::error_code ec;
		fs::create_directories(cwd, ec);
		// no tools, no MCP, nothing kept: an answer only
		const ProcessResult r = Process::run({ "claude", "-p", "--model", "haiku", "--tools", "", "--strict-mcp-config", "--no-session-persistence" }, cwd, prompt);
		const std::string skill = r.started && r.exit_code == 0 ? hub::skill_from_reply(r.out) : std::string();
		post_ui([this, alive, skill] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			improving_ = false;
			if (!drafting_) return;
			if (skill.empty()) {
				set_status("Haiku did not answer with a skill: the template stays.");
				return;
			}
			Rtext_editor_set_text(editor_, skill.c_str());
			set_status("Haiku's draft: review it, then save.");
		});
	});
}

void Hub::save_draft(bool into_project) {
	const std::string text = editor_text();
	if (const std::string problem = hub::skill_problem(text); !problem.empty()) {
		set_status(problem);
		app_.toast().show(Toast::Kind::Error, problem, {}, {}, 6.0);
		return;
	}
	const std::string name = hub::skill_header(text).first;
	fs::path dir;
	if (into_project) {
		const fs::path root = project_root();
		if (root.empty()) {
			set_status("No project is open: save it as yours.");
			return;
		}
		dir = root / ".claude" / "skills" / name;
	} else {
		dir = editor_skills_dir() / name;
	}
	std::error_code ec;
	if (fs::exists(dir / "SKILL.md", ec) && !ask("Replace skill", "A skill named " + name + " exists in " + files::generic(dir) + ". Replace it?"))
		return;
	fs::create_directories(dir, ec);
	if (!files::write(dir / "SKILL.md", text)) {
		set_status("Cannot write " + files::generic(dir / "SKILL.md"));
		return;
	}
	drafting_ = false;
	fill();
	if (into_project) {
		app_.toast().show(Toast::Kind::Info, "Skill " + name + " saved in the project (.claude/skills): commit it to share it.", "Open",
			[this, dir] { app_.docs().open(dir / "SKILL.md"); }, 8.0);
	} else {
		// Claude Code has it once the editor's plugin is published again
		app_.toast().show(Toast::Kind::Info, "Skill " + name + " saved. Publish it to Claude Code now (the editor's plugin)?", "Publish",
			[this] { app_.commands().run("claude.integration.install"); }, 12.0);
	}
}

// ------------------------------------------------------------------ memory

void Hub::fill_memory() {
	const auto& team = app_.team().members();
	const std::string q = filter();
	std::vector<RichList::Row> rows;
	shown_.clear();
	for (size_t i = 0; i < team.size(); ++i) {
		const team::Teammate& t = team[i];
		if (t.scope == team::Scope::Plugin || !t.enabled) continue;
		const std::string notes = app_.team().notes(t);
		if (!matches(q, { t.name, t.id, t.role, notes })) continue;
		size_t lines = 0;
		for (char c : notes) lines += c == '\n';
		RichList::Row r;
		r.key = t.id;
		RichList::Seg name = seg((t.emoji.empty() ? "" : t.emoji + " ") + (t.name.empty() ? t.id : t.name));
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(notes.empty() ? "no notes" : std::format("{} line{}", lines, lines == 1 ? "" : "s"), notes.empty() ? RichList::Tone::Faint : RichList::Tone::Accent));
		RichList::Seg role = seg(t.role.empty() ? t.description.substr(0, 80) : t.role, RichList::Tone::Dim);
		role.fill = true;
		r.line2.push_back(role);
		rows.push_back(std::move(r));
		shown_.push_back(i);
	}
	list_->set_empty_text("No bot matches.");
	list_->set_rows(std::move(rows));
	set_status("What each bot keeps between sessions: lines it saved (the remember tool) and yours. It is added to its instructions.");
	global_actions_ = {};
	if (list_->selected() < 0 && !shown_.empty()) list_->select(0);
	select_changed();
}

void Hub::memory_detail(size_t index) {
	const auto& team = app_.team().members();
	if (index >= team.size()) return;
	const team::Teammate t = team[index];
	const fs::path file = app_.team().notes_file(t);
	show_editor((t.name.empty() ? t.id : t.name) + " \xC2\xB7 " + files::generic(file), app_.team().notes(t));
	set_actions({ { "Save", "Keep these notes (its next session reads them)", [this, t, file] {
					  std::error_code ec;
					  fs::create_directories(file.parent_path(), ec);
					  if (files::write(file, editor_text())) {
						  set_status("Saved " + files::generic(file));
						  fill();
					  } else {
						  set_status("Cannot write " + files::generic(file));
					  }
				  }, true },
					{ "Revert", "Read the file again", [this, index] { memory_detail(index); } },
					{ "Clear\xE2\x80\xA6", "Forget everything it learned (asks first)", [this, t, file] {
						 if (!ask("Clear memory", "Forget every note of " + t.name + "?")) return;
						 files::write(file, "");
						 fill();
					 } } },
		{});
}

// ------------------------------------------------------------------ packs

std::map<std::string, std::string> Hub::existing_agents() const {
	std::map<std::string, std::string> out;
	for (const team::Teammate& t : app_.team().members())
		if (team::editor_own(t)) out[t.id] = team::to_markdown(t);
	return out;
}

std::map<std::string, std::string> Hub::existing_skills() const {
	std::map<std::string, std::string> out;
	std::error_code error;
	if (!fs::is_directory(editor_skills_dir(), error)) return out;
	for (const auto& e : fs::directory_iterator(editor_skills_dir(), error)) {
		std::string text;
		if (files::read(e.path() / "SKILL.md", text)) out[e.path().filename().string()] = text;
	}
	return out;
}

void Hub::fill_packs() {
	const std::string q = filter();
	std::vector<RichList::Row> rows;
	shown_.clear();
	if (exporting_) {
		rows.push_back(header_row("h-agents", "BOTS TO EXPORT"));
		shown_.push_back(kHeader);
		for (size_t i = 0; i < export_agents_.size(); ++i) {
			const team::Teammate* t = app_.team().find(export_agents_[i].first);
			if (!t || !matches(q, { t->name, t->id })) continue;
			RichList::Row r;
			r.key = "a:" + t->id;
			RichList::Seg tick = seg(export_agents_[i].second ? "\xE2\x98\x91" : "\xE2\x98\x90", export_agents_[i].second ? RichList::Tone::Accent : RichList::Tone::Dim);
			tick.action = "tick";
			r.line1.push_back(tick);
			RichList::Seg name = seg((t->emoji.empty() ? "" : t->emoji + " ") + (t->name.empty() ? t->id : t->name));
			name.fill = true;
			r.line1.push_back(name);
			r.line1.push_back(chip(t->scope == team::Scope::Project ? "project" : t->scope == team::Scope::User ? "~/.claude" : "editor", RichList::Tone::Faint));
			rows.push_back(std::move(r));
			shown_.push_back(i);
		}
		rows.push_back(header_row("h-skills", "SKILLS TO EXPORT"));
		shown_.push_back(kHeader);
		for (size_t i = 0; i < export_skills_.size(); ++i) {
			if (!matches(q, { fs::path(export_skills_[i].first).filename().string() })) continue;
			RichList::Row r;
			r.key = "s:" + export_skills_[i].first;
			RichList::Seg tick = seg(export_skills_[i].second ? "\xE2\x98\x91" : "\xE2\x98\x90", export_skills_[i].second ? RichList::Tone::Accent : RichList::Tone::Dim);
			tick.action = "tick";
			r.line1.push_back(tick);
			RichList::Seg name = seg(fs::path(export_skills_[i].first).filename().string());
			name.fill = true;
			r.line1.push_back(name);
			rows.push_back(std::move(r));
			shown_.push_back(export_agents_.size() + i);
		}
		list_->set_rows(std::move(rows));
		size_t n = 0;
		for (const auto& a : export_agents_) n += a.second;
		for (const auto& s : export_skills_) n += s.second;
		set_status(std::format("{} ticked \xC2\xB7 a click on the box ticks it", n));
		show_markdown("Export", "Tick the bots (with their mascot, color and tone) and skills to put in the pack.\n\n"
								"- **Save pack\xE2\x80\xA6**: one `.cedpack` file (JSON, text only) to send or keep.\n"
								"- **Into the project**: the agents into `.claude/agents` and the skills into `.claude/skills` of the project, "
								"so everyone who clones it has them (commit them).");
		set_actions({ { "Save pack\xE2\x80\xA6", "Write a .cedpack file", [this] { export_pack(false); }, true },
						{ "Into the project", "Write them into the project's .claude folder (asks first)", [this] { export_pack(true); } },
						{ "Cancel", "", [this] {
							 exporting_ = false;
							 fill();
						 } } },
			{});
		return;
	}
	// the starter pack, then the templates
	rows.push_back(header_row("h-starter", "STARTER PACK"));
	shown_.push_back(kHeader);
	{
		RichList::Row r;
		r.key = "starter";
		RichList::Seg name = seg("Revi, Fixo, N\xC3\xB3, Bugsy, Testa, Lancha");
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(app_.team().starter_pack() ? "on" : "off", app_.team().starter_pack() ? RichList::Tone::Success : RichList::Tone::Faint));
		RichList::Seg d = seg("reviewer, build fixer, conflict resolver, investigator, test writer, release", RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		rows.push_back(std::move(r));
		shown_.push_back(1000000);
	}
	rows.push_back(header_row("h-templates", "TEMPLATES"));
	shown_.push_back(kHeader);
	const auto& list = hub::templates();
	for (size_t i = 0; i < list.size(); ++i) {
		const team::Teammate& t = list[i].teammate;
		if (!matches(q, { t.name, t.role, list[i].why })) continue;
		RichList::Row r;
		r.key = "t:" + t.id;
		RichList::Seg name = seg(t.emoji + " " + t.name + " \xC2\xB7 " + t.role);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		const bool added = app_.team().find(t.id) != nullptr;
		r.line1.push_back(chip(added ? "added" : "off", added ? RichList::Tone::Success : RichList::Tone::Faint));
		RichList::Seg d = seg(list[i].why, RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		rows.push_back(std::move(r));
		shown_.push_back(i);
	}
	list_->set_empty_text("Nothing matches the filter.");
	list_->set_rows(std::move(rows));
	set_status("Templates are off until you add one. A pack is text only: importing never runs anything.");
	global_actions_ = {
		{ "Export\xE2\x80\xA6", "Bots and skills to a .cedpack file or into the project", [this] {
			 exporting_ = true;
			 export_agents_.clear();
			 export_skills_.clear();
			 for (const team::Teammate& t : app_.team().members())
				 if (t.scope != team::Scope::Plugin && !t.orchestrator && t.enabled) export_agents_.emplace_back(t.id, t.scope == team::Scope::Personal);
			 for (const hub::SkillFile& s : hub::all_skills(team::claude_dir(files::home()), project_roots(), editor_skills_dir()))
				 if (s.source == "user" || s.source == "project" || s.source == "editor") export_skills_.emplace_back(files::generic(s.dir), s.source == "editor");
			 fill();
		 } },
		{ "Import file\xE2\x80\xA6", "A .cedpack file", [this] { import_from_file(); } },
		{ "Import URL\xE2\x80\xA6", "A .cedpack at an https address", [this] { import_from_url(false); } },
		{ "Import git\xE2\x80\xA6", "A git repository's .claude/agents and .claude/skills (cloned to a temporary folder)", [this] { import_from_url(true); } },
	};
	if (list_->selected() < 0 || list_->selected() >= static_cast<int>(shown_.size())) list_->select(1);
	select_changed();
}

void Hub::template_detail(size_t index) {
	if (index == 1000000) {
		const bool on = app_.team().starter_pack();
		show_markdown("Starter pack", "Six specialists that come with the editor, each doing one thing: **Revi** reviews, **Fixo** fixes builds, "
									  "**N\xC3\xB3** resolves conflicts, **Bugsy** investigates, **Testa** writes tests, **Lancha** prepares releases.\n\n"
									  "Off by default: your own bots and Maestro are the team until you turn it on.");
		set_actions({ { on ? "Turn off" : "Turn on", "", [this, on] {
						  app_.team().set_starter_pack(!on);
						  fill();
					  }, !on } },
			global_actions_);
		return;
	}
	const auto& list = hub::templates();
	if (index >= list.size()) return;
	const hub::Template tpl = list[index];
	const bool added = app_.team().find(tpl.teammate.id) != nullptr;
	show_markdown(tpl.teammate.name + " \xC2\xB7 " + tpl.teammate.role,
		"*" + tpl.why + "*\n\n**When Claude delegates to it:** " + tpl.teammate.description + "\n\n**Tools:** " +
			[&] {
				std::string s;
				for (const auto& t : tpl.teammate.tools) s += (s.empty() ? "" : ", ") + t;
				return s;
			}() + "\n\n---\n\n" +
			tpl.teammate.instructions);
	set_actions({ { added ? "Added" : "Add to my team", "A personal bot (<config>/teammates): edit it in Team afterwards", [this, tpl, added] {
					  if (added) return;
					  std::string error;
					  team::Teammate t = tpl.teammate;
					  t.enabled = true;
					  if (!app_.team().save(t, error)) {
						  app_.toast().show(Toast::Kind::Error, "Cannot add " + t.name + ": " + error, {}, {}, 6.0);
						  return;
					  }
					  app_.toast().show(Toast::Kind::Info, t.emoji + " " + t.name + " joined the team: Maestro can delegate to it from the next session.", {}, {}, 6.0);
					  fill();
				  }, !added } },
		global_actions_);
}

void Hub::export_pack(bool into_project) {
	hub::Pack pack;
	pack.name = app_.workspace().current_root().filename().string() + " team";
	for (const auto& [id, on] : export_agents_) {
		if (!on) continue;
		const team::Teammate* t = app_.team().find(id);
		if (!t) continue;
		std::string text;
		// the user's / project's agent file as it is; the editor's with its look
		if (!team::editor_own(*t) && !t->file.empty() && files::read(t->file, text)) {}
		else text = team::to_markdown(*t);
		pack.agents.push_back({ t->id, text });
	}
	for (const auto& [dir, on] : export_skills_) {
		if (!on) continue;
		hub::PackSkill s = hub::read_skill_folder(dir, fs::path(dir).filename().string());
		if (!s.files.empty() && s.files.front().first == "SKILL.md") pack.skills.push_back(std::move(s));
	}
	if (pack.agents.empty() && pack.skills.empty()) {
		set_status("Tick at least one bot or skill.");
		return;
	}
	if (into_project) {
		const fs::path root = project_root();
		if (root.empty()) {
			set_status("No project is open.");
			return;
		}
		if (!ask("Into the project",
				std::format("Write {} agent file(s) into {}/.claude/agents and {} skill(s) into .claude/skills? Existing files of the same name are replaced.",
					pack.agents.size(), files::generic(root), pack.skills.size())))
			return;
		std::error_code ec;
		for (const hub::PackAgent& a : pack.agents) {
			fs::create_directories(root / ".claude" / "agents", ec);
			files::write(root / ".claude" / "agents" / (a.id + ".md"), a.text);
		}
		for (const hub::PackSkill& s : pack.skills)
			for (const auto& [path, text] : s.files) {
				const fs::path f = root / ".claude" / "skills" / s.name / path;
				fs::create_directories(f.parent_path(), ec);
				files::write(f, text);
			}
		exporting_ = false;
		app_.team().reload();
		fill();
		app_.toast().show(Toast::Kind::Info, "Written into the project's .claude folder: commit it to share the team.", {}, {}, 8.0);
		return;
	}
	RFileDialogDesc desc{};
	const std::string name = hub::skill_slug(pack.name) + ".cedpack";
	desc.parent = app_.window();
	desc.title = "Save the pack";
	desc.file_name = name.c_str();
	static const RFileFilter filter{ "Odin pack", "*.cedpack" };
	desc.filters = &filter;
	desc.filter_count = 1;
	const crash::UiWait ui_wait; // a native modal: no hang report while it is open
	const char* chosen = test_export_path_.empty() ? Rfile_dialog_save(&desc) : test_export_path_.c_str();
	if (!chosen) return;
	if (!files::write(chosen, hub::pack_to_json(pack))) {
		set_status(std::string("Cannot write ") + chosen);
		return;
	}
	exporting_ = false;
	fill();
	app_.toast().show(Toast::Kind::Info, std::format("Pack saved: {} bot(s), {} skill(s).", pack.agents.size(), pack.skills.size()), {}, {}, 6.0);
}

void Hub::import_from_file() {
	RFileDialogDesc desc{};
	desc.parent = app_.window();
	desc.title = "Import a pack";
	static const RFileFilter filter{ "Odin pack", "*.cedpack;*.json" };
	desc.filters = &filter;
	desc.filter_count = 1;
	const crash::UiWait ui_wait; // a native modal: no hang report while it is open
	const char* chosen = Rfile_dialog_open(&desc);
	if (!chosen) return;
	std::string text, error;
	if (!files::read(chosen, text)) {
		set_status(std::string("Cannot read ") + chosen);
		return;
	}
	auto pack = hub::pack_from_json(text, error);
	if (!pack) {
		app_.toast().show(Toast::Kind::Error, error, {}, {}, 8.0);
		return;
	}
	load_pack(std::move(*pack), fs::path(chosen).filename().string());
}

void Hub::import_from_url(bool git) {
	const auto url = prompt_text(app_.window(), git ? "Import from git" : "Import from a URL",
		git ? "Repository (https or ssh): its .claude/agents and .claude/skills are read" : "Address of a .cedpack file (https)", "");
	if (!url || url->empty()) return;
	const std::string address = *url;
	if (!git && !address.starts_with("https://")) {
		set_status("Only https addresses.");
		return;
	}
	set_status((git ? "Cloning " : "Downloading ") + address + "\xE2\x80\xA6");
	std::weak_ptr<bool> alive = alive_;
	run_async_slow([this, alive, address, git] {
		std::optional<hub::Pack> pack;
		std::string error;
		if (git) {
			const fs::path tmp = fs::temp_directory_path() / std::format("ced-pack-{}", std::chrono::steady_clock::now().time_since_epoch().count());
			// a shallow clone: files only (a clone runs none of the repository's hooks)
			const ProcessResult r = Process::run({ "git", "clone", "--depth", "1", "--quiet", "--no-tags", address, files::generic(tmp) }, fs::temp_directory_path());
			if (!r.started) error = "git is not installed.";
			else if (r.exit_code != 0) error = "git clone failed: " + r.err.substr(0, 300);
			else {
				hub::Pack p = hub::pack_from_folder(tmp / ".claude" / "agents", tmp / ".claude" / "skills", fs::path(address).stem().string());
				if (p.agents.empty() && p.skills.empty()) p = hub::pack_from_folder(tmp / "agents", tmp / "skills", fs::path(address).stem().string());
				if (p.agents.empty() && p.skills.empty()) error = "The repository has no .claude/agents or .claude/skills.";
				else pack = std::move(p);
			}
			std::error_code ec;
			fs::remove_all(tmp, ec);
		} else {
			const ProcessResult r = Process::run({ "curl", "-fsSL", "--max-time", "30", "--max-filesize", "8388608", "--proto", "=https", address }, fs::temp_directory_path());
			if (!r.started) error = "curl is not installed.";
			else if (r.exit_code != 0) error = "Download failed: " + r.err.substr(0, 300);
			else pack = hub::pack_from_json(r.out, error);
		}
		post_ui([this, alive, pack = std::move(pack), error, address]() mutable {
			const auto a = alive.lock();
			if (!a || !*a) return;
			if (!pack) {
				set_status(error);
				app_.toast().show(Toast::Kind::Error, error, {}, {}, 8.0);
				return;
			}
			load_pack(std::move(*pack), address);
		});
	});
}

void Hub::load_pack(hub::Pack pack, std::string origin) {
	pack_ = std::move(pack);
	pack_origin_ = std::move(origin);
	plan_ = hub::plan_import(pack_, existing_agents(), existing_skills());
	include_.assign(plan_.size(), true);
	for (size_t i = 0; i < plan_.size(); ++i) include_[i] = plan_[i].action != hub::ImportItem::Action::Same;
	importing_ = true;
	exporting_ = false;
	if (!build()) return;
	tab_ = Tab::Packs;
	for (const auto& [b, t] : tabs_) set_class(b, "active", t == Tab::Packs);
	if (!modal_->visible()) modal_->open();
	list_->select(-1);
	fill();
}

void Hub::fill_import() {
	std::vector<RichList::Row> rows;
	shown_.clear();
	rows.push_back(header_row("h-pack", (pack_.name.empty() ? std::string("PACK") : pack_.name) + " \xC2\xB7 " + pack_origin_));
	shown_.push_back(kHeader);
	size_t n = 0;
	for (size_t i = 0; i < plan_.size(); ++i) {
		const hub::ImportItem& item = plan_[i];
		RichList::Row r;
		r.key = std::format("{}:{}", static_cast<int>(item.kind), item.name);
		RichList::Seg tick = seg(include_[i] ? "\xE2\x98\x91" : "\xE2\x98\x90", include_[i] ? RichList::Tone::Accent : RichList::Tone::Dim);
		tick.action = "include";
		tick.tip = "Import it or not";
		r.line1.push_back(tick);
		RichList::Seg name = seg((item.kind == hub::ImportItem::Kind::Agent ? "\xF0\x9F\xA4\x96 " : "\xF0\x9F\x93\x98 ") + item.name);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		const bool replace = item.action == hub::ImportItem::Action::Replace;
		r.line1.push_back(chip(item.action == hub::ImportItem::Action::New ? "new" : replace ? "replaces" : "same",
			item.action == hub::ImportItem::Action::New ? RichList::Tone::Success : replace ? RichList::Tone::Warning : RichList::Tone::Faint));
		RichList::Seg note = seg(item.note, item.note.find("scripts") != std::string::npos ? RichList::Tone::Warning : RichList::Tone::Dim);
		note.fill = true;
		r.line2.push_back(note);
		rows.push_back(std::move(r));
		shown_.push_back(i);
		n += include_[i];
	}
	list_->set_rows(std::move(rows));
	set_status(std::format("{} of {} ticked \xC2\xB7 bots go to your personal ones, skills to the editor's (published with its plugin). Nothing is run.", n, plan_.size()));
	if (list_->selected() < 1 && shown_.size() > 1) list_->select(1);
	select_changed();
	set_actions({ { "Import ticked", "Write them (asks first)", [this] { apply_import(); }, true },
					{ "Cancel", "", [this] {
						 importing_ = false;
						 fill();
					 } } },
		{});
}

void Hub::apply_import() {
	size_t agents = 0, skills = 0, replaced = 0;
	for (size_t i = 0; i < plan_.size(); ++i) {
		if (!include_[i]) continue;
		(plan_[i].kind == hub::ImportItem::Kind::Agent ? agents : skills)++;
		replaced += plan_[i].action == hub::ImportItem::Action::Replace;
	}
	if (agents + skills == 0) {
		set_status("Nothing ticked.");
		return;
	}
	if (!ask("Import",
			std::format("Import {} bot(s) and {} skill(s){}? Nothing of the pack is run.", agents, skills,
				replaced ? std::format(" ({} replace yours)", replaced) : std::string())))
		return;
	std::error_code ec;
	for (size_t i = 0; i < plan_.size(); ++i) {
		if (!include_[i]) continue;
		const hub::ImportItem& item = plan_[i];
		if (item.kind == hub::ImportItem::Kind::Agent) {
			fs::create_directories(personal_agents_dir(), ec);
			files::write(personal_agents_dir() / (item.name + ".md"), pack_.agents[item.index].text);
		} else {
			const hub::PackSkill& s = pack_.skills[item.index];
			for (const auto& [path, text] : s.files) {
				const fs::path f = editor_skills_dir() / s.name / path;
				fs::create_directories(f.parent_path(), ec);
				files::write(f, text);
			}
		}
	}
	importing_ = false;
	app_.team().reload();
	fill();
	app_.toast().show(Toast::Kind::Info, std::format("Imported {} bot(s) and {} skill(s).", agents, skills), skills ? "Publish skills" : "",
		skills ? std::function<void()>([this] { app_.commands().run("claude.integration.install"); }) : std::function<void()>(), 10.0);
}

// ------------------------------------------------------------------ previews

// ------------------------------------------------------------------ Kiro

void Hub::fill_kiro() {
	const fs::path home = files::home(), kdir = engine::kiro::kiro_dir(home);
	const std::vector<fs::path> roots = project_roots();
	kiro_specs_ = engine::kiro::specs(roots);
	kiro_steering_ = engine::kiro::steering(kdir, roots);
	kiro_agents_ = engine::kiro::agents(kdir, roots);
	const std::string q = filter();
	std::vector<RichList::Row> rows;
	shown_.clear();
	kiro_rows_.clear();
	auto add = [&](RichList::Row r, KiroRow k) {
		rows.push_back(std::move(r));
		shown_.push_back(kiro_rows_.size());
		kiro_rows_.push_back(k);
	};
	if (!kiro_specs_.empty()) {
		rows.push_back(header_row("h-specs", "SPECS (.kiro/specs)"));
		shown_.push_back(kHeader);
	}
	for (size_t i = 0; i < kiro_specs_.size(); ++i) {
		const engine::kiro::Spec& sp = kiro_specs_[i];
		if (!matches(q, { sp.name, sp.project.filename().string() })) {
			bool any = false;
			for (const auto& t : sp.task_list) any = any || matches(q, { t.text });
			if (!any) continue;
		}
		RichList::Row r;
		r.key = "spec:" + files::generic(sp.dir);
		RichList::Seg name = seg(sp.name);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(std::format("{}/{}", sp.done, sp.total), sp.total > 0 && sp.done == sp.total ? RichList::Tone::Success : RichList::Tone::Accent));
		RichList::Seg where = seg(sp.project.filename().string(), RichList::Tone::Dim);
		where.fill = true;
		r.line2.push_back(where);
		if (sp.requirements.empty()) r.line2.push_back(chip("no requirements", RichList::Tone::Faint));
		if (sp.design.empty()) r.line2.push_back(chip("no design", RichList::Tone::Faint));
		add(std::move(r), { KiroRow::Kind::Spec, i, 0 });
		for (size_t t = 0; t < sp.task_list.size(); ++t) {
			const engine::kiro::SpecTask& task = sp.task_list[t];
			if (!matches(q, { task.text, sp.name })) continue;
			RichList::Row tr;
			tr.key = r.key + ":" + std::to_string(t);
			RichList::Seg dot = seg("", task.done ? RichList::Tone::Success : task.in_progress ? RichList::Tone::Warning : RichList::Tone::Faint);
			dot.dot = true;
			dot.tip = task.done ? "done" : task.in_progress ? "in progress" : "to do";
			tr.line1.push_back(dot);
			RichList::Seg text = seg(std::string(static_cast<size_t>(task.depth) * 3, ' ') + task.id + "  " + task.text, task.done ? RichList::Tone::Dim : RichList::Tone::Text);
			text.fill = true;
			tr.line1.push_back(text);
			if (task.optional) tr.line1.push_back(chip("optional", RichList::Tone::Faint));
			add(std::move(tr), { KiroRow::Kind::Task, i, t });
		}
	}
	if (!kiro_steering_.empty()) {
		rows.push_back(header_row("h-steering", "STEERING"));
		shown_.push_back(kHeader);
	}
	for (size_t i = 0; i < kiro_steering_.size(); ++i) {
		const auto& st = kiro_steering_[i];
		if (!matches(q, { st.name, st.scope })) continue;
		RichList::Row r;
		r.key = "steer:" + files::generic(st.file);
		RichList::Seg name = seg(st.name);
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(st.scope, RichList::Tone::Faint));
		if (!st.inclusion.empty() && st.inclusion != "always") r.line1.push_back(chip(st.inclusion, RichList::Tone::Dim));
		add(std::move(r), { KiroRow::Kind::Steering, i, 0 });
	}
	// the user's Kiro agents, and the editor's teammates as published for Kiro
	std::vector<team::Teammate> published;
	{
		std::error_code ec;
		for (const team::Teammate& t : app_.team().members()) {
			if (fs::exists(kdir / "agents" / engine::kiro::agent_file_name(t.id), ec)) published.push_back(t);
		}
	}
	if (!kiro_agents_.empty() || !published.empty()) {
		rows.push_back(header_row("h-agents", "KIRO AGENTS"));
		shown_.push_back(kHeader);
	}
	const size_t own = kiro_agents_.size();
	for (const team::Teammate& t : published) {
		team::Teammate copy = t;
		copy.id = std::string(engine::kiro::kAgentPrefix) + t.id;
		copy.scope = team::Scope::Personal;
		kiro_agents_.push_back(std::move(copy));
	}
	for (size_t i = 0; i < kiro_agents_.size(); ++i) {
		const team::Teammate& a = kiro_agents_[i];
		if (!matches(q, { a.id, a.description })) continue;
		RichList::Row r;
		r.key = "agent:" + a.id;
		RichList::Seg name = seg(a.id);
		name.bold = i >= own;
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(i >= own ? "editor team" : a.scope == team::Scope::Project ? "project" : "yours", i >= own ? RichList::Tone::Accent : RichList::Tone::Faint));
		RichList::Seg d = seg(a.description, RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		add(std::move(r), { KiroRow::Kind::Agent, i, 0 });
	}
	const engine::Engine& kiro = engine::Registry::get().engine("kiro");
	const bool installed = kiro.id() == "kiro" && kiro.available();
	list_->set_empty_text("No Kiro spec, steering file or agent in these projects yet.");
	list_->set_rows(std::move(rows));
	set_status(std::format("{} spec{} \xC2\xB7 {} steering file{} \xC2\xB7 {} agent{} \xC2\xB7 Kiro CLI {}", kiro_specs_.size(), kiro_specs_.size() == 1 ? "" : "s",
		kiro_steering_.size(), kiro_steering_.size() == 1 ? "" : "s", kiro_agents_.size(), kiro_agents_.size() == 1 ? "" : "s",
		installed ? "found" : "not on the PATH"));
	global_actions_ = {
		{ "New Kiro session", "A session on Kiro (kiro-cli acp) in a folder you pick", [this] {
			 modal_->close();
			 app_.commands().run("ai.new.kiro");
		 } },
		{ published.empty() ? "Publish team to Kiro" : "Update team in Kiro",
			"Your bots (Maestro and the others) as Kiro agents: odin-*.json in ~/.kiro/agents (only those files)",
			[this] { publish_kiro_team(true); } },
	};
	if (!published.empty())
		global_actions_.push_back({ "Remove team from Kiro", "Deletes the editor's odin-*.json (and custom-editor-*.json of before the rename) from ~/.kiro/agents (nothing else)", [this] { publish_kiro_team(false); } });
	if (list_->selected() < 0) {
		for (size_t r = 0; r < shown_.size(); ++r)
			if (shown_[r] != kHeader) {
				list_->select(static_cast<int>(r));
				break;
			}
	}
	select_changed();
	if (shown_.empty() || kiro_rows_.empty()) {
		set_actions({}, global_actions_);
		show_markdown("Kiro",
			"Kiro's specs (`.kiro/specs/<name>/requirements.md`, `design.md`, `tasks.md`), steering files (`.kiro/steering`, "
			"`~/.kiro/steering`) and agents (`.kiro/agents`, `~/.kiro/agents`) of your projects show here.\n\n"
			"A session on Kiro: **AI: New Session with Another Engine...** \xE2\x86\x92 Kiro (it runs `kiro-cli acp`; sign in once with `kiro-cli login`).");
	}
}

void Hub::kiro_detail(size_t index) {
	if (index >= kiro_rows_.size()) return;
	const KiroRow row = kiro_rows_[index];
	auto file_text = [](const fs::path& p) {
		std::string t;
		if (!p.empty()) files::read(p, t);
		return t;
	};
	std::vector<Action> item;
	auto open_action = [&](const char* label, fs::path p) {
		if (!p.empty()) item.push_back({ label, files::generic(p), [this, p] {
											app_.docs().open(p);
											modal_->close();
										} });
	};
	if (row.kind == KiroRow::Kind::Spec || row.kind == KiroRow::Kind::Task) {
		const engine::kiro::Spec sp = kiro_specs_[row.index];
		std::string md;
		if (row.kind == KiroRow::Kind::Task && row.task < sp.task_list.size()) {
			const engine::kiro::SpecTask t = sp.task_list[row.task];
			md += std::format("**Task {}** \xC2\xB7 {}\n\n{}\n\n", t.id, t.done ? "done" : t.in_progress ? "in progress" : "to do", t.text);
			if (!t.details.empty()) md += t.details + "\n\n";
			md += "---\n\n";
			item.push_back({ "Run with agent", "The task, with the spec's files, drafted in the composer of the session in front (you send it)", [this, sp, t] {
								app_.claude().draft_prompt(engine::kiro::task_prompt(sp, t), sp.project);
								modal_->close();
							}, !t.done });
		} else {
			// the next task to do
			for (const auto& t : sp.task_list) {
				if (t.done || t.optional) continue;
				item.push_back({ "Run next task", std::format("Task {}: {}", t.id, t.text), [this, sp, t] {
									app_.claude().draft_prompt(engine::kiro::task_prompt(sp, t), sp.project);
									modal_->close();
								}, true });
				break;
			}
		}
		md += std::format("# {} \xC2\xB7 {}/{} tasks done\n\n", sp.name, sp.done, sp.total);
		if (const std::string r = file_text(sp.requirements); !r.empty()) md += r + "\n\n---\n\n";
		if (const std::string d = file_text(sp.design); !d.empty()) md += d + "\n\n---\n\n";
		if (const std::string t = file_text(sp.tasks); !t.empty()) md += t;
		show_markdown(sp.name, md);
		open_action("Open tasks", sp.tasks);
		open_action("Open design", sp.design);
		open_action("Open requirements", sp.requirements);
	} else if (row.kind == KiroRow::Kind::Steering) {
		const auto st = kiro_steering_[row.index];
		show_markdown(st.name + " \xC2\xB7 steering (" + st.scope + ")", file_text(st.file));
		open_action("Open file", st.file);
	} else {
		const team::Teammate a = kiro_agents_[row.index];
		std::string md = "| Agent | `" + a.id + "` |\n| --- | --- |\n| What for | " + md_escape(a.description) + " |\n";
		if (!a.model.empty()) md += "| Model | " + a.model + " |\n";
		if (!a.file.empty()) md += "| File | `" + files::generic(a.file) + "` |\n";
		md += "\n" + a.instructions.substr(0, 20000);
		show_markdown(a.id, md);
		open_action("Open file", a.file);
	}
	set_actions(std::move(item), global_actions_);
}

void Hub::publish_kiro_team(bool publish) {
	const fs::path dir = engine::kiro::kiro_dir(files::home()) / "agents";
	Team& team = app_.team();
	std::error_code ec;
	if (!publish) {
		int removed = 0;
		for (const auto& entry : fs::directory_iterator(dir, ec)) {
			const std::string name = entry.path().filename().string();
			if (engine::kiro::own_agent_file(name) && fs::remove(entry.path(), ec)) ++removed;
		}
		app_.toast().show(Toast::Kind::Info, std::format("Removed {} of the editor's agents from {}", removed, files::generic(dir)), {}, {}, 4.0);
		if (modal_ && modal_->visible() && tab_ == Tab::Kiro) fill();
		return;
	}
	std::vector<const team::Teammate*> own;
	for (const team::Teammate& t : team.members()) {
		if (t.enabled && (t.scope == team::Scope::BuiltIn || t.scope == team::Scope::Personal)) own.push_back(&t);
	}
	if (!ask("Publish the team to Kiro",
			std::format("Write {} agent file{} (odin-*.json) into {}?\n\nOnly those files are written; your own Kiro agents are not touched.",
				own.size(), own.size() == 1 ? "" : "s", files::generic(dir))))
		return;
	fs::create_directories(dir, ec);
	const std::vector<fs::path> roots = project_roots();
	const std::vector<team::Teammate> user_agents = engine::kiro::agents(engine::kiro::kiro_dir(files::home()), roots);
	int written = 0;
	for (const team::Teammate* t : own) {
		std::string prompt = team::full_prompt(*t, team.notes_file(*t), team.notes(*t));
		if (t->orchestrator) prompt += engine::kiro::maestro_kiro_section(team.members(), user_agents);
		const Json j = engine::kiro::agent_json(*t, prompt);
		if (files::write(dir / engine::kiro::agent_file_name(t->id), claude::pretty_json(j))) {
			++written;
			fs::remove(dir / engine::kiro::legacy_agent_file_name(t->id), ec); // its file of before the rename
		}
	}
	app_.toast().show(Toast::Kind::Info,
		std::format("{} bot{} published to Kiro ({}); a Kiro session as Maestro uses odin-maestro", written, written == 1 ? "" : "s", files::generic(dir)), {}, {}, 6.0);
	if (modal_ && modal_->visible() && tab_ == Tab::Kiro) fill();
}


// ------------------------------------------------------------------ team workspace

namespace {

constexpr size_t kTeamRow = 2000000, kMemberRow = 3000000, kAssetRow = 4000000, kLocalRow = 5000000;

const char* kTeamUpsell =
	"**Team Workspace** is for companies: one place for your team's shared setup, so every developer starts with the same bots and guardrails.\n\n"
	"- **Bots**: their instructions, mascot, color and tone\n"
	"- **Skills**: the team's SKILL.md folders\n"
	"- **Approval rules**: what Claude may run without asking, the same for everyone\n"
	"- **Routine templates**: the routines the team relies on (they arrive turned off)\n\n"
	"Admins publish, members pull, every version is kept. It comes with a **Team plan**; everything else in Odin stays free, with or without an account.";

std::string role_chip(const std::string& role) { return role == "admin" ? "admin" : "member"; }

} // namespace

void Hub::load_team(bool force) {
	if (team_loading_ || (team_loaded_ && !force)) return;
	team_loading_ = true;
	team_error_.clear();
	app_.account().team_info([this](account::CallResult r, account::TeamInfo info) {
		team_loading_ = false;
		team_loaded_ = true;
		if (r.ok) team_ = std::move(info);
		else {
			team_ = {};
			team_error_ = r.message.empty() ? r.status : r.message;
		}
		if (modal_ && modal_->visible() && tab_ == Tab::Team) fill();
	});
}

void Hub::pull_team() {
	Account& acct = app_.account();
	if (!acct.entitled("team_workspace")) {
		open(Tab::Team);
		return;
	}
	if (team_busy_) return;
	team_busy_ = true;
	set_status("Pulling the team's assets\xE2\x80\xA6");
	acct.team_pull([this](account::CallResult r, account::ApplyReport report) {
		team_busy_ = false;
		if (!r.ok) {
			team_note_ = "Pull failed: " + (r.message.empty() ? r.status : r.message);
			app_.toast().show(Toast::Kind::Error, team_note_);
		} else {
			team_note_ = "Pulled: " + report.summary();
			for (const std::string& n : report.notes) team_note_ += "\n- " + n;
			// what changed on disk, read again
			app_.team().reload();
			app_.claude().approvals().reload();
			app_.routines().reload();
			app_.toast().show(Toast::Kind::Info, "Team Workspace: " + report.summary());
		}
		team_loaded_ = false;
		if (modal_ && modal_->visible() && tab_ == Tab::Team) fill();
	});
}

void Hub::publish_team() {
	std::vector<account::TeamAsset> chosen;
	for (size_t i = 0; i < team_local_.size() && i < team_ticks_.size(); ++i) {
		if (!team_ticks_[i]) continue;
		account::TeamAsset a = team_local_[i];
		// the version this computer last saw: the backend refuses to overwrite a newer one
		for (const account::TeamAsset& t : team_.assets)
			if (t.kind == a.kind && t.name == a.name) a.version = t.version;
		chosen.push_back(std::move(a));
	}
	if (chosen.empty()) {
		set_status("Tick what to publish first (a click on its box).");
		return;
	}
	if (!confirm(app_.window(), "Publish to the team", std::format("Publish {} item{} to the Team Workspace of {}? Every member gets them on their next pull.",
														chosen.size(), chosen.size() == 1 ? "" : "s", team_.name)))
		return;
	team_busy_ = true;
	set_status("Publishing\xE2\x80\xA6");
	app_.account().team_push(std::move(chosen), [this](account::CallResult r) {
		team_busy_ = false;
		if (!r.ok) {
			team_note_ = r.status == "FAILED_PRECONDITION" ? "Someone published a newer version meanwhile: pull first, then publish again."
														   : "Publish failed: " + (r.message.empty() ? r.status : r.message);
			app_.toast().show(Toast::Kind::Error, team_note_);
		} else {
			const size_t pushed = r.result["pushed"].size(), skipped = r.result["skipped"].size();
			team_note_ = std::format("Published {} item{}{}.", pushed, pushed == 1 ? "" : "s", skipped ? std::format(" ({} unchanged)", skipped) : "");
			app_.toast().show(Toast::Kind::Info, "Team Workspace: " + team_note_);
			std::fill(team_ticks_.begin(), team_ticks_.end(), false);
		}
		team_loaded_ = false;
		if (modal_ && modal_->visible() && tab_ == Tab::Team) fill();
	});
}

void Hub::fill_team() {
	Account& acct = app_.account();
	std::vector<RichList::Row> rows;
	shown_.clear();
	auto account_action = Action{ "Account\xE2\x80\xA6", "Settings \xE2\x80\xBA Account", [this] {
									 modal_->close();
									 app_.layout().open_settings(SettingsModal::kAccountSection);
								 } };
	// not for this account: what it is, and nothing else (no nagging elsewhere)
	if (!acct.entitled("team_workspace")) {
		list_->set_empty_text(acct.signed_in() ? "No Team plan on this account." : "Sign in to use your team's workspace.");
		list_->set_rows({});
		std::string md;
		const account::LicenseState& l = acct.license();
		if (acct.signed_in() && !l.message.empty()) md += "> **" + l.message + "**\n\n";
		md += kTeamUpsell;
		if (!acct.signed_in())
			md += "\n\nAlready in a team? **Sign in** with the account your admin added (Settings \xE2\x80\xBA Account).";
		else
			md += std::format("\n\nSigned in as **{}** on the **{}** plan. Your team's admin adds you with this e-mail; ask them, or write to us for a Team plan.",
				acct.session().email, l.allows("team_workspace") ? "Team" : (l.verified.license.plan == "pro" ? "Pro" : "Free"));
		show_markdown("Team Workspace", md);
		set_status(acct.signed_in() ? "Only the Team Workspace needs a Team plan: the rest of Odin is free." : "Odin works without an account.");
		set_actions({}, acct.signed_in() ? std::vector<Action>{ { "Refresh License", "Ask Odin Cloud again (a plan just bought)", [this] { app_.account().refresh_license(); } }, account_action }
										 : std::vector<Action>{ { "Sign In\xE2\x80\xA6", "Settings \xE2\x80\xBA Account", account_action.run, true } });
		return;
	}
	load_team(false);
	if (!team_loaded_) {
		list_->set_empty_text("Loading the team\xE2\x80\xA6");
		list_->set_rows({});
		show_markdown("Team Workspace", "Loading\xE2\x80\xA6");
		set_actions({}, {});
		return;
	}
	if (!team_error_.empty() || !team_.in_team) {
		list_->set_empty_text(team_error_.empty() ? "You are not in a team." : "The team could not be loaded.");
		list_->set_rows({});
		show_markdown("Team Workspace", team_error_.empty() ? "This account is not in a team yet: your team's admin adds you with your e-mail." : "> " + team_error_);
		set_actions({}, { { "Retry", "", [this] { load_team(true); } }, account_action });
		return;
	}
	const std::string q = filter();
	// the team
	rows.push_back(header_row("h-team", "TEAM"));
	shown_.push_back(kHeader);
	{
		RichList::Row r;
		r.key = "team";
		RichList::Seg name = seg(team_.name.empty() ? team_.id : team_.name);
		name.bold = true;
		name.fill = true;
		r.line1.push_back(name);
		r.line1.push_back(chip(team_.plan == "team" ? "Team plan" : team_.plan, RichList::Tone::Success));
		RichList::Seg d = seg(std::format("{} of {} seats \xC2\xB7 billing {} \xC2\xB7 you are {}", team_.seats_used, team_.seats,
								  team_.billing_status.empty() ? "?" : team_.billing_status, team_.admin() ? "an admin" : "a member"),
			RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		if (team_.billing_status == "past_due") r.line2.push_back(chip("payment due", RichList::Tone::Warning));
		rows.push_back(std::move(r));
		shown_.push_back(kTeamRow);
	}
	// members (the backend lists them for admins only)
	if (team_.admin() && !team_.members.empty()) {
		rows.push_back(header_row("h-members", std::format("MEMBERS \xC2\xB7 {}/{}", team_.seats_used, team_.seats)));
		shown_.push_back(kHeader);
		for (size_t i = 0; i < team_.members.size(); ++i) {
			const account::TeamMember& m = team_.members[i];
			if (!matches(q, { m.email, m.role })) continue;
			RichList::Row r;
			r.key = "m:" + m.uid;
			RichList::Seg e = seg(m.email.empty() ? m.uid : m.email);
			e.fill = true;
			r.line1.push_back(e);
			r.line1.push_back(chip(role_chip(m.role), m.role == "admin" ? RichList::Tone::Accent : RichList::Tone::Faint));
			rows.push_back(std::move(r));
			shown_.push_back(kMemberRow + i);
		}
	}
	// what the team shares
	rows.push_back(header_row("h-assets", "IN THE TEAM WORKSPACE"));
	shown_.push_back(kHeader);
	const account::SyncState sync = account::SyncState::load(account::LocalPaths::in(files::config_dir()).state_file());
	size_t live = 0;
	for (size_t i = 0; i < team_.assets.size(); ++i) {
		const account::TeamAsset& a = team_.assets[i];
		if (a.deleted || !matches(q, { a.name, a.kind })) continue;
		++live;
		RichList::Row r;
		r.key = "a:" + a.key();
		RichList::Seg name = seg(a.name);
		name.fill = true;
		r.line1.push_back(name);
		const auto have = sync.assets.find(a.key());
		const bool current = have != sync.assets.end() && have->second.first >= a.version;
		r.line1.push_back(chip(current ? "pulled" : "new", current ? RichList::Tone::SuccessDim : RichList::Tone::Warning));
		r.line1.push_back(chip(std::format("v{}", a.version), RichList::Tone::Faint));
		RichList::Seg d = seg(std::string(account::kind_label(a.kind)) + (a.updated_at > 0 ? " \xC2\xB7 updated " + ago(a.updated_at / 1000) : ""), RichList::Tone::Dim);
		d.fill = true;
		r.line2.push_back(d);
		rows.push_back(std::move(r));
		shown_.push_back(kAssetRow + i);
	}
	// admins: what this computer can publish
	if (team_.admin()) {
		if (team_local_.empty() || team_ticks_.size() != team_local_.size()) {
			team_local_ = account::collect_local(account::LocalPaths::in(files::config_dir()));
			team_ticks_.assign(team_local_.size(), false);
		}
		rows.push_back(header_row("h-local", "PUBLISH FROM THIS COMPUTER"));
		shown_.push_back(kHeader);
		for (size_t i = 0; i < team_local_.size(); ++i) {
			const account::TeamAsset& a = team_local_[i];
			if (!matches(q, { a.name, a.kind })) continue;
			RichList::Row r;
			r.key = "l:" + a.key();
			RichList::Seg tick = seg(team_ticks_[i] ? "\xE2\x98\x91" : "\xE2\x98\x90", team_ticks_[i] ? RichList::Tone::Accent : RichList::Tone::Dim);
			tick.action = "tick";
			r.line1.push_back(tick);
			RichList::Seg name = seg(a.name);
			name.fill = true;
			r.line1.push_back(name);
			r.line1.push_back(chip(std::string(account::kind_label(a.kind)), RichList::Tone::Faint));
			rows.push_back(std::move(r));
			shown_.push_back(kLocalRow + i);
		}
	}
	list_->set_empty_text("Nothing matches the filter.");
	list_->set_rows(std::move(rows));
	size_t ticked = 0;
	for (bool t : team_ticks_) ticked += t;
	set_status(team_busy_ ? std::string("Working\xE2\x80\xA6")
						  : std::format("{} shared item{}{}", live, live == 1 ? "" : "s", team_.admin() ? std::format(" \xC2\xB7 {} ticked to publish", ticked) : std::string()));
	std::vector<Action> global = { { "Pull Team Assets", "Bots, skills, approval rules and routine templates of the team, onto this computer", [this] { pull_team(); }, true } };
	if (team_.admin()) global.push_back({ "Publish Ticked", "The ticked items, as a new version in the Team Workspace", [this] { publish_team(); } });
	global.push_back({ "Refresh", "Read the team again", [this] {
						  team_local_.clear();
						  load_team(true);
					  } });
	global.push_back(account_action);
	global_actions_ = global;
	if (list_->selected() < 0 || list_->selected() >= static_cast<int>(shown_.size())) list_->select(1);
	select_changed();
}

void Hub::team_detail(size_t index) {
	if (index == kTeamRow || index == kHeader) {
		std::string md = "**" + team_.name + "** \xC2\xB7 Team plan \xC2\xB7 " + std::format("{} of {} seats used", team_.seats_used, team_.seats) + "\n\n";
		if (team_.billing_status == "past_due") md += "> The team's payment is due: the workspace stays on for now. Your admin can fix it in billing.\n\n";
		md += team_.admin() ? "As an **admin**, tick bots, skills, approval rules or routines under *Publish from this computer*, then **Publish Ticked**. "
							  "Each publish is a new version; older ones are kept.\n\n"
							: "As a **member**, **Pull Team Assets** brings what your admins published onto this computer.\n\n";
		md += "Pulled items go where yours are: bots into the team, skills into the editor's skills, approval rules added to yours (never removing any), "
			  "routines as templates turned off. What a pull replaces is backed up first.";
		if (!team_note_.empty()) md += "\n\n---\n\n" + team_note_;
		show_markdown("Team Workspace", md);
		set_actions({}, global_actions_);
		return;
	}
	if (index >= kLocalRow && index - kLocalRow < team_local_.size()) {
		const account::TeamAsset& a = team_local_[index - kLocalRow];
		std::string md = "```" + std::string(a.kind == "approval_rules" ? "json" : a.kind == "routine" ? "toml" : "markdown") + "\n" + a.content + "\n```\n";
		for (const auto& [path, text] : a.files) md += "\n### " + path + "\n\n```\n" + text + "\n```\n";
		show_markdown(std::string(account::kind_label(a.kind)) + " \xC2\xB7 " + a.name, md);
		const size_t i = index - kLocalRow;
		set_actions({ { team_ticks_[i] ? "Untick" : "Tick to Publish", "", [this, i] {
						   team_ticks_[i] = !team_ticks_[i];
						   fill();
					   } } },
			global_actions_);
		return;
	}
	if (index >= kAssetRow && index - kAssetRow < team_.assets.size()) {
		const account::TeamAsset& a = team_.assets[index - kAssetRow];
		std::string by = a.updated_by;
		for (const account::TeamMember& m : team_.members)
			if (m.uid == a.updated_by && !m.email.empty()) by = m.email;
		show_markdown(std::string(account::kind_label(a.kind)) + " \xC2\xB7 " + a.name,
			std::format("Version **{}**{}{}.\n\n**Pull Team Assets** brings the latest version of everything onto this computer.", a.version,
				a.updated_at > 0 ? ", updated " + ago(a.updated_at / 1000) : std::string(), by.empty() ? std::string() : " by " + by));
		set_actions({}, global_actions_);
		return;
	}
	if (index >= kMemberRow && index - kMemberRow < team_.members.size()) {
		const account::TeamMember& m = team_.members[index - kMemberRow];
		show_markdown(m.email, std::format("**{}** \xC2\xB7 {}\n\nMembers are added and removed by the team's admins (`cloud/scripts/admin.ts`, or the billing portal).", m.email,
								   role_chip(m.role)));
		set_actions({}, global_actions_);
	}
}

bool Hub::preview(const fs::path& path) {
	const hub::PreviewKind kind = hub::preview_kind(path);
	if (kind == hub::PreviewKind::Pdf || kind == hub::PreviewKind::Office) return open_binary_deliverable(path);
	if (kind == hub::PreviewKind::None) return false;
	if (!preview_) preview_ = std::make_unique<hub::Preview>(app_);
	return preview_->open(path);
}

bool Hub::open_binary_deliverable(const fs::path& path) {
	const hub::PreviewKind kind = hub::preview_kind(path);
	if (kind != hub::PreviewKind::Pdf && kind != hub::PreviewKind::Office) return false;
	std::error_code ec;
	if (!fs::exists(path, ec)) return false;
	Ropen_url(files::generic(path).c_str());
	app_.toast().show(Toast::Kind::Info, path.filename().string() + " opened with the system's program.", {}, {}, 4.0);
	return true;
}

// ------------------------------------------------------------------ events, tests

void Hub::on_filter(Rid, const char*, void* user_data) {
	auto* self = static_cast<Hub*>(user_data);
	if (!self->drafting_) self->fill();
}

void Hub::on_button(Rid button, void* user_data) {
	auto* self = static_cast<Hub*>(user_data);
	for (const auto& [b, tab] : self->tabs_) {
		if (b != button) continue;
		self->drafting_ = self->importing_ = self->exporting_ = false;
		self->list_->select(-1);
		self->show_tab(tab);
		return;
	}
	if (button == Rwidget_find(self->root_, "hub.refresh")) {
		self->app_.team().reload();
		if (self->tab_ == Tab::Team) self->team_loaded_ = false;
		self->fill();
		return;
	}
	for (size_t i = 0; i < self->item_buttons_.size(); ++i)
		if (self->item_buttons_[i] == button && i < self->item_actions_.size()) {
			const auto run = self->item_actions_[i].run;
			if (run) run();
			return;
		}
	for (size_t i = 0; i < self->global_buttons_.size(); ++i)
		if (self->global_buttons_[i] == button && i < self->global_actions_.size()) {
			const auto run = self->global_actions_[i].run;
			if (run) run();
			return;
		}
}

std::string Hub::test_dump() const {
	std::string out = std::format("hub tab={} rows={} drafting={} importing={} exporting={}\n", static_cast<int>(tab_), list_ ? list_->size() : 0,
		drafting_, importing_, exporting_);
	if (list_)
		for (const auto& r : list_->rows()) {
			std::string line;
			for (const auto& s : r.line1) line += s.text + " ";
			out += "  " + line + "\n";
		}
	out += "  actions:";
	for (const auto& a : item_actions_) out += " [" + a.label + "]";
	for (const auto& a : global_actions_) out += " {" + a.label + "}";
	out += "\n";
	if (drafting_) out += editor_text().substr(0, 300) + "\n";
	return out;
}

void Hub::test_action(const std::string& label) {
	for (const auto& list : { item_actions_, global_actions_ })
		for (const auto& a : list)
			if (a.label == label && a.run) {
				a.run();
				return;
			}
}

void Hub::test_select(int index) {
	if (list_) list_->select(index, true);
}

void Hub::test_import(const std::string& path) {
	std::string text, error;
	if (!files::read(path, text)) return;
	if (auto pack = hub::pack_from_json(text, error)) load_pack(std::move(*pack), fs::path(path).filename().string());
	else std::fprintf(stderr, "import: %s\n", error.c_str());
}

void Hub::test_export(const std::string& path) {
	test_export_path_ = path;
	export_pack(false);
	test_export_path_.clear();
}

} // namespace ed
