#include "team/team_window.hpp"

#include "engine/engine.hpp"
#include "flow/flow_center.hpp"
#include "agentmsg/agentmsg_center.hpp"

#include "app/editor_app.hpp"
#include "claude/agent_view.hpp"
#include "claude/claude_sessions.hpp"
#include "core/files.hpp"
#include "core/json.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/raven.hpp"
#include "core/toast.hpp"
#include "core/ui_kit.hpp"
#include "team/presence.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <cctype>
#include <format>

namespace ed {

namespace {

enum Action {
	kNew,
	kEdit,
	kDuplicate,
	kToggle,
	kRemove,
	kTone,
	kModel,
	kModelPick,
	kModelRefresh,
	kEngine,
	kScope,
	kMascot,
	kSwatch,
	kSave,
	kCancel,
	kDraft,
	kStarter,
	kWfApprove,
	kWfEdit,
	kWfReview,
	kWfSave,
	kWfCancel,
	kQueue, // the teammate's queue (agentmsg): the Agents Board's Queue tab
	kCardEngine, // a card's Engine ▾ / Model ▾ quick switch
	kCardModel,
};

void app_toast_error(EditorApp& app, const std::string& text);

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

std::string cut(std::string s, size_t n) {
	if (s.size() <= n) return s;
	size_t at = n;
	while (at > 0 && (static_cast<unsigned char>(s[at]) & 0xC0) == 0x80) --at;
	return s.substr(0, at) + "\xE2\x80\xA6";
}

const char* const kTools[] = { "Read", "Grep", "Glob", "Edit", "Write", "Bash", "WebFetch", "WebSearch", "Agent" };
const char* const kSwatches[] = { "#a78bfa", "#f5b947", "#fb923c", "#f472b6", "#f87171", "#4ade80", "#38bdf8", "#818cf8", "#a3e635",
	"#2dd4bf", "#e879f9", "#94a3b8" };

const char* scope_name(team::Scope s) {
	switch (s) {
	case team::Scope::BuiltIn: return "built-in";
	case team::Scope::Personal: return "personal";
	case team::Scope::Project: return "project";
	case team::Scope::User: return "yours";
	case team::Scope::Plugin: return "plugin";
	}
	return "";
}

} // namespace

TeamWindow::TeamWindow(EditorApp& app, Team& team) : app_(app), team_(team) {
	auto& c = app_.commands();
	c.add("team.show", "Team...", "Mod+Shift+T", [this] { open(); });
	c.add("team.new", "Team: New Teammate...", "", [this] { edit_new(); });
	team_.listen([this] {
		if (roster_modal_ && roster_modal_->visible()) fill_roster();
	});
}

TeamWindow::~TeamWindow() { *alive_ = false; }

void TeamWindow::build_roster() {
	if (roster_ != R_INVALID_ID) return;
	const Rid find = app_.widget("findwidget");
	overlay_ = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay_ == R_INVALID_ID) return;
	roster_modal_ = std::make_unique<ModalPanel>(overlay_, files::generic(app_.ui_dir()), "Team", "sparkle", "team.content");
	roster_modal_->set_drawer(true); // the team at a glance
	roster_modal_->set_size_policy("drawer.team", 0.50f, 1.0f);
	const std::string xml = R"x(<HBox Spacing="14" Slot.Padding="14,10,14,12">
		<VBox Slot.Fill="3" Spacing="8">
			<Label Class="section">YOUR WORKFLOW</Label>
			<Border Name="team.workflow.card" Class="plate" Padding="10"><VBox Name="team.workflow" Spacing="6"/></Border>
			<HBox Spacing="8">
				<Label Class="section" Slot.VAlign="Center" Slot.Fill="1">YOUR TEAM</Label>
				<Button Name="team.starter" Style="Flat" Tooltip="The editor's starter specialists (Revi, Fixo, Nó, Bugsy, Testa, Lancha): on or off. Maestro always stays.">Starter pack</Button>
				<Button Name="team.new" Style="Primary">New Teammate...</Button>
			</HBox>
			<TextInput Name="team.filter" Placeholder="Filter agents (name, what it does, where it comes from)..."/>
			<Label Class="dim" Wrap="true">Every agent your Claude Code has (yours, the project's, your plugins') is on the team: Maestro orchestrates them all. Their files are never changed without asking.</Label>
			<ScrollBox Slot.Fill="1"><VBox Name="team.cards" Spacing="6"/></ScrollBox>
		</VBox>
		<VBox Slot.Fill="2" Spacing="8">
			<Label Class="section">NOW, IN THE SESSION IN FRONT</Label>
			<Border Class="plate" Padding="8"><VBox Name="team.now" Spacing="4"/></Border>
			<Label Class="section">DECISIONS</Label>
			<Border Class="plate" Padding="8" Slot.Fill="1"><ScrollBox><VBox Name="team.decisions" Spacing="4"/></ScrollBox></Border>
			<Label Class="section">GOOD PRACTICES</Label>
			<Border Class="plate" Padding="8"><VBox Spacing="3">
				<Label Class="dim" Wrap="true">• One teammate = one responsibility. Two jobs? Two teammates.</Label>
				<Label Class="dim" Wrap="true">• Maestro plans and hands work out; the others do one thing well.</Label>
				<Label Class="dim" Wrap="true">• A precise description: Claude reads it to choose who gets the work.</Label>
				<Label Class="dim" Wrap="true">• Least privilege: only the tools the job needs (a reviewer reads).</Label>
				<Label Class="dim" Wrap="true">• Small tasks with clear inputs and outputs; decisions written as "Decision: …".</Label>
			</VBox></Border>
		</VBox>
	</HBox>)x";
	roster_ = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (roster_ == R_INVALID_ID) return;
	Rwidget_add_child(roster_modal_->content(), roster_);
	Rslot_set_fill(roster_, 1.0f);
	cards_ = Rwidget_find(roster_, "team.cards");
	workflow_ = Rwidget_find(roster_, "team.workflow");
	now_ = Rwidget_find(roster_, "team.now");
	decisions_ = Rwidget_find(roster_, "team.decisions");
	bindings_.push_back({ this, kNew, {} });
	Rbutton_set_clicked_callback(Rwidget_find(roster_, "team.new"), &TeamWindow::on_click, &bindings_.back());
	bindings_.push_back({ this, kStarter, {} });
	starter_ = Rwidget_find(roster_, "team.starter");
	Rbutton_set_clicked_callback(starter_, &TeamWindow::on_click, &bindings_.back());
	filter_ = Rwidget_find(roster_, "team.filter");
	if (filter_ != R_INVALID_ID)
		Rtext_input_set_changed_callback(filter_, [](Rid, const char* text, void* user_data) {
			auto* self = static_cast<TeamWindow*>(user_data);
			self->filter_text_ = text ? text : "";
			std::transform(self->filter_text_.begin(), self->filter_text_.end(), self->filter_text_.begin(),
				[](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			self->fill_roster();
		}, this);
}

void TeamWindow::open() {
	build_roster();
	if (!roster_modal_) return;
	fill_roster();
	roster_modal_->open();
}

void TeamWindow::fill_roster() {
	if (cards_ == R_INVALID_ID) return;
	fill_workflow();
	Team& team = team_;
	Rwidget_clear_children(cards_);
	// the bindings of the cards go with them (the New and Starter buttons' stay: the first two)
	while (bindings_.size() > 2) bindings_.pop_back();
	if (starter_ != R_INVALID_ID) Rbutton_set_text(starter_, team.starter_pack() ? "Starter pack: on" : "Starter pack: off");
	// grouped by where they come from: Maestro and the editor's, then the user's, the project's, the plugins'
	struct Group {
		const char* title;
		std::vector<const team::Teammate*> list;
	};
	Group groups[] = { { "MAESTRO AND THE EDITOR'S TEAMMATES", {} }, { "YOUR AGENTS \xC2\xB7 ~/.claude/agents", {} },
		{ "THIS PROJECT'S AGENTS \xC2\xB7 .claude/agents", {} }, { "FROM YOUR PLUGINS", {} } };
	for (const auto& t : team.members()) {
		if (!filter_text_.empty()) {
			std::string hay = t.id + " " + t.name + " " + t.role + " " + t.description + " " + scope_name(t.scope) + " " + t.plugin;
			std::transform(hay.begin(), hay.end(), hay.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			if (hay.find(filter_text_) == std::string::npos) continue;
		}
		const size_t g = team::editor_own(t) ? 0 : t.scope == team::Scope::User ? 1 : t.scope == team::Scope::Project ? 2 : 3;
		groups[g].list.push_back(&t);
	}
	for (const Group& group : groups) {
		if (group.list.empty()) continue;
		const std::string head = std::format(R"x(<Label Class="section" FontSize="11" Slot.Padding="2,8,0,2">{} ({})</Label>)x", esc(group.title), group.list.size());
		if (const Rid h = Rwidget_create_from_xml(head.c_str(), head.size()); h != R_INVALID_ID) Rwidget_add_child(cards_, h);
	for (const team::Teammate* tp : group.list) {
		const team::Teammate& t = *tp;
		std::string tools = t.tools.empty() ? std::string("every tool") : std::format("{} tools", t.tools.size());
		std::string meta = std::format("{} \xC2\xB7 {} \xC2\xB7 {}", team::tone_key(t.tone), tools, scope_name(t.scope));
		// engine · model as a chip, with the quick switch beside it (an agent the editor did not make: an override for Odin)
		const bool own = team::editor_own(t);
		const std::string badge = team::engine_model_badge(engine::Registry::get().engine(t.engine.empty() ? std::string("claude") : t.engine).name(), t.model) +
			(!own && team.overridden(t.id) ? "  (Odin override)" : "");
		const std::string switch_tip = own ? "Saved in its file" : "Override for Odin: kept in Odin's settings, its own file stays as it is";
		// only the editor's own go (or back to how they come); the user's, a project's or a plugin's agents are disabled instead
		const bool removable = team::editor_own(t) && !t.file.empty() && !(t.orchestrator && t.scope == team::Scope::BuiltIn);
		const std::string xml = std::format(
			R"x(<Border Class="plate" Padding="8"><HBox Spacing="10" Opacity="{}">
				<Image Name="c.img" Width="52" Height="52" Slot.VAlign="Top"/>
				<VBox Spacing="2" Slot.Fill="1">
					<HBox Spacing="6"><Label FontSize="14">{}{}</Label><Label Class="dim" Slot.VAlign="Center">{}</Label><Label Class="chip" FontSize="10" Slot.VAlign="Center">{}</Label></HBox>
					<Label Class="dim" Wrap="true">{}</Label>
					<HBox Spacing="6">
						<Border Class="chip-amber" Padding="6,1" Slot.VAlign="Center"><Label Name="c.badge" FontSize="11"/></Border>
						<Button Name="c.engine" Style="Flat" Slot.VAlign="Center">Engine ▾</Button>
						<Button Name="c.model" Style="Flat" Slot.VAlign="Center">Model ▾</Button>
					</HBox>
					<Label Class="muted" FontSize="11" Wrap="true">{}</Label>
					<HBox Name="c.queue.box" Spacing="6" Visibility="Collapsed">
						<Border Class="chip-amber" Padding="6,0" Slot.VAlign="Center"><Label Name="c.queue.count" Class="t-amber" FontSize="10"/></Border>
						<Label Name="c.queue.next" Class="dim" FontSize="11" Wrap="false" Slot.Fill="1" Slot.VAlign="Center"/>
					</HBox>
				</VBox>
				<VBox Spacing="2">
					<Button Name="c.edit" Style="Flat">Edit...</Button>
					<Button Name="c.queue" Style="Flat" Tooltip="Its queue of tasks: reorder, pause, reassign">Queue</Button>
					<Button Name="c.dup" Style="Flat">Duplicate</Button>
					<Button Name="c.toggle" Style="Flat" Visibility="{}">{}</Button>
					<Button Name="c.remove" Style="Flat" Visibility="{}">{}</Button>
				</VBox>
			</HBox></Border>)x",
			t.enabled ? "1" : "0.5", "", esc(t.name), esc(t.role), esc(t.scope == team::Scope::Plugin ? std::string("plugin") : t.scope == team::Scope::User ? std::string("~/.claude") : std::string(scope_name(t.scope))), esc(cut(t.description, 180)), esc(meta),
			t.orchestrator ? "Collapsed" : "Visible", t.enabled ? "Disable" : "Enable", removable ? "Visible" : "Collapsed",
			t.scope == team::Scope::BuiltIn ? "Reset" : "Remove");
		const Rid card = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (card == R_INVALID_ID) continue;
		Rwidget_add_child(cards_, card);
		if (const Rid img = Rwidget_find(card, "c.img"); img != R_INVALID_ID) Rimage_set_texture(img, team.texture(t.mascot, t.color));
		set_text(Rwidget_find(card, "c.badge"), badge);
		for (const char* b : { "c.engine", "c.model" }) {
			if (const Rid w = Rwidget_find(card, b); w != R_INVALID_ID) Rwidget_set_tooltip(w, switch_tip.c_str());
		}
		auto bind = [&](const char* name, int action) {
			bindings_.push_back({ this, action, t.id });
			if (const Rid b = Rwidget_find(card, name); b != R_INVALID_ID) Rbutton_set_clicked_callback(b, &TeamWindow::on_click, &bindings_.back());
		};
		bind("c.edit", kEdit);
		bind("c.queue", kQueue);
		bind("c.engine", kCardEngine);
		bind("c.model", kCardModel);
		// its queue: how many tasks wait, the next one
		if (const size_t n = app_.agentmsg().pending(t.id); n > 0) {
			std::string next;
			if (const agentmsg::QueueFile* q = app_.agentmsg().router().store().find_queue(t.id)) {
				for (const auto& i : q->items) {
					if (agentmsg::finished(i.state) || i.archived) continue;
					next = std::string(i.state == agentmsg::ItemState::Running ? "now: " : "next: ") + i.task.substr(0, i.task.find('\n'));
					break;
				}
			}
			set_visible(Rwidget_find(card, "c.queue.box"), true);
			set_text(Rwidget_find(card, "c.queue.count"), std::format("QUEUE \xC2\xB7 {}", n));
			set_text(Rwidget_find(card, "c.queue.next"), cut(next, 90));
			if (const Rid b = Rwidget_find(card, "c.queue"); b != R_INVALID_ID) Rbutton_set_text(b, std::format("Queue ({})", n).c_str());
		}
		bind("c.dup", kDuplicate);
		bind("c.toggle", kToggle);
		bind("c.remove", kRemove);
	}
	}
	// now: who works in the session in front, and the decisions its teammates wrote
	Rwidget_clear_children(now_);
	Rwidget_clear_children(decisions_);
	claude::AgentView* view = app_.claude().focus_view();
	std::vector<team::Presence> rows;
	std::vector<std::pair<const team::Teammate*, std::string>> decisions;
	if (view) {
		const team::Teammate& main = team.who(view->session().agent());
		rows = team::presence(view->session().conversation().activity(), team.members(), main, claude::Activity::now());
		for (const auto& b : view->session().conversation().blocks()) {
			if (b.kind != claude::Block::Kind::Text) continue;
			for (auto& d : team::decisions_in(b.text)) decisions.emplace_back(&main, std::move(d));
		}
	}
	auto line = [&](Rid parent, const team::Teammate* who, const std::string& text, int indent) {
		const std::string xml = std::format(
			R"x(<HBox Spacing="6" Slot.Padding="{},0,0,0"><Image Name="i" Width="18" Height="18" Slot.VAlign="Top"/><Label Wrap="true" Slot.Fill="1">{}</Label></HBox>)x",
			indent, esc(text));
		const Rid r = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (r == R_INVALID_ID) return;
		Rwidget_add_child(parent, r);
		if (who)
			if (const Rid i = Rwidget_find(r, "i"); i != R_INVALID_ID) Rimage_set_texture(i, team.texture(who->mascot, who->color));
	};
	if (rows.empty()) line(now_, nullptr, view ? "Nobody is working right now." : "No session in front.", 0);
	for (size_t i = 0; i < rows.size(); ++i) {
		// the main one (the session's engine and model), then whom it handed work to (its own)
		std::string engine = rows[i].who ? rows[i].who->engine : std::string(), model = rows[i].who ? rows[i].who->model : std::string();
		if (i == 0 && view) {
			engine = view->session().engine_id();
			model = view->session().model();
		}
		const std::string badge = team::engine_model_badge(engine::Registry::get().engine(engine.empty() ? std::string("claude") : engine).name(), model);
		line(now_, rows[i].who, claude::compact_step(rows[i].text) + "  [" + badge + "]", i == 0 ? 0 : 18);
	}
	if (decisions.empty()) line(decisions_, nullptr, "No decision written yet (teammates write them as \"Decision: …\").", 0);
	for (const auto& [who, d] : decisions) line(decisions_, who, d, 0);
}

void TeamWindow::on_click(Rid, void* user_data) {
	auto* b = static_cast<Binding*>(user_data);
	TeamWindow* self = b->self;
	const int action = b->action;
	const std::string value = b->value;
	std::weak_ptr<bool> alive = self->alive_;
	post_ui([self, alive, action, value] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		Team& team = self->team_;
		std::string error;
		switch (action) {
		case kNew: self->edit_new(); break;
		case kWfApprove: team.approve_workflow(); break;
		case kWfReview: team.review_workflow(true); break;
		case kWfEdit:
			self->workflow_editing_ = true;
			self->fill_workflow();
			break;
		case kWfCancel:
			self->workflow_editing_ = false;
			self->fill_workflow();
			break;
		case kWfSave: {
			const char* text = self->workflow_text_ != R_INVALID_ID ? Rtext_editor_get_text(self->workflow_text_) : nullptr;
			if (team.edit_workflow(text ? text : "", error)) self->workflow_editing_ = false;
			else app_toast_error(self->app_, error);
			self->fill_workflow();
			break;
		}
		case kEdit: self->edit(value); break;
		case kCardEngine: self->quick_switch(value, true); break;
		case kCardModel: self->quick_switch(value, false); break;
		case kQueue:
			if (self->roster_modal_) self->roster_modal_->close();
			self->app_.agentmsg().open_queue(value);
			break;
		case kDuplicate:
			if (const team::Teammate* t = team.find(value)) self->edit_new(t);
			break;
		case kToggle:
			if (const team::Teammate* t = team.find(value)) {
				if (!team.set_enabled(value, !t->enabled, error) && !error.empty()) self->app_.status("Team: {}", error);
			}
			break;
		case kStarter:
			team.set_starter_pack(!team.starter_pack());
			break;
		case kRemove:
			if (const team::Teammate* t = team.find(value)) {
				const std::string what = t->scope == team::Scope::BuiltIn ? std::format("Reset {} to how it comes?", t->name)
																		  : std::format("Remove {} from the team?", t->name);
				if (confirm(self->app_.window(), "Team", what) && !team.remove(value, error) && !error.empty()) self->app_.status("Team: {}", error);
			}
			break;
		case kTone:
			self->editing_.tone = team::tone_from(value);
			self->update_preview();
			break;
		case kModel:
			self->editing_.model = value;
			if (self->f_model_ != R_INVALID_ID) Rtext_input_set_text(self->f_model_, value.c_str());
			self->update_preview();
			break;
		case kModelPick: self->pick_model(); break;
		case kModelRefresh: {
			const std::string engine = self->editing_.engine.empty() ? std::string("claude") : self->editing_.engine;
			self->app_.flows().models_of(engine, true);
			self->app_.status("Team: asking {} for its models (Models \xE2\x96\xBE lists them once it answers).", engine::Registry::get().short_name(engine));
			break;
		}
		case kEngine: {
			// another engine: a model of the old one's list is not one of its own
			const std::string old_engine = self->editing_.engine.empty() ? std::string("claude") : self->editing_.engine;
			self->editing_.engine = value;
			const team::Teammate now = self->read_form();
			const auto old_models = self->app_.flows().models_of(old_engine);
			for (const auto& m : old_models) {
				if (!now.model.empty() && (m.value == now.model || m.label == now.model) && self->f_model_ != R_INVALID_ID) Rtext_input_set_text(self->f_model_, "");
			}
			self->update_preview();
			break;
		}
		case kScope:
			self->editing_.scope = value == "project" ? team::Scope::Project : team::Scope::Personal;
			self->update_preview();
			break;
		case kMascot:
			self->editing_.mascot = value;
			self->update_preview();
			break;
		case kSwatch:
			Rtext_input_set_text(self->f_color_, value.c_str());
			self->update_preview();
			break;
		case kSave: self->save_form(); break;
		case kCancel:
			if (self->form_modal_) self->form_modal_->close();
			break;
		case kDraft: self->draft_with_claude(); break;
		default: break;
		}
	});
}

