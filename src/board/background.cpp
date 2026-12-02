#include "board/background.hpp"
#include "core/brand.hpp"

#include "app/editor_app.hpp"
#include "board/board.hpp"
#include "ci/ci_center.hpp"
#include "claude/activity.hpp"
#include "claude/agent_protocol.hpp"
#include "claude/agent_view.hpp"
#include "claude/builds.hpp"
#include "claude/claude_model.hpp"
#include "claude/claude_sessions.hpp"
#include "claude/usage_limit.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "core/process.hpp"
#include "core/rich_list.hpp"
#include "core/toast.hpp"
#include "daemon/daemon_client.hpp"
#include "editor/document_manager.hpp"
#include "remote/target.hpp"
#include "routines/routine_center.hpp"
#include "run/run_center.hpp"
#include "team/team.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <set>

namespace ed {

using board::BgItem;

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

double epoch_now() { return std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count(); }

RichList::Seg seg(std::string text, RichList::Tone tone = RichList::Tone::Text) {
	RichList::Seg s;
	s.text = std::move(text);
	s.tone = tone;
	return s;
}

std::string one_line(std::string s, size_t max = 120) {
	for (char& c : s) {
		if (c == '\n' || c == '\r' || c == '\t') c = ' ';
	}
	if (s.size() > max) {
		size_t n = max;
		while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
		s = s.substr(0, n) + "\xE2\x80\xA6";
	}
	return s;
}

// a subagent's own transcript (<session>/subagents/agent-<id>.jsonl)
fs::path agent_file(const fs::path& transcript, const std::string& agent_id) {
	if (transcript.empty() || agent_id.empty()) return {};
	return transcript.parent_path() / transcript.stem() / "subagents" / ("agent-" + agent_id + ".jsonl");
}

enum Do : uintptr_t { kBoard = 1, kFull };

// how long an ended background task stays in view (its exit, its last line)
constexpr double kKeepEnded = 600.0;

} // namespace

Background::Background(EditorApp& app) : Module(app) {}
Background::~Background() { *alive_ = false; }

void Background::init() {
	app_.commands().add("background.show", "Background... (what runs: shells, agents, builds, pipelines, Run, routines)", "Mod+Alt+G", [this] { open(); });
	auto alive = std::weak_ptr<bool>(alive_);
	app_.claude().on_activity([this, alive] {
		if (const auto a = alive.lock(); a && *a) schedule();
	});
	app_.ci().on_cards([this, alive] {
		const auto a = alive.lock();
		if (!a || !*a) return false;
		schedule();
		return true;
	});
	app_.run_center().on_change([this, alive] {
		if (const auto a = alive.lock(); a && *a) schedule();
	});
	app_.routines().on_runs_changed([this, alive] {
		const auto a = alive.lock();
		if (!a || !*a) return;
		query_service();
		schedule();
	});
	query_service();
	schedule();
}

void Background::shutdown() {
	*alive_ = false;
	timer_.cancel();
	tick_.cancel();
}

bool Background::is_open() const { return modal_ && modal_->visible(); }

void Background::schedule() {
	if (timer_.active()) return;
	timer_.start(0.3, false, [this] {
		collect();
		update_status();
		if (is_open()) fill();
	});
}

// the background service's routines that run now (it tells when they change)
void Background::query_service() {
	if (!app_.routines().delegated()) {
		if (!service_runs_.empty()) {
			service_runs_.clear();
			schedule();
		}
		return;
	}
	if (asking_service_) return;
	asking_service_ = true;
	auto alive = std::weak_ptr<bool>(alive_);
	run_async_slow([this, alive] {
		std::string error;
		auto runs = std::make_shared<std::vector<std::pair<std::string, std::string>>>();
		if (const auto state = daemon::service_call("state", Json::object(), error)) {
			for (const Json& r : (*state)["routines"].items()) {
				if (r["running"].as_bool()) runs->emplace_back(r["name"].as_string(), r["key"].as_string());
			}
		}
		post_ui([this, alive, runs] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			asking_service_ = false;
			service_runs_ = std::move(*runs);
			schedule();
		});
	});
}