void TeamWindow::on_text(Rid, const char*, void* user_data) { static_cast<TeamWindow*>(user_data)->update_preview(); }

void TeamWindow::build_form() {
	if (form_ != R_INVALID_ID) return;
	build_roster();
	if (overlay_ == R_INVALID_ID) return;
	form_modal_ = std::make_unique<ModalPanel>(overlay_, files::generic(app_.ui_dir()), "Teammate", "sparkle", "teammate.content");
	std::string mascots;
	size_t n = 0;
	for (const auto& m : team::mascots())
		mascots += std::string(n++ == 6 ? R"(</HBox><HBox Spacing="2">)" : "") + std::format(R"x(<Button Name="m.{}" Style="Flat" Tooltip="{}"><Image Name="m.{}.img" Width="26" Height="26"/></Button>)x", m.id, m.animal, m.id);
	std::string swatches;
	for (size_t i = 0; i < std::size(kSwatches); ++i)
		swatches += std::format(R"x(<Button Name="s.{}" Style="Flat" Tooltip="{}"><Label Name="s.{}.dot" FontSize="14">●</Label></Button>)x", i, kSwatches[i], i);
	// the engine its own sessions run on: the session's (the default) or one of the registry's
	std::string engines = R"x(<Button Name="engine." Style="Flat" Tooltip="The engine the session runs on (the default one)">session's</Button>)x";
	for (const auto& e : engine::Registry::get().all())
		engines += std::format(R"x(<Button Name="engine.{}" Style="Flat" Tooltip="A session started as this teammate runs on {}">{}</Button>)x", e->id(), e->name(), e->name());
	std::string tools, tools2;
	for (size_t i = 0; i < std::size(kTools); ++i) (i < 5 ? tools : tools2) += std::format(R"x(<Checkbox Name="t.{}" Text="{}"/>)x", kTools[i], kTools[i]);
	const std::string xml = std::format(
		R"x(<HBox Spacing="14" Slot.Padding="14,10,14,12">
			<VBox Spacing="8" Slot.Fill="3">
				<Label Name="f.title" Class="section">NEW TEAMMATE</Label>
				<HBox Spacing="8"><Label Slot.VAlign="Center" MinWidth="92">Name</Label><TextInput Name="f.name" Placeholder="Revi" Slot.Fill="1"/></HBox>
				<HBox Spacing="8"><Label Slot.VAlign="Center" MinWidth="92">Role</Label><TextInput Name="f.role" Placeholder="one job: code reviewer" Slot.Fill="1"/></HBox>
				<HBox Spacing="8"><Label Slot.VAlign="Center" MinWidth="92">What it is for</Label><TextInput Name="f.description" Placeholder="When Claude should give it work (Claude reads this to delegate)" Slot.Fill="1"/></HBox>
				<Label Class="dim">Mascot</Label>
				<VBox Spacing="2"><HBox Spacing="2">{}</HBox></VBox>
				<HBox Spacing="0">{}</HBox>
				<HBox Spacing="6"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Color</Label><TextInput Name="f.color" Width="110" Placeholder="#a78bfa"/><Label Class="dim" Slot.VAlign="Center">any color: a swatch above or a #hex</Label></HBox>
				<HBox Spacing="6"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Tone</Label>
					<Button Name="tone.serious" Style="Flat">serious</Button><Button Name="tone.normal" Style="Flat">normal</Button><Button Name="tone.animated" Style="Flat">animated</Button></HBox>
				<HBox Spacing="6"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Engine</Label>{}</HBox>
				<HBox Spacing="6"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Model</Label>
					<TextInput Name="f.model" Width="220" Placeholder="the engine's default"/>
					<Button Name="f.model.pick" Style="Flat" Tooltip="The models this engine lists (read from its sessions)">Models ▾</Button>
					<Button Name="f.model.refresh" Style="Flat" Tooltip="Ask the engine for its models again">↻</Button></HBox>
				<HBox Spacing="6"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Kept</Label>
					<Button Name="scope.personal" Style="Flat" Tooltip="Yours, in the editor's settings">personal</Button><Button Name="scope.project" Style="Flat" Tooltip="In the project (.claude/agents): the whole team shares it">project</Button></HBox>
				<HBox Spacing="8"><Label Class="dim" Slot.VAlign="Center" MinWidth="60">Tools</Label><Checkbox Name="t.all" Text="every tool"/>{}</HBox>
				<HBox Spacing="8" Slot.Padding="68,0,0,0">{}</HBox>
				<Label Class="dim">Instructions (how it works, what it never does, what it reports back)</Label>
				<Border Class="plate" Padding="2" Slot.Fill="1" MinHeight="160"><VBox Name="f.instructions" Slot.Fill="1"/></Border>
			</VBox>
			<VBox Spacing="8" Slot.Fill="2">
				<Border Class="plate" Padding="12"><VBox Spacing="6">
					<Image Name="f.preview" Width="96" Height="96" Slot.HAlign="Center"/>
					<Label Name="f.status" Slot.HAlign="Center">Revi</Label>
				</VBox></Border>
				<Label Class="section">CHECKS</Label>
				<Border Class="plate" Padding="8" Slot.Fill="1"><ScrollBox><VBox Name="f.lint" Spacing="4"/></ScrollBox></Border>
				<Button Name="f.draft" Style="Flat" Tooltip="Write the definition from the name, role and what it is for (a quick Claude call)">Draft with Claude</Button>
				<HBox Spacing="8"><Spacer Slot.Fill="1"/><Button Name="f.cancel" Style="Flat">Cancel</Button><Button Name="f.save" Style="Primary">Save</Button></HBox>
			</VBox>
		</HBox>)x",
		mascots, swatches, engines, tools, tools2);
	form_ = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (form_ == R_INVALID_ID) return;
	Rwidget_add_child(form_modal_->content(), form_);
	Rslot_set_fill(form_, 1.0f);
	f_title_ = Rwidget_find(form_, "f.title");
	f_name_ = Rwidget_find(form_, "f.name");
	f_role_ = Rwidget_find(form_, "f.role");
	f_description_ = Rwidget_find(form_, "f.description");
	f_color_ = Rwidget_find(form_, "f.color");
	f_preview_ = Rwidget_find(form_, "f.preview");
	f_status_ = Rwidget_find(form_, "f.status");
	f_lint_ = Rwidget_find(form_, "f.lint");
	f_all_tools_ = Rwidget_find(form_, "t.all");
	for (Rid input : { f_name_, f_role_, f_description_, f_color_ }) Rtext_input_set_changed_callback(input, &TeamWindow::on_text, this);
	f_instructions_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_line_numbers(f_instructions_, R_FALSE);
	Rtext_editor_set_word_wrap(f_instructions_, R_TRUE);
	Rwidget_add_child(Rwidget_find(form_, "f.instructions"), f_instructions_);
	Rslot_set_fill(f_instructions_, 1.0f);
	auto bind = [&](const std::string& name, int action, const std::string& value, std::vector<std::pair<std::string, Rid>>* group) {
		const Rid b = Rwidget_find(form_, name.c_str());
		if (b == R_INVALID_ID) return;
		form_bindings_.push_back({ this, action, value });
		Rbutton_set_clicked_callback(b, &TeamWindow::on_click, &form_bindings_.back());
		if (group) group->emplace_back(value, b);
	};
	for (const auto& m : team::mascots()) {
		bind(std::string("m.") + m.id, kMascot, m.id, &f_mascot_btns_);
		if (const Rid img = Rwidget_find(form_, std::format("m.{}.img", m.id).c_str()); img != R_INVALID_ID)
			Rimage_set_texture(img, team_.texture(m.id, m.body));
	}
	for (size_t i = 0; i < std::size(kSwatches); ++i) {
		bind(std::format("s.{}", i), kSwatch, kSwatches[i], nullptr);
		if (const Rid dot = Rwidget_find(form_, std::format("s.{}.dot", i).c_str()); dot != R_INVALID_ID)
			if (const auto c = team::parse_hex(kSwatches[i])) Rlabel_set_color(dot, c->r, c->g, c->b, 1.0f);
	}
	for (const char* tone : { "serious", "normal", "animated" }) bind(std::string("tone.") + tone, kTone, tone, &f_tone_btns_);
	bind("f.model.pick", kModelPick, {}, nullptr);
	bind("f.model.refresh", kModelRefresh, {}, nullptr);
	f_model_ = Rwidget_find(form_, "f.model");
	if (f_model_ != R_INVALID_ID) Rtext_input_set_changed_callback(f_model_, &TeamWindow::on_text, this);
	bind("engine.", kEngine, "", &f_engine_btns_);
	for (const auto& e : engine::Registry::get().all()) bind("engine." + e->id(), kEngine, e->id(), &f_engine_btns_);
	for (const char* scope : { "personal", "project" }) bind(std::string("scope.") + scope, kScope, scope, &f_scope_btns_);
	for (const char* t : kTools) f_tools_.emplace_back(t, Rwidget_find(form_, std::format("t.{}", t).c_str()));
	auto refresh = [](Rid, int, void* user_data) { static_cast<TeamWindow*>(user_data)->update_preview(); };
	Rcheckbox_set_changed_callback(f_all_tools_, refresh, this);
	for (auto& [name, box] : f_tools_) Rcheckbox_set_changed_callback(box, refresh, this);
	bind("f.save", kSave, {}, nullptr);
	bind("f.cancel", kCancel, {}, nullptr);
	bind("f.draft", kDraft, {}, nullptr);
}