void Background::collect() {
	std::vector<BgItem> items;
	std::vector<board::EndWatch::Seen> seen;
	ClaudeSessions& sessions = app_.claude();
	const double now = claude::Activity::now();
	for (claude::AgentView* v : sessions.open_views()) {
		claude::AgentSession& s = v->session();
		const claude::Conversation& conv = s.conversation();
		const claude::Activity& act = conv.activity();
		const claude::SessionRecord* rec = sessions.find_record(v->key());
		BgItem base;
		base.group = v->key();
		base.session_key = v->key();
		base.group_title = rec && !rec->title.empty() ? rec->title : conv.title();
		if (base.group_title.empty()) base.group_title = "New session";
		if (const auto at = remote::split_path(s.cwd())) {
			base.badge = at->target.label();
			base.project = fs::path(at->path).filename().string();
		} else {
			base.project = s.cwd().filename().string();
			if (!s.engine_id().empty() && s.engine_id() != "claude") base.badge = s.engine_id();
		}
		const team::Teammate& face = app_.team().who(s.agent());
		base.who = s.agent().empty() ? std::string("Claude") : face.name;
		base.emoji = face.emoji;
		base.mascot = face.mascot;
		base.color = face.color;
		const bool stalled = !v->stalled().empty();
		// the agents that wait for a permission (a prompt of a background agent carries its id)
		std::set<std::string> asking;
		for (const claude::Block& b : conv.blocks()) {
			if (b.kind == claude::Block::Kind::Approval && b.answer == claude::Block::Answer::Pending && !b.agent_id.empty()) asking.insert(b.agent_id);
		}
		std::set<std::string> sides;
		for (const claude::SideTask& t : act.tasks()) {
			const std::string id = v->key() + ":" + (t.tool_use_id.empty() ? t.task_id : t.tool_use_id);
			if (sides.count(id)) continue;
			sides.insert(id);
			if (!t.tool_use_id.empty()) sides.insert(t.tool_use_id);
			BgItem i = base;
			i.id = id;
			i.kind = t.kind == claude::SideTask::Kind::Agent ? BgItem::Kind::Agent : t.kind == claude::SideTask::Kind::Bash ? BgItem::Kind::Shell : BgItem::Kind::Task;
			i.name = !t.description.empty() ? t.description : !t.command.empty() ? claude::compact_step(t.command) : std::string("Background task");
			i.tool_use_id = t.tool_use_id;
			i.task_id = t.task_id;
			i.agent_id = t.agent_id;
			i.output_file = t.output_file;
			if (t.kind == claude::SideTask::Kind::Agent) {
				const team::Teammate& who = app_.team().who(t.agent_type);
				i.who = app_.team().find(t.agent_type) ? who.name : (t.agent_type.empty() ? std::string("agent") : t.agent_type);
				i.emoji = who.emoji;
				i.mascot = who.mascot;
				i.color = who.color;
			}
			board::EndWatch::Seen e;
			e.id = id;
			e.name = i.name;
			e.who = i.who;
			e.emoji = i.emoji;
			e.group_title = base.group_title;
			e.session_key = v->key();
			e.state = t.state == claude::SideTask::State::Running ? board::EndWatch::Seen::State::Running
				: t.state == claude::SideTask::State::Done		  ? board::EndWatch::Seen::State::Done
				: t.state == claude::SideTask::State::Failed	  ? board::EndWatch::Seen::State::Failed
																  : board::EndWatch::Seen::State::Stopped;
			// only what runs on the side is news when it ends (a foreground agent ends with the turn)
			if (t.background) seen.push_back(e);
			i.since = t.started > 0.0 ? t.started : now;
			i.tokens = t.tokens;
			i.tool_uses = t.tool_uses;
			if (t.state != claude::SideTask::State::Running) {
				// what ended on the side a little while ago stays in view, with how it ended
				if (!t.background || t.ended <= 0.0 || now - t.ended > kKeepEnded) continue;
				i.ended = t.ended;
				i.state = t.state == claude::SideTask::State::Done ? BgItem::State::Done
					: t.state == claude::SideTask::State::Failed  ? BgItem::State::Failed
																   : BgItem::State::Stopped;
				i.exit_code = board::exit_code_in(t.summary);
				if (i.kind == BgItem::Kind::Shell && !i.output_file.empty() && !files::is_remote(i.output_file))
					i.last_line = board::last_line(board::file_tail(i.output_file, 8192));
				if (i.last_line.empty()) i.last_line = one_line(t.summary, 200);
				items.push_back(std::move(i));
				continue;
			}
			if (i.kind == BgItem::Kind::Shell && !i.output_file.empty() && !files::is_remote(i.output_file))
				i.last_line = board::last_line(board::file_tail(i.output_file, 8192));
			if (i.last_line.empty()) i.last_line = !t.doing.empty() ? t.doing : i.kind == BgItem::Kind::Shell ? one_line(t.command, 160) : std::string();
			if (!t.agent_id.empty() && asking.count(t.agent_id)) i.state = BgItem::State::Permission;
			else if (stalled) i.state = BgItem::State::Stalled;
			items.push_back(std::move(i));
		}
		// the builds and tests it runs (not those already listed as its background shells)
		for (const claude::Build& b : conv.builds().builds()) {
			if (b.state != claude::Build::State::Running || sides.count(b.tool_use_id)) continue;
			BgItem i = base;
			i.group = "builds";
			i.group_title = "Builds & tests";
			i.id = v->key() + ":" + b.tool_use_id;
			i.kind = BgItem::Kind::Build;
			i.name = b.label.empty() ? claude::short_command(b.command, 80) : b.label;
			i.tool_use_id = b.tool_use_id;
			i.output_file = b.output_file;
			i.since = b.started > 0.0 ? b.started : now;
			i.last_line = board::last_line(b.output);
			if (i.last_line.empty() && !b.output_file.empty() && !files::is_remote(b.output_file)) i.last_line = board::last_line(board::file_tail(b.output_file, 8192));
			if (stalled) i.state = BgItem::State::Stalled;
			items.push_back(std::move(i));
		}
		// cloud / remote background sessions the CLI reports (read-only)
		for (const claude::CloudSession& c : act.cloud()) {
			BgItem i = base;
			i.group = "cloud";
			i.group_title = "Cloud";
			i.id = v->key() + ":cloud:" + c.id;
			i.kind = BgItem::Kind::Cloud;
			i.name = c.title.empty() ? "Cloud session " + c.id : c.title;
			i.task_id = c.id;
			i.since = c.since;
			i.last_line = (c.status.empty() ? std::string() : c.status) + (c.detail.empty() ? std::string() : (c.status.empty() ? "" : " \xC2\xB7 ") + one_line(c.detail, 160));
			const std::string st = c.status;
			if (st == "completed" || st == "done" || st == "succeeded") i.state = BgItem::State::Done;
			else if (st == "failed" || st == "error") i.state = BgItem::State::Failed;
			else if (st == "cancelled" || st == "stopped" || st == "archived") i.state = BgItem::State::Stopped;
			if (!board::active(i)) i.ended = c.updated;
			if (!board::active(i) && now - c.updated > kKeepEnded) continue;
			items.push_back(std::move(i));
		}
		// paused by a usage limit, waiting to go on
		if (v->paused()) {
			BgItem i = base;
			i.id = v->key() + ":pause";
			i.kind = BgItem::Kind::Pause;
			i.state = BgItem::State::Paused;
			i.name = "Waiting for the usage limit to reset";
			i.paused_until = v->resume_at();
			i.since = now - static_cast<double>(std::max<int64_t>(0, now_seconds() - v->paused_since()));
			i.last_line = v->resume_at() > 0 ? "resumes by itself at " + claude::clock_label(v->resume_at(), now_seconds()) : std::string("does not resume by itself");
			items.push_back(std::move(i));
		}
		// a routine's run (a session nobody looks at)
		if (sessions.is_background(v->key()) && act.phase() != claude::Activity::Phase::Idle) {
			BgItem i = base;
			i.id = v->key() + ":routine";
			i.kind = BgItem::Kind::Routine;
			i.name = base.group_title;
			i.since = act.turn_since() > 0.0 ? act.turn_since() : now;
			i.last_line = act.label(now);
			if (act.phase() == claude::Activity::Phase::Permission) i.state = BgItem::State::Permission;
			else if (stalled) i.state = BgItem::State::Stalled;
			items.push_back(std::move(i));
		}
	}
	// pipelines watched
	const double wall = epoch_now();
	for (const CiCenter::WatchInfo& w : app_.ci().active_watches()) {
		BgItem i;
		i.group = "ci";
		i.group_title = "Pipelines watched";
		i.id = std::format("ci:{}:{}:{}", w.dir, w.ref, w.pipeline);
		i.kind = BgItem::Kind::Pipeline;
		i.name = w.repo + (w.ref.empty() ? std::string() : " \xC2\xB7 " + w.ref);
		i.project = w.repo;
		i.who = w.who.empty() ? std::string("You") : w.who;
		i.emoji = w.emoji;
		i.target = w.dir;
		i.since = w.since > 0.0 ? now - std::max(0.0, wall - w.since) : now;
		i.last_line = w.verdict.empty() ? std::string("waiting for the pipeline\xE2\x80\xA6") : w.verdict;
		items.push_back(std::move(i));
	}
	// Run targets
	for (const RunCenter::RunningInfo& r : app_.run_center().running_info()) {
		BgItem i;
		i.group = "run";
		i.group_title = "Run";
		i.id = "run:" + r.id;
		i.kind = BgItem::Kind::Run;
		i.name = r.name;
		i.project = r.place;
		i.badge = r.remote ? "remote" : "";
		i.who = r.state;
		i.target = r.id;
		i.last_line = board::last_line(r.last_line);
		items.push_back(std::move(i));
	}
	// the background service's routine runs
	for (const auto& [name, key] : service_runs_) {
		BgItem i;
		i.group = "routines";
		i.group_title = "Routines (background service)";
		i.id = "routine:" + key;
		i.kind = BgItem::Kind::Routine;
		i.name = name;
		i.who = "service";
		i.target = key;
		i.last_line = "running in the background service";
		items.push_back(std::move(i));
	}
	board::sort_items(items);
	items_ = std::move(items);
	// what ended since the last look
	for (const board::EndWatch::Ending& e : ends_.update(seen)) {
		const board::EndWatch::Seen t = e.task;
		claude::AgentView* v = app_.claude().session_view(t.session_key);
		// the session in front sees it in its chat already
		if (v && app_.claude().focus_view() == v && Rwindow_is_active(app_.window())) continue;
		const team::Teammate* who = nullptr;
		for (const team::Teammate& m : app_.team().members()) {
			if (m.name == t.who) who = &m;
		}
		const std::string text = std::format("{} {} \xE2\x80\x9C{}\xE2\x80\x9D in {}", t.who, e.failed ? "failed" : "finished", one_line(t.name, 60), one_line(t.group_title, 40));
		const std::string key = t.session_key;
		auto go = [this, key] {
			if (claude::AgentView* view = app_.claude().session_view(key)) {
				app_.claude().open_session(key);
				view->show();
			}
		};
		if (who) app_.toast().show_as(app_.team().texture(who->mascot, who->color), e.failed ? Toast::Kind::Error : Toast::Kind::Info, text, "Open", go, 8.0);
		else app_.toast().show(e.failed ? Toast::Kind::Error : Toast::Kind::Info, text, "Open", go, 8.0);
		if (!Rwindow_is_active(app_.window())) {
			const char* quiet = brand::env("NO_NOTIFY");
			if (!quiet || !*quiet) {
				const auto argv = claude::notify_argv(std::format("{} {}", t.emoji, t.who), std::format("{}: {}", e.failed ? "Failed" : "Finished", t.name),
					who ? app_.team().mascot_png(*who) : fs::path());
				run_async([argv] { Process::run(argv, {}); });
			}
		}
	}
}