void TeamWindow::edit_new(const team::Teammate* from) {
	build_form();
	if (!form_modal_) return;
	team::Teammate t;
	if (from) {
		t = *from;
		t.name = from->name + " 2";
		t.id.clear();
		t.file.clear();
		t.orchestrator = false;
		t.scope = team::Scope::Personal;
	} else {
		t.mascot = "cat";
		t.color = "#818cf8";
		t.emoji = "\xE2\x9C\xA8";
		t.tools = { "Read", "Grep", "Glob" };
		t.scope = team::Scope::Personal;
	}
	editing_existing_ = false;
	fill_form(t);
	set_text(f_title_, from ? "DUPLICATE TEAMMATE" : "NEW TEAMMATE");
	form_modal_->open();
	Rwidget_focus(f_name_);
}

void TeamWindow::edit(const std::string& id) {
	const team::Teammate* t = team_.find(id);
	if (!t) return;
	build_form();
	if (!form_modal_) return;
	editing_existing_ = true;
	fill_form(*t);
	set_text(f_title_, std::format("EDIT {}", t->name));
	form_modal_->open();
}

void TeamWindow::fill_form(const team::Teammate& t) {
	editing_ = t;
	Rtext_input_set_text(f_name_, t.name.c_str());
	Rtext_input_set_text(f_role_, t.role.c_str());
	Rtext_input_set_text(f_description_, t.description.c_str());
	Rtext_input_set_text(f_color_, t.color.c_str());
	if (f_model_ != R_INVALID_ID) Rtext_input_set_text(f_model_, t.model.c_str());
	Rtext_editor_set_text(f_instructions_, t.instructions.c_str());
	Rcheckbox_set_checked(f_all_tools_, t.tools.empty() ? R_TRUE : R_FALSE);
	for (auto& [name, box] : f_tools_)
		Rcheckbox_set_checked(box, std::find(t.tools.begin(), t.tools.end(), name) != t.tools.end() ? R_TRUE : R_FALSE);
	update_preview();
}

team::Teammate TeamWindow::read_form() const {
	team::Teammate t = editing_;
	auto text = [](Rid input) {
		const char* s = Rtext_input_get_text(input);
		return std::string(s ? s : "");
	};
	t.name = text(f_name_);
	t.role = text(f_role_);
	t.description = text(f_description_);
	if (f_model_ != R_INVALID_ID) t.model = text(f_model_);
	const std::string color = text(f_color_);
	if (team::parse_hex(color)) t.color = color;
	const char* body = Rtext_editor_get_text(f_instructions_);
	t.instructions = body ? body : "";
	t.tools.clear();
	if (!Rcheckbox_is_checked(f_all_tools_))
		for (const auto& [name, box] : f_tools_) {
			if (Rcheckbox_is_checked(box)) t.tools.push_back(name);
		}
	if (!editing_existing_ || t.id.empty()) t.id = team::make_id(t.name);
	return t;
}

void TeamWindow::update_preview() {
	if (form_ == R_INVALID_ID) return;
	const team::Teammate t = read_form();
	// a color being typed (#f, #f0...) is no color yet: the preview waits for a complete one
	const bool complete = (t.color.size() == 4 || t.color.size() == 7) && t.color[0] == '#' &&
		std::all_of(t.color.begin() + 1, t.color.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
	if (complete) Rimage_set_texture(f_preview_, team_.texture(t.mascot, t.color));
	set_text(f_status_, std::format("{} \xC2\xB7 {}", t.name.empty() ? std::string("?") : t.name, t.role.empty() ? std::string("its job") : t.role));
	auto mark = [](const std::vector<std::pair<std::string, Rid>>& group, const std::string& on) {
		for (const auto& [value, button] : group) set_class(button, "active", value == on);
	};
	mark(f_tone_btns_, std::string(team::tone_key(t.tone)));
	mark(f_engine_btns_, t.engine);
	mark(f_scope_btns_, t.scope == team::Scope::Project ? "project" : "personal");
	mark(f_mascot_btns_, t.mascot);
	// the lint: good practices, as the definition is written
	Rwidget_clear_children(f_lint_);
	const auto issues = team::lint(t);
	if (issues.empty()) {
		const std::string ok = R"(<Label Class="t-emerald" Wrap="true">✓ Looks good: one job, a clear description, its own tools.</Label>)";
		if (const Rid l = Rwidget_create_from_xml(ok.c_str(), ok.size()); l != R_INVALID_ID) Rwidget_add_child(f_lint_, l);
	}
	for (const auto& issue : issues) {
		const std::string xml = std::format(R"x(<Label Class="{}" Wrap="true">{} {}</Label>)x", issue.serious ? "t-red" : "t-amber",
			issue.serious ? "\xE2\x9C\x95" : "\xE2\x9A\xA0", esc(issue.message));
		if (const Rid l = Rwidget_create_from_xml(xml.c_str(), xml.size()); l != R_INVALID_ID) Rwidget_add_child(f_lint_, l);
	}
}

void TeamWindow::save_form() {
	team::Teammate t = read_form();
	const auto issues = team::lint(t);
	if (std::any_of(issues.begin(), issues.end(), [](const team::Lint& l) { return l.serious; })) {
		app_.status("Teammate: fix the checks in red first.");
		return;
	}
	if (!editing_existing_ && team_.find(t.id)) t.id += "-2";
	if (t.emoji.empty()) t.emoji = "\xE2\x9C\xA8";
	std::string error;
	bool write_definition = true;
	if (editing_existing_ && !team::editor_own(t)) {
		const team::Teammate* before = team_.find(t.id);
		const bool definition_changed = before && (before->description != t.description || before->instructions != t.instructions ||
			before->tools != t.tools || before->model != t.model);
		if (t.scope == team::Scope::Plugin) {
			// a plugin's agent: its face and on/off only (Duplicate makes an editable copy)
			if (definition_changed) app_.status("{} comes with the {} plugin: only its face was saved (Duplicate it to change what it does).", t.name, t.plugin);
			write_definition = false;
		} else if (definition_changed) {
			write_definition = confirm(app_.window(), "Change the agent's file",
				std::format("{} is your Claude Code agent ({}): Claude Code uses it everywhere, not only in the editor.\n\nChange that file too?", t.name,
					files::generic(t.file)));
		} else {
			write_definition = false;
		}
	}
	if (!team_.save(t, error, write_definition)) {
		app_.status("Teammate: {}", error);
		return;
	}
	app_.status("{} is on the team.", t.name);
	if (form_modal_) form_modal_->close();
}

// a first definition from the name, role and purpose: a short call to the cheapest model
void TeamWindow::draft_with_claude() {
	const team::Teammate t = read_form();
	if (t.name.empty() && t.role.empty() && t.description.empty()) {
		app_.status("Teammate: write a name, a role or what it is for first.");
		return;
	}
	const std::string prompt = std::format(
		"Write a Claude Code subagent definition for a teammate named \"{}\" whose job is \"{}\" ({}). One responsibility only. "
		"Reply with JSON only, no prose: {{\"role\": \"2-4 words\", \"description\": \"when to delegate to it, 1-2 sentences\", "
		"\"tools\": [least-privilege subset of Read, Grep, Glob, Edit, Write, Bash, WebFetch, WebSearch], \"instructions\": \"its system "
		"prompt: how it works step by step, what it must never do, what it reports back\"}}",
		t.name, t.role, t.description);
	app_.status("Teammate: drafting with Claude...");
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, prompt] {
		const ProcessResult r = Process::run({ "claude", "-p", "--model", "haiku", prompt }, files::home());
		post_ui([this, alive, r] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			const size_t open = r.out.find('{'), close = r.out.rfind('}');
			const auto json = open != std::string::npos && close > open ? Json::parse(std::string_view(r.out).substr(open, close - open + 1)) : std::nullopt;
			if (!json || !json->is_object()) {
				app_.status("Teammate: Claude's draft could not be read{}.", r.started ? "" : " (is `claude` installed?)");
				return;
			}
			if (!(*json)["role"].as_string().empty()) Rtext_input_set_text(f_role_, (*json)["role"].as_string().c_str());
			if (!(*json)["description"].as_string().empty()) Rtext_input_set_text(f_description_, (*json)["description"].as_string().c_str());
			if (!(*json)["instructions"].as_string().empty()) Rtext_editor_set_text(f_instructions_, (*json)["instructions"].as_string().c_str());
			if ((*json)["tools"].is_array()) {
				Rcheckbox_set_checked(f_all_tools_, R_FALSE);
				for (auto& [name, box] : f_tools_) {
					bool on = false;
					for (const auto& item : (*json)["tools"].items()) on = on || item.as_string() == name;
					Rcheckbox_set_checked(box, on ? R_TRUE : R_FALSE);
				}
			}
			update_preview();
			app_.status("Teammate: drafted. Check it and save.");
		});
	});
}

} // namespace ed