void Background::update_status() {
	if (status_ == R_INVALID_ID || !Rwidget_is_valid(status_)) status_ = app_.widget("status.background");
	if (status_ == R_INVALID_ID) return;
	const std::string label = board::status_label(items_);
	bool needs = false;
	for (const BgItem& i : items_) needs = needs || i.state == BgItem::State::Permission || i.state == BgItem::State::Stalled;
	Rbutton_set_text(status_, label.c_str());
	set_class(status_, "t-amber", needs);
	set_class(status_, "t-cyan", !needs);
	set_visible(status_, !label.empty());
}

bool Background::build() {
	if (modal_) return root_ != R_INVALID_ID;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	modal_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Background", "grid", "bg.content");
	modal_->set_drawer(true);
	modal_->set_size_policy("background", 0.36f, 1.0f);
	root_ = Rwidget_create_from_xml_file(files::generic(app_.ui_dir() / "panels" / "background.xml").c_str());
	if (root_ == R_INVALID_ID) return false;
	Rwidget_add_child(modal_->content(), root_);
	Rslot_set_fill(root_, 1.0f);
	count_ = find_widget(root_, "bg.count");
	follow_ = find_widget(root_, "bg.follow");
	out_title_ = find_widget(root_, "bg.out.title");
	board_button_ = find_widget(root_, "bg.board");
	full_button_ = find_widget(root_, "bg.full");
	if (follow_ != R_INVALID_ID) Rcheckbox_set_checked(follow_, R_TRUE);
	for (const auto& [b, what] : { std::pair{ board_button_, kBoard }, std::pair{ full_button_, kFull } }) {
		if (b == R_INVALID_ID) continue;
		Rwidget_set_user_handle(b, reinterpret_cast<void*>(what));
		Rbutton_set_clicked_callback(b, &Background::on_button, this);
	}
	list_ = std::make_unique<RichList>();
	list_->set_grouped(true);
	list_->set_empty_text("Nothing runs in the background.");
	if (const Rid box = find_widget(root_, "bg.list"); box != R_INVALID_ID) {
		Rwidget_add_child(box, list_->widget());
		Rslot_set_fill(list_->widget(), 1.0f);
	}
	list_->on_select = [this](int) {
		const RichList::Row* r = list_->selected_row();
		if (!r || r->header) return;
		selected_ = r->key;
		show_output(true);
	};
	list_->on_activate = [this](int) {
		if (const RichList::Row* r = list_->selected_row(); r && !r->header) act(r->key, "open");
	};
	list_->on_action = [this](int index, const std::string& action) {
		if (index < 0 || static_cast<size_t>(index) >= list_->rows().size()) return;
		const std::string id = list_->rows()[static_cast<size_t>(index)].key;
		post_ui([this, id, action] { act(id, action); });
	};
	out_ = Rtext_editor_create(nullptr);
	Rtext_editor_set_line_numbers(out_, R_FALSE);
	Rtext_editor_set_completion(out_, R_FALSE);
	Rtext_editor_set_read_only(out_, R_TRUE);
	if (const Rid box = find_widget(root_, "bg.out"); box != R_INVALID_ID) {
		Rwidget_add_child(box, out_);
		Rslot_set_fill(out_, 1.0f);
	}
	modal_->on_close = [this] { tick_.cancel(); };
	return true;
}

void Background::open() {
	if (!build()) return;
	collect();
	update_status();
	modal_->open();
	fill();
	if (list_) list_->focus();
	tick();
}

void Background::tick() {
	// the elapsed times and the output followed: only while the drawer shows something that runs
	if (!is_open() || items_.empty()) {
		tick_.cancel();
		return;
	}
	if (tick_.active()) return;
	tick_.start(1.0, true, [this] {
		if (!is_open() || items_.empty()) {
			tick_.cancel();
			return;
		}
		collect();
		update_status();
		fill();
	});
}

const BgItem* Background::item(const std::string& id) const {
	for (const BgItem& i : items_) {
		if (i.id == id) return &i;
	}
	return nullptr;
}

void Background::fill() {
	if (!list_) return;
	const double now = claude::Activity::now();
	std::vector<RichList::Row> rows;
	std::string group;
	for (const BgItem& i : items_) {
		if (i.group != group) {
			group = i.group;
			RichList::Row h;
			h.key = "hdr:" + i.group;
			h.header = true;
			h.line1.push_back(seg(one_line(i.group_title, 60)));
			const bool session = i.group != "ci" && i.group != "run" && i.group != "routines";
			if (session && !i.project.empty()) h.line1.push_back(seg(i.project, RichList::Tone::Dim));
			if (session && !i.badge.empty()) {
				RichList::Seg b = seg(i.badge, RichList::Tone::Info);
				b.chip = true;
				b.size = -1.0f;
				h.line1.push_back(b);
			}
			rows.push_back(std::move(h));
		}
		RichList::Row r;
		r.key = i.id;
		RichList::Seg icon = seg(board::kind_icon(i.kind), RichList::Tone::Dim);
		icon.width = 20.0f;
		icon.tip = board::kind_word(i.kind);
		r.line1.push_back(icon);
		RichList::Seg name = seg(one_line(i.name, 120));
		name.fill = true;
		r.line1.push_back(name);
		std::string time = i.state == BgItem::State::Paused && i.paused_until > 0 ? "until " + claude::clock_label(i.paused_until, now_seconds())
			: i.ended > 0.0 ? std::format("took {} \xC2\xB7 {} ago", claude::Activity::elapsed(std::max(0.0, i.ended - i.since)), claude::Activity::elapsed(std::max(0.0, now - i.ended)))
			: i.since > 0.0 ? claude::Activity::elapsed(std::max(0.0, now - i.since))
							: std::string();
		if (!time.empty()) {
			RichList::Seg t = seg(time, RichList::Tone::Dim);
			t.right = true;
			t.size = -1.0f;
			r.line1.push_back(t);
		}
		if (!i.who.empty()) {
			RichList::Seg who = seg((i.emoji.empty() ? std::string() : i.emoji + " ") + i.who, RichList::Tone::Accent);
			who.size = -1.0f;
			r.line2.push_back(who);
		}
		if (i.state != BgItem::State::Running) {
			std::string st;
			RichList::Tone tone = RichList::Tone::Warning;
			switch (i.state) {
			case BgItem::State::Permission: st = "waiting for permission"; break;
			case BgItem::State::Stalled: st = "stalled", tone = RichList::Tone::Danger; break;
			case BgItem::State::Paused: st = "paused"; break;
			case BgItem::State::Done: st = "\xE2\x9C\x93 done", tone = RichList::Tone::Success; break;
			case BgItem::State::Failed: st = "\xE2\x9C\x95 failed", tone = RichList::Tone::Danger; break;
			default: st = "\xE2\x96\xA0 stopped", tone = RichList::Tone::Dim; break;
			}
			if (i.exit_code >= 0) st += std::format(" \xC2\xB7 exit {}", i.exit_code);
			RichList::Seg c = seg(st, tone);
			c.chip = true;
			c.size = -1.0f;
			r.line2.push_back(c);
		}
		std::string meta = i.last_line;
		if (i.kind == BgItem::Kind::Agent) {
			if (i.tokens > 0) meta += std::format("{}{} tok", meta.empty() ? "" : " \xC2\xB7 ", i.tokens >= 1000 ? std::format("{:.1f}k", static_cast<double>(i.tokens) / 1000.0) : std::to_string(i.tokens));
			if (i.tool_uses > 0) meta += std::format("{}{} tool{}", meta.empty() ? "" : " \xC2\xB7 ", i.tool_uses, i.tool_uses == 1 ? "" : "s");
		}
		RichList::Seg out = seg(meta, RichList::Tone::Faint);
		out.fill = true;
		out.size = -1.0f;
		r.line2.push_back(out);
		// the actions, the main one rightmost
		std::vector<std::pair<std::string, std::string>> acts;
		const bool in_session = !i.session_key.empty();
		if (in_session && (!i.tool_use_id.empty() || !i.task_id.empty())) acts.push_back({ "copy", "\xE2\xA7\x89" });
		const bool stoppable = board::active(i) && i.kind != BgItem::Kind::Cloud && i.kind != BgItem::Kind::Pause;
		if ((in_session && stoppable) || i.kind == BgItem::Kind::Run) acts.push_back({ "stop", "Stop" });
		if (i.kind == BgItem::Kind::Pause) acts.push_back({ "stop", "Don't resume" });
		acts.push_back({ "open", "Open" });
		acts.push_back({ "log", "Log" });
		for (size_t k = 0; k < acts.size(); ++k) {
			RichList::Seg b = seg(acts[k].second, k + 1 == acts.size() ? RichList::Tone::Accent : RichList::Tone::Dim);
			b.action = acts[k].first;
			b.chip = true;
			b.right = true;
			b.size = -1.0f;
			if (acts[k].first == "copy") b.tip = "Copy its id";
			r.line2.push_back(b);
		}
		rows.push_back(std::move(r));
	}
	list_->set_rows(std::move(rows));
	if (!selected_.empty() && item(selected_)) list_->select_key(selected_);
	else {
		selected_.clear();
		for (const RichList::Row& r : list_->rows()) {
			if (!r.header) {
				selected_ = r.key;
				break;
			}
		}
		list_->select_key(selected_);
	}
	size_t needs = 0, running = 0, ended = 0;
	for (const BgItem& i : items_) {
		needs += i.state == BgItem::State::Permission || i.state == BgItem::State::Stalled ? 1 : 0;
		running += board::active(i) ? 1 : 0;
		ended += board::active(i) ? 0 : 1;
	}
	std::string count = running == 0 ? std::string("Nothing runs in the background.") : std::format("{} running", running);
	if (needs) count += std::format(" \xC2\xB7 {} need{} you", needs, needs == 1 ? "s" : "");
	if (ended) count += std::format(" \xC2\xB7 {} ended in the last {} min", ended, static_cast<int>(kKeepEnded / 60));
	set_text(count_, count);
	modal_->set_badge(running ? std::to_string(running) : std::string());
	show_output(false);
	tick();
}