namespace ed {

// The review of the user's setup: what their workflow is, and how Maestro adapts to it.
void TeamWindow::fill_workflow() {
	if (workflow_ == R_INVALID_ID) return;
	Rwidget_clear_children(workflow_);
	workflow_bindings_.clear();
	workflow_text_ = R_INVALID_ID;
	const team::WorkflowProfile* p = team_.workflow();
	auto add = [&](const std::string& xml) {
		const Rid w = Rwidget_create_from_xml(xml.c_str(), xml.size());
		if (w != R_INVALID_ID) Rwidget_add_child(workflow_, w);
		return w;
	};
	auto button = [&](Rid row, const char* name, int action) {
		const Rid b = Rwidget_find(row, name);
		if (b == R_INVALID_ID) return;
		workflow_bindings_.push_back({ this, action, {} });
		Rbutton_set_clicked_callback(b, &TeamWindow::on_click, &workflow_bindings_.back());
	};
	if (!p) {
		add(R"(<Label Class="dim" Wrap="true">Not reviewed yet: it is read when a session starts. "Review again" reads it now.</Label>)");
		const Rid row = add(R"(<HBox><Spacer Slot.Fill="1"/><Button Name="wf.review" Style="Flat">Review again</Button></HBox>)");
		button(row, "wf.review", kWfReview);
		return;
	}
	if (workflow_editing_) {
		add(R"(<Label Class="dim" Wrap="true">The profile as JSON: fix what the review got wrong, then Save.</Label>)");
		workflow_text_ = Rtext_editor_create(nullptr);
		if (workflow_text_ != R_INVALID_ID) {
			Rtext_editor_set_line_numbers(workflow_text_, R_FALSE);
			Rtext_editor_set_word_wrap(workflow_text_, R_TRUE);
			Rtext_editor_set_text(workflow_text_, team::profile_json(*p).c_str());
			Rwidget_set_size(workflow_text_, -1.0f, 220.0f);
			Rwidget_add_child(workflow_, workflow_text_);
		}
		const Rid row = add(R"(<HBox Spacing="6"><Spacer Slot.Fill="1"/><Button Name="wf.cancel" Style="Flat">Cancel</Button><Button Name="wf.save" Style="Primary">Save</Button></HBox>)");
		button(row, "wf.cancel", kWfCancel);
		button(row, "wf.save", kWfSave);
		return;
	}
	const bool adaptive = team_.adaptive();
	const std::string mode = adaptive ? "\xF0\x9F\xA6\x89 Maestro follows your CLAUDE.md (your orchestrator runs the show)"
									  : "\xF0\x9F\xA6\x89 Maestro orchestrates your agents (the editor's rules)";
	// a profile is used as it is: "first guess" only while the model's review runs
	const std::string state = team_.reviewing() ? "reviewing\xE2\x80\xA6" : p->source == "heuristic" ? "first guess" : "learned from your setup";
	add(std::format(R"(<HBox Spacing="8"><Label FontSize="12" Class="t-violet" Slot.Fill="1" Wrap="true">{}</Label><Label Class="dim" FontSize="11">{}</Label></HBox>)",
		esc(mode), esc(state)));
	if (!p->summary.empty()) add(std::format(R"(<Label Wrap="true">{}</Label>)", esc(p->summary)));
	if (!p->git.who_commits.empty())
		add(std::format(R"(<Label Class="dim" Wrap="true">git: {}{}</Label>)", esc(p->git.who_commits),
			p->git.rules.empty() ? std::string() : esc(" \xC2\xB7 " + p->git.rules.front() + (p->git.rules.size() > 1 ? std::format(" (+{})", p->git.rules.size() - 1) : ""))));
	if (!p->stages.empty()) {
		std::string chips = R"(<WrapBox Spacing="4">)";
		for (size_t i = 0; i < p->stages.size() && i < 8; ++i) {
			const auto& st = p->stages[i];
			std::string label = st.name;
			if (st.max_rounds > 0) label += std::format(" \xE2\x89\xA4{}", st.max_rounds);
			chips += std::format(R"(<Border Class="plate" Padding="6,2,6,2"><Label FontSize="11">{}</Label></Border>)", esc(label));
		}
		add(chips + "</WrapBox>");
	}
	const team::StatusVocab& v = p->vocab;
	if (!v.ok.empty() || !v.warn.empty() || !v.error.empty()) {
		std::string chips = R"(<WrapBox Spacing="6"><Label Class="dim" FontSize="11" Slot.VAlign="Center">status:</Label>)";
		auto put = [&](const std::vector<std::string>& list, const char* cls) {
			for (const auto& w : list) chips += std::format(R"(<Label Class="{}" FontSize="11" Slot.VAlign="Center">{}</Label>)", cls, esc(w));
		};
		put(v.ok, "t-emerald");
		put(v.warn, "t-amber");
		put(v.error, "t-red");
		add(chips + "</WrapBox>");
	}
	const Rid row = add(std::format(R"(<HBox Spacing="6"><Spacer Slot.Fill="1"/>
		<Button Name="wf.review" Style="Flat">Review again</Button>
		<Button Name="wf.edit" Style="Flat">Edit...</Button>
		</HBox>)"));
	button(row, "wf.review", kWfReview);
	button(row, "wf.edit", kWfEdit);
}

} // namespace ed

namespace ed {
namespace {
void app_toast_error(EditorApp& app, const std::string& text) { app.toast().show(Toast::Kind::Error, text); }
} // namespace
} // namespace ed

namespace ed {

// the models of the engine picked above (as its sessions listed them; ↻ asks it again)
void TeamWindow::pick_model() {
	const std::string engine = editing_.engine.empty() ? std::string("claude") : editing_.engine;
	const auto models = app_.flows().models_of(engine);
	if (model_menu_ != R_INVALID_ID && Rwidget_is_valid(model_menu_)) Rwidget_destroy(model_menu_);
	model_menu_ = Rwidget_create(R_WIDGET_MENU);
	model_values_.clear();
	auto add = [&](const std::string& label, const std::string& value) {
		const Rid item = Rmenu_add_item(model_menu_, label.c_str());
		model_values_.push_back(value);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(model_values_.size())));
		Rmenu_item_set_clicked_callback(item, [](Rid it, void* ud) {
			auto* self = static_cast<TeamWindow*>(ud);
			const size_t i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i == 0 || i > self->model_values_.size()) return;
			const std::string v = self->model_values_[i - 1];
			post_ui([self, v] {
				self->editing_.model = v;
				if (self->f_model_ != R_INVALID_ID) Rtext_input_set_text(self->f_model_, v.c_str());
				self->update_preview();
			});
		}, this);
	};
	add(std::format("{}'s default", engine::Registry::get().short_name(engine)), "");
	if (models.empty()) {
		const Rid none = Rmenu_add_item(model_menu_, "(no list yet: \xE2\x86\xBB asks the engine, or type the model's id)");
		Rwidget_set_enabled(none, R_FALSE);
	}
	for (const auto& m : models) add(m.label.empty() || m.label == m.value ? m.value : std::format("{}  \xE2\x80\x94 {}", m.value, m.label), m.value);
	float x = 0, y = 0, w = 0, h = 0;
	if (const Rid b = Rwidget_find(form_, "f.model.pick"); b != R_INVALID_ID) Rwidget_get_rect(b, &x, &y, &w, &h);
	Rmenu_open(model_menu_, app_.window(), x, y + h + 4.0f);
}