void Background::show_output(bool force) {
	if (out_ == R_INVALID_ID) return;
	const BgItem* i = item(selected_);
	std::string text, title = "OUTPUT";
	if (i) {
		title = std::format("OUTPUT \xC2\xB7 {}", one_line(i->name, 50));
		claude::AgentView* v = i->session_key.empty() ? nullptr : app_.claude().session_view(i->session_key);
		switch (i->kind) {
		case BgItem::Kind::Shell:
		case BgItem::Kind::Build:
			if (!i->output_file.empty() && !files::is_remote(i->output_file)) text = board::file_tail(i->output_file, 64 * 1024);
			if (text.empty() && v) {
				for (const claude::Build& b : v->session().conversation().builds().builds()) {
					if (b.tool_use_id == i->tool_use_id) text = b.output;
				}
			}
			if (text.empty()) text = "(no output yet)";
			text = claude::strip_ansi(text);
			break;
		case BgItem::Kind::Agent:
			if (v) {
				const fs::path file = agent_file(v->transcript_path(), i->agent_id);
				std::string tail = file.empty() ? std::string() : board::file_tail(file, 128 * 1024);
				text = tail.empty() ? std::string() : claude::render_transcript(tail, nullptr);
			}
			if (text.empty()) text = i->last_line.empty() ? std::string("(the agent's transcript is not written yet)") : i->last_line;
			break;
		case BgItem::Kind::Pause:
			text = v ? v->resume_text() : std::string();
			text = i->last_line + "\n\nWhat it is told when it goes on:\n\n" + text;
			break;
		default:
			text = i->last_line;
			if (i->kind == BgItem::Kind::Run) text += "\n\n(Open shows its whole log, followed.)";
			if (i->kind == BgItem::Kind::Pipeline) text += "\n\n(Open shows the pipeline.)";
			if (i->kind == BgItem::Kind::Cloud) text += "\n\nA session the CLI runs in the cloud: shown as it reports it (read-only).";
			break;
		}
	}
	set_text(out_title_, title);
	if (!force && text == shown_out_) return;
	shown_out_ = text;
	Rtext_editor_set_text(out_, text.c_str());
	if (follow_ == R_INVALID_ID || Rcheckbox_is_checked(follow_)) {
		const int last = std::max(0, Rtext_editor_get_line_count(out_) - 1);
		Rtext_editor_scroll_to_line(out_, last);
	}
}

void Background::act(const std::string& id, const std::string& action) {
	const BgItem* found = item(id);
	if (!found) return;
	const BgItem i = *found;
	ClaudeSessions& sessions = app_.claude();
	claude::AgentView* v = i.session_key.empty() ? nullptr : sessions.session_view(i.session_key);
	if (action == "log") {
		selected_ = id;
		if (list_) list_->select_key(id);
		show_output(true);
		return;
	}
	if (action == "copy") {
		const std::string what = !i.task_id.empty() ? i.task_id : !i.tool_use_id.empty() ? i.tool_use_id : i.id;
		Rclipboard_set_text(what.c_str());
		app_.status("Copied {}", what);
		return;
	}
	if (action == "open") {
		if (i.kind == BgItem::Kind::Pipeline) {
			modal_->close();
			app_.ci().open("pipelines");
			return;
		}
		if (i.kind == BgItem::Kind::Run) {
			modal_->close();
			app_.run_center().open(i.target);
			return;
		}
		if (i.group == "routines") {
			modal_->close();
			app_.routines().open();
			return;
		}
		if (!v) return;
		modal_->close();
		sessions.open_session(i.session_key);
		v->show();
		// the chat at the call that started it
		const auto& blocks = v->session().conversation().blocks();
		for (size_t b = blocks.size(); b-- > 0;) {
			if (!i.tool_use_id.empty() && blocks[b].tool_id == i.tool_use_id) {
				v->jump_to_block(static_cast<int>(b), {});
				break;
			}
		}
		return;
	}
	if (action == "stop") {
		if (i.kind == BgItem::Kind::Run) {
			std::string error;
			if (const run::Target* t = app_.run_center().resolve(i.target, error)) app_.status("{}", app_.run_center().stop(*t));
		} else if (i.kind == BgItem::Kind::Pause) {
			if (v) v->cancel_auto_resume();
		} else if (i.kind == BgItem::Kind::Routine) {
			if (v) v->session().interrupt();
		} else if (v) {
			// the existing paths: Claude Code's stop_task, else the command killed (an agent asks first)
			v->stop_task(!i.tool_use_id.empty() ? i.tool_use_id : i.task_id);
		}
		schedule();
	}
}