// a card's Engine ▾ / Model ▾: the engines, or the models of its engine (as its sessions listed them)
void TeamWindow::quick_switch(const std::string& id, bool engines) {
	const team::Teammate* t = team_.find(id);
	if (!t) return;
	const bool own = team::editor_own(*t);
	const std::string engine = t->engine.empty() ? std::string("claude") : t->engine;
	if (model_menu_ != R_INVALID_ID && Rwidget_is_valid(model_menu_)) Rwidget_destroy(model_menu_);
	model_menu_ = Rwidget_create(R_WIDGET_MENU);
	model_values_.clear();
	quick_id_ = id;
	auto add = [&](const std::string& label, const std::string& value, bool checked) {
		const Rid item = Rmenu_add_item(model_menu_, label.c_str());
		Rmenu_item_set_checkable(item, R_TRUE);
		Rmenu_item_set_checked(item, checked ? R_TRUE : R_FALSE);
		model_values_.push_back(value);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(static_cast<uintptr_t>(model_values_.size())));
		Rmenu_item_set_clicked_callback(item, [](Rid it, void* ud) {
			auto* self = static_cast<TeamWindow*>(ud);
			const size_t i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i == 0 || i > self->model_values_.size()) return;
			const std::string v = self->model_values_[i - 1];
			const std::string who = self->quick_id_;
			post_ui([self, v, who] {
				const team::Teammate* cur = self->team_.find(who);
				if (!cur) return;
				std::string engine = cur->engine, model = cur->model, error;
				if (v.starts_with("engine:")) {
					engine = v.substr(7);
					if (engine != (cur->engine.empty() ? std::string("claude") : cur->engine)) model.clear(); // another engine: its default model
				} else if (v == "reset") {
					engine.clear();
					model.clear();
				} else model = v.substr(6); // "model:<id>"
				if (!self->team_.set_engine_model(who, engine, model, error)) self->app_.status("Team: {}", error);
				else {
					const team::Teammate* now = self->team_.find(who);
					self->app_.status("Team: {} runs on {}{}", now ? now->name : who,
						team::engine_model_badge(engine::Registry::get().engine(now && !now->engine.empty() ? now->engine : std::string("claude")).name(), now ? now->model : std::string()),
						now && !team::editor_own(*now) ? " (override for Odin; its file is unchanged)" : "");
				}
				self->fill_roster();
			});
		}, this);
	};
	if (!own) {
		const Rid note = Rmenu_add_item(model_menu_, "Override for Odin (its own file stays as it is)");
		Rwidget_set_enabled(note, R_FALSE);
	}
	if (engines) {
		for (const auto& e : engine::Registry::get().all())
			add(e->available() ? e->name() : e->name() + "  (not installed)", "engine:" + e->id(), e->id() == engine);
	} else {
		const auto models = app_.flows().models_of(engine);
		add(std::format("{}'s default", engine::Registry::get().short_name(engine)), "model:", t->model.empty());
		for (const auto& m : models)
			add(m.label.empty() || m.label == m.value ? m.value : std::format("{}  \xE2\x80\x94 {}", m.value, m.label), "model:" + m.value, m.value == t->model);
		if (models.empty()) {
			const Rid none = Rmenu_add_item(model_menu_, "(no list yet: the engine lists its models once a session of it runs; Edit\xE2\x80\xA6 to type one)");
			Rwidget_set_enabled(none, R_FALSE);
		}
	}
	if (!own && team_.overridden(id)) add("Use its own file's (remove Odin's override)", "reset", false);
	float x = 0, y = 0;
	Rwindow_get_mouse_position(app_.window(), &x, &y);
	Rmenu_open(model_menu_, app_.window(), x, y + 4.0f);
}

} // namespace ed