void Background::on_button(Rid button, void* user_data) {
	auto* self = static_cast<Background*>(user_data);
	const uintptr_t what = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(button));
	post_ui([self, what] {
		if (what == kBoard) {
			self->modal_->close();
			self->app_.board().open();
			return;
		}
		const BgItem* i = self->item(self->selected_);
		if (!i) return;
		if ((i->kind == BgItem::Kind::Shell || i->kind == BgItem::Kind::Build) && !i->output_file.empty()) {
			self->modal_->close();
			self->app_.docs().open(fs::path(i->output_file));
		} else if (i->kind == BgItem::Kind::Agent) {
			if (claude::AgentView* v = self->app_.claude().session_view(i->session_key)) {
				const fs::path file = agent_file(v->transcript_path(), i->agent_id);
				std::error_code error;
				if (!file.empty() && fs::exists(file, error)) {
					self->modal_->close();
					self->app_.docs().open(file);
				}
			}
		} else {
			self->act(i->id, "open");
		}
	});
}

void Background::test(const std::string& what) {
	if (what == "open") open();
	else if (what.starts_with("select:")) {
		if (!is_open()) open();
		size_t n = static_cast<size_t>(std::atoi(what.c_str() + 7));
		if (n < items_.size()) {
			selected_ = items_[n].id;
			fill();
			show_output(true);
		}
	} else if (what == "dump") {
		std::fprintf(stderr, "background: %zu items, status \"%s\"\n", items_.size(), board::status_label(items_).c_str());
		for (const BgItem& i : items_)
			std::fprintf(stderr, "bg %s %s state=%d who=%s | %s | %s\n", board::kind_word(i.kind), i.group_title.c_str(), static_cast<int>(i.state), i.who.c_str(),
				i.name.c_str(), i.last_line.c_str());
	}
}

} // namespace ed
