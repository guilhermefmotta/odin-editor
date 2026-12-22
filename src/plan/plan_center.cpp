#include "plan/plan_center.hpp"

#include "app/editor_app.hpp"
#include "core/command_registry.hpp"
#include "core/files.hpp"
#include "editor/document_manager.hpp"
#include "engine/engine.hpp"
#include "plan/plan_review.hpp"
#include "session/agent_view.hpp"
#include "session/sessions.hpp"
#include "workspace/workspaces_panel.hpp"
#include "team/team.hpp"
#include "team/teammate.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <format>

namespace ed::plan {

namespace {

int64_t now_seconds() {
	return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string safe_name(std::string_view s) {
	std::string out;
	for (char c : s) out += std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == '.' ? c : '_';
	return out.empty() ? std::string("_") : out;
}

std::string generic(const fs::path& p) { return files::generic(p); }

bool working(const session::AgentSession& s) {
	const auto st = s.state();
	return st == session::AgentSession::State::Working || st == session::AgentSession::State::Starting;
}

} // namespace

PlanCenter::PlanCenter(EditorApp& app) : Module(app) {}

PlanCenter::~PlanCenter() = default;

void PlanCenter::init() {
	load();
	CommandRegistry& c = app_.commands();
	c.add("plan.review", "AI: Review Plan\xE2\x80\xA6 (a planner's plan: grill it, edit it, see how it was made)", "", [this] { choose(); });
	c.add("plan.review_file", "AI: Review This Plan File with Its Planner", "", [this] {
		Document* doc = app_.docs().current();
		if (!doc || doc->path().empty()) {
			app_.status("Open a plan file first (docs/planos/plano-x.md, plans/x.md\xE2\x80\xA6).");
			return;
		}
		review_file(doc->path());
	});
	// the sessions' conversations, looked at for plans and answers
	timer_.start(1.0, true, [this] {
		scan();
		collect();
	});
}

void PlanCenter::shutdown() {
	timer_.cancel();
	notify_timer_.cancel();
	// edits waiting for the debounce: said now (the session may still be running)
	if (!notify_plan_.empty()) notify_edits(notify_plan_, true);
	review_.reset();
}

// ---------------------------------------------------------------------------
//  Persistence
// ---------------------------------------------------------------------------

fs::path PlanCenter::folder(const Plan& plan) const { return files::config_dir() / "plans" / safe_name(plan.session_key); }

void PlanCenter::load() {
	std::error_code ec;
	const fs::path root = files::config_dir() / "plans";
	if (!fs::is_directory(root, ec)) return;
	for (const auto& dir : fs::directory_iterator(root, ec)) {
		if (!dir.is_directory(ec)) continue;
		for (const auto& f : fs::directory_iterator(dir.path(), ec)) {
			if (f.path().extension() != ".json") continue;
			std::string text;
			if (!files::read(f.path(), text)) continue;
			const auto json = Json::parse(text);
			if (!json) continue;
			Plan p = Plan::from_json(*json);
			if (p.id.empty()) continue;
			for (Thread& t : p.threads) t.waiting = false; // what waited died with the last run
			plans_[p.id] = std::move(p);
		}
	}
}

void PlanCenter::save(const Plan& plan) const {
	const fs::path dir = folder(plan);
	std::error_code ec;
	fs::create_directories(dir, ec);
	const std::string name = plan.source == Source::File ? "file-" + safe_name(fs::path(plan.file).filename().string()) + ".json" : "plan.json";
	files::write(dir / name, plan.to_json().dump());
}

Plan* PlanCenter::plan(const std::string& id) {
	const auto it = plans_.find(id);
	return it == plans_.end() ? nullptr : &it->second;
}

std::vector<const Plan*> PlanCenter::recent(size_t max) const {
	std::vector<const Plan*> out;
	for (const auto& [id, p] : plans_)
		if (!p.versions.empty()) out.push_back(&p);
	std::sort(out.begin(), out.end(), [](const Plan* a, const Plan* b) { return a->updated > b->updated; });
	if (out.size() > max) out.resize(max);
	return out;
}

std::vector<const Plan*> PlanCenter::recent_in(const std::string& workspace, size_t max, size_t* hidden) const {
	std::vector<const Plan*> out = recent(plans_.size());
	size_t left_out = 0;
	if (!workspace.empty()) {
		left_out = static_cast<size_t>(std::erase_if(out, [&](const Plan* p) {
			const std::string ws = p->session_key.empty() ? std::string() : app_.sessions().workspace_of_session(p->session_key);
			return !ws.empty() && ws != workspace;
		}));
	}
	if (out.size() > max) out.resize(max);
	if (hidden) *hidden = left_out;
	return out;
}

fs::path PlanCenter::doc_path(const Plan& plan) const {
	if (plan.source == Source::File && !plan.file.empty()) return fs::path(plan.file);
	return folder(plan) / std::format("plan-v{}.md", std::max(1, plan.latest()));
}

std::string PlanCenter::read_doc(const Plan& plan) const {
	const fs::path path = doc_path(plan);
	std::string text;
	if (files::read(path, text)) return text;
	// materialized from its latest version the first time
	if (const Version* v = plan.version(plan.latest())) {
		std::error_code ec;
		fs::create_directories(path.parent_path(), ec);
		files::write(path, v->text);
		return v->text;
	}
	return {};
}

const std::string& PlanCenter::note(const std::string& plan_id) const {
	static const std::string none;
	const auto it = notes_.find(plan_id);
	return it == notes_.end() ? none : it->second;
}

void PlanCenter::changed(Plan& plan, const std::string& note) {
	if (!note.empty()) notes_[plan.id] = note;
	save(plan);
	if (review_ && review_->is_open() && review_->plan_id() == plan.id) review_->refresh();
}

std::string PlanCenter::next_ref(char kind) { return std::format("{}{}-{}", kind, now_seconds() % 100000, ++ref_seq_); }

std::string PlanCenter::planner_name(const Plan& plan) const {
	std::string who;
	if (!plan.bot.empty()) {
		if (const team::Teammate* t = app_.team().find(plan.bot)) who = t->name;
		else who = plan.bot;
	}
	const std::string engine = engine::Registry::get().engine(engine::record_engine(plan.engine)).name();
	return who.empty() ? engine : who + " \xC2\xB7 " + engine;
}

void PlanCenter::seen(Plan& plan) {
	if (!plan.unseen) return;
	plan.unseen = false;
	save(plan);
}

// ---------------------------------------------------------------------------
//  Where plans come from: the open sessions' conversations
// ---------------------------------------------------------------------------

Plan& PlanCenter::plan_for(session::AgentView& view, Source source, const std::string& file) {
	const std::string id = source == Source::File ? view.key() + "~" + fs::path(file).filename().string() : view.key();
	auto [it, fresh] = plans_.try_emplace(id);
	Plan& p = it->second;
	if (fresh || p.session_key.empty()) {
		p.id = id;
		p.session_key = view.key();
		p.source = source;
		p.file = file;
		p.cwd = generic(view.session().cwd());
		p.engine = view.session().engine_id();
		p.bot = view.session().agent();
	}
	if (source == Source::AcpPlan) p.source = Source::AcpPlan;
	return p;
}

void PlanCenter::scan() {
	for (session::AgentView* v : app_.sessions().open_views()) {
		if (!v || !v->valid()) continue;
		const session::Conversation& conv = v->session().conversation();
		const auto& blocks = conv.blocks();
		std::string sig = std::format("{}:{}:{}", blocks.size(), static_cast<int>(v->session().state()), v->session().pending_approvals());
		if (!blocks.empty()) sig += std::format(":{}", blocks.back().revision);
		std::string& was = seen_sig_[v->key()];
		if (was == sig) continue;
		was = sig;
		scan_view(*v);
	}
}

namespace {

// the last plan-mode card of a conversation (its answer is the plan's state)
size_t last_plan_card(const std::vector<session::Block>& blocks) {
	for (size_t i = blocks.size(); i-- > 0;)
		if (blocks[i].kind == session::Block::Kind::Approval && blocks[i].tool_name == "ExitPlanMode" && blocks[i].forward_key.empty()) return i;
	return blocks.size();
}

} // namespace

void PlanCenter::scan_view(session::AgentView& view) {
	using session::Block;
	session::Conversation& conv = view.session().conversation();
	const auto& blocks = conv.blocks();
	const std::string cwd = generic(view.session().cwd());
	const int64_t now = now_seconds();
	for (size_t i = 0; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		if (b.kind != Block::Kind::Tool && b.kind != Block::Kind::Approval) continue;
		if (!b.forward_key.empty()) continue; // another session's prompt
		if (b.tool_name == "ExitPlanMode") {
			// the card's input is whole; a tool card only once its call is over (a transcript's)
			if (b.kind == Block::Kind::Tool && b.state == Block::State::Running) continue;
			const auto input = Json::parse(b.input_json);
			if (!input) continue;
			const std::string& text = (*input)["plan"].as_string();
			if (text.empty()) continue;
			Plan& p = plan_for(view, Source::ExitPlanMode, {});
			// a proposal made again as it was (after feedback), an older card of a version seen: no version
			const bool known = std::any_of(p.versions.begin(), p.versions.end(), [&](const Version& v) { return same_text(v.text, text); });
			const bool added = !known && p.add_version(text, "planner", b.when ? b.when : now, b.tool_id);
			if (added) {
				p.approved = false;
				p.unseen = p.latest() > 1;
				changed(p, std::format("v{} from the planner", p.latest()));
			}
			if (b.kind == Block::Kind::Approval && b.answer != Block::Answer::Pending) {
				// the latest proposal answered: approved, or sent back
				const bool latest = !p.versions.empty() && (p.versions.back().tool_id == b.tool_id || same_text(p.versions.back().text, text)) &&
					&b == &blocks[last_plan_card(blocks)];
				const bool ok = b.answer == Block::Answer::Allowed || b.answer == Block::Answer::AlwaysAllowed;
				if (latest && p.approved != ok) {
					p.approved = ok;
					changed(p, ok ? "Approved" : "Sent back to the planner");
				}
				// edits held while it waited: they go now (unless the approval carried them)
				if (const auto h = held_.find(p.id); h != held_.end() && latest) {
					held_.erase(h);
					if (p.notify && p.edited(read_doc(p))) notify_edits(p.id, true);
				}
			}
			continue;
		}
		if (b.kind != Block::Kind::Tool) continue;
		if (b.tool_name == "TodoWrite" && b.tool_id.find("-plan-") != std::string::npos) {
			// an ACP agent's plan (acp_protocol: session/update "plan")
			const auto input = Json::parse(b.input_json);
			if (!input) continue;
			const Json& todos = (*input)["todos"];
			if (todos.size() == 0) continue;
			Plan& p = plan_for(view, Source::AcpPlan, {});
			const std::string ident = todos_identity(todos);
			const std::string md = todos_markdown(todos);
			std::string& known = acp_ident_[p.id];
			if (!p.versions.empty() && known == ident) {
				// the same plan, its progress moved: the last version follows
				if (!same_text(p.versions.back().text, md)) {
					p.versions.back().text = md;
					if (p.known_label == std::format("v{}", p.latest())) p.known = md; // the planner knows its own progress
					changed(p);
				}
				continue;
			}
			known = ident;
			if (p.add_version(md, "planner", b.when ? b.when : now, b.tool_id)) {
				p.unseen = p.latest() > 1;
				changed(p, std::format("v{} from the planner", p.latest()));
			}
			continue;
		}
		if ((b.tool_name == "Write" || b.tool_name == "Edit" || b.tool_name == "MultiEdit") && b.state == Block::State::Done) {
			const auto input = Json::parse(b.input_json);
			if (!input) continue;
			std::string path = (*input)["file_path"].as_string();
			if (path.empty() || !is_plan_path(path)) continue;
			path = generic(fs::path(path).is_absolute() ? fs::path(path) : view.session().cwd() / path);
			const std::string id = view.key() + "~" + fs::path(path).filename().string();
			if (const Plan* known = plan(id)) {
				const bool seen = std::any_of(known->versions.begin(), known->versions.end(), [&](const Version& v) { return v.tool_id == b.tool_id; });
				if (seen) continue;
			}
			std::string text;
			if (b.tool_name == "Write") text = (*input)["content"].as_string();
			else if (!files::read(path, text)) continue;
			if (text.empty()) continue;
			Plan& p = plan_for(view, Source::File, path);
			if (p.add_version(text, "planner", b.when ? b.when : now, b.tool_id)) {
				p.unseen = p.latest() > 1;
				changed(p, std::format("v{} from the planner", p.latest()));
			}
		}
	}
	(void)cwd;
}

// ---------------------------------------------------------------------------
//  Entry points
// ---------------------------------------------------------------------------

bool PlanCenter::has_plan(const std::string& session_key) {
	if (session::AgentView* v = app_.sessions().session_view(session_key)) scan_view(*v);
	return std::any_of(plans_.begin(), plans_.end(), [&](const auto& kv) { return kv.second.session_key == session_key && !kv.second.versions.empty(); });
}

void PlanCenter::review_session(const std::string& session_key) {
	if (session::AgentView* v = app_.sessions().session_view(session_key)) scan_view(*v);
	const Plan* best = nullptr;
	for (const auto& [id, p] : plans_)
		if (p.session_key == session_key && !p.versions.empty() && (!best || p.updated > best->updated)) best = &p;
	if (!best) {
		app_.status("This session has made no plan yet (plan mode's proposal, a plan file, an agent's plan).");
		return;
	}
	open(best->id);
}

void PlanCenter::review_block(const std::string& session_key, size_t block) {
	session::AgentView* v = app_.sessions().session_view(session_key);
	if (!v) return;
	scan_view(*v);
	const auto& blocks = v->session().conversation().blocks();
	if (block < blocks.size() && blocks[block].tool_name == "ExitPlanMode" && plan(session_key)) {
		open(session_key);
		return;
	}
	review_session(session_key);
}

void PlanCenter::review_file(const fs::path& file) {
	const auto canonical = [](const std::string& p) {
		std::error_code e;
		const fs::path c = fs::weakly_canonical(fs::path(p), e);
		return e ? p : files::generic(c);
	};
	const std::string path = canonical(generic(file));
	// the sessions that are open first: one of them may have written it since
	for (session::AgentView* v : app_.sessions().open_views())
		if (v && v->valid()) scan_view(*v);
	const Plan* best = nullptr;
	for (const auto& [id, p] : plans_)
		if (p.source == Source::File && canonical(p.file) == path && (!best || p.updated > best->updated)) best = &p;
	if (!best) {
		app_.status("No session of this editor wrote {}: Plan Review follows the plans its sessions make.", file.filename().string());
		return;
	}
	open(best->id);
}

void PlanCenter::open(const std::string& plan_id) {
	Plan* p = plan(plan_id);
	if (!p) return;
	if (!review_) review_ = std::make_unique<PlanReview>(app_, *this);
	review_->open(plan_id);
}

void PlanCenter::choose(bool all_workspaces) {
	for (session::AgentView* v : app_.sessions().open_views())
		if (v && v->valid()) scan_view(*v);
	size_t hidden = 0;
	const std::string shown = all_workspaces ? std::string() : app_.workspaces().active_id();
	const std::vector<const Plan*> list = recent_in(shown, 12, &hidden);
	std::fprintf(stderr, "[test] plans: %zu listed, %zu of other workspaces%s\n", list.size(), hidden, all_workspaces ? " (all workspaces)" : "");
	if (list.empty() && hidden == 0) {
		app_.status("No plans yet: a session in plan mode, an agent's plan or a plan file a session writes shows up here.");
		return;
	}
	if (list.size() == 1 && hidden == 0) {
		open(list.front()->id);
		return;
	}
	if (menu_ != R_INVALID_ID && Rwidget_is_valid(menu_)) Rwidget_destroy(menu_);
	menu_ = Rwidget_create(R_WIDGET_MENU);
	menu_ids_.clear();
	for (const Plan* p : list) {
		const std::string label = std::format("{}  \xC2\xB7  v{} \xC2\xB7 {} \xC2\xB7 {}", p->title, p->latest(), planner_name(*p), source_word(p->source));
		const Rid item = Rmenu_add_item(menu_, label.c_str());
		menu_ids_.push_back(p->id);
		Rwidget_set_user_handle(item, reinterpret_cast<void*>(menu_ids_.size() - 1));
		Rmenu_item_set_clicked_callback(item, [](Rid it, void* u) {
			auto* self = static_cast<PlanCenter*>(u);
			const auto i = reinterpret_cast<uintptr_t>(Rwidget_get_user_handle(it));
			if (i >= self->menu_ids_.size()) return;
			const std::string id = self->menu_ids_[i];
			post_ui([self, id] { self->open(id); });
		}, this);
	}
	if (hidden > 0) {
		if (!list.empty()) Rmenu_add_separator(menu_);
		const Rid all = Rmenu_add_item(menu_, std::format("All Workspaces ({} more)\xE2\x80\xA6", hidden).c_str());
		Rmenu_item_set_clicked_callback(all, [](Rid, void* u) {
			auto* self = static_cast<PlanCenter*>(u);
			post_ui([self] { self->choose(true); });
		}, this);
	}
	int w = 0, h = 0;
	Rwindow_get_size(app_.window(), &w, &h);
	Rmenu_open(menu_, app_.window(), static_cast<float>(w) * 0.5f - 220.0f, static_cast<float>(h) * 0.22f);
}

// ---------------------------------------------------------------------------
//  Talking to the planner
// ---------------------------------------------------------------------------

bool PlanCenter::pending_approval(const Plan& plan, size_t* block) {
	if (plan.source != Source::ExitPlanMode) return false;
	session::AgentView* v = app_.sessions().session_view(plan.session_key);
	if (!v) return false;
	const auto& blocks = v->session().conversation().blocks();
	for (size_t i = blocks.size(); i-- > 0;) {
		const session::Block& b = blocks[i];
		if (b.kind == session::Block::Kind::Approval && b.tool_name == "ExitPlanMode" && b.answer == session::Block::Answer::Pending && b.forward_key.empty()) {
			if (block) *block = i;
			return true;
		}
	}
	return false;
}

bool PlanCenter::deliver(Plan& plan, const std::string& text, const std::string& kind, const std::string& thread_id, const std::string& ref) {
	session::AgentView* v = app_.sessions().session_view(plan.session_key);
	if (!v) {
		// the planner's session ended: its tab again (resumed with the next message)
		app_.sessions().open_session(plan.session_key);
		v = app_.sessions().session_view(plan.session_key);
	}
	if (!v) {
		app_.status("The planner's session is gone: Plan Review cannot reach it.");
		return false;
	}
	Pending p;
	p.plan = plan.id;
	p.thread = thread_id;
	p.kind = kind;
	p.ref = ref;
	p.key = plan.session_key;
	size_t block = 0;
	if (kind != "edit" && pending_approval(plan, &block)) {
		// its plan waits for approval: the message goes back as feedback (plan mode's "keep planning")
		session::Conversation& conv = v->session().conversation();
		conv.block(block).result = "your feedback from Plan Review";
		p.by_ref = false;
		p.start = conv.size();
		v->session().answer(block, session::Block::Answer::Denied, text);
		pending_.push_back(std::move(p));
		return true;
	}
	if (!v->say(text)) {
		app_.status("The planner's session did not start: the message was not sent.");
		return false;
	}
	pending_.push_back(std::move(p));
	return true;
}

void PlanCenter::ask(Plan& plan, const std::string& section, const std::string& quote, const std::string& question, const std::string& thread_id) {
	if (question.empty()) return;
	Thread* t = thread_id.empty() ? nullptr : plan.thread(thread_id);
	if (!t) t = &plan.new_thread(section, quote, "", plan.latest());
	t->resolved = false;
	t->messages.push_back({ "you", question, now_seconds() });
	Ask a;
	a.version = plan.latest();
	a.section = t->section;
	a.quote = thread_id.empty() ? quote : std::string();
	a.question = question;
	a.ref = next_ref('q');
	if (!thread_id.empty() && !t->messages.empty()) a.question = "(Following up on " + (t->section.empty() ? std::string("the plan") : "\"" + t->section + "\"") + ") " + question;
	t->waiting = deliver(plan, question_message(a), "ask", t->id, a.ref);
	changed(plan, t->waiting ? "Asked the planner" : std::string());
}

void PlanCenter::grill(Plan& plan) {
	std::vector<std::string> unverified;
	if (const Version* v = plan.version(plan.latest())) {
		const auto sections = parse_sections(v->text);
		const auto ev = link_evidence(sections, build_trail(steps(plan), plan.cwd), plan.cwd);
		for (const Evidence& e : ev)
			if (!e.found() && e.section >= 0 && !sections[static_cast<size_t>(e.section)].heading.empty() &&
				sections[static_cast<size_t>(e.section)].level > 1)
				unverified.push_back(sections[static_cast<size_t>(e.section)].heading);
	}
	Thread& t = plan.new_thread("", "", "grill", plan.latest());
	t.messages.push_back({ "you", "Grill this plan: weakest assumptions, unverified claims, risks, missing steps, alternatives, open questions.", now_seconds() });
	const std::string ref = next_ref('g');
	t.waiting = deliver(plan, grill_message(plan.latest(), unverified, ref), "grill", t.id, ref);
	changed(plan, t.waiting ? "Grilling the planner" : std::string());
}

void PlanCenter::apply(Plan& plan, const std::string& thread_id) {
	Thread* t = plan.thread(thread_id);
	if (!t) return;
	std::string what;
	for (const Message& m : t->messages) what += (m.who == "you" ? "Me: " : "You: ") + m.text + "\n";
	t->messages.push_back({ "you", "Apply this to the plan.", now_seconds() });
	const std::string ref = next_ref('a');
	t->waiting = deliver(plan, apply_message(plan.latest(), t->section, what, plan.source == Source::File ? plan.file : std::string(), ref), "apply", t->id, ref);
	changed(plan, t->waiting ? "Asked the planner to rewrite that part" : std::string());
}

void PlanCenter::resolve(Plan& plan, const std::string& thread_id) {
	if (Thread* t = plan.thread(thread_id)) {
		t->resolved = !t->resolved;
		changed(plan);
	}
}

void PlanCenter::set_notify(Plan& plan, bool on) {
	plan.notify = on;
	changed(plan, on ? "Your edits go to the planner when you save or close" : "Your edits stay yours: the planner is not told");
}

bool PlanCenter::save_doc(Plan& plan, const std::string& text, bool closing) {
	const fs::path path = doc_path(plan);
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	std::string on_disk;
	const bool same_on_disk = files::read(path, on_disk) && on_disk == text;
	if (!same_on_disk && !files::write(path, text)) {
		app_.status("Could not write {}.", path.string());
		return false;
	}
	if (plan.source == Source::File) app_.docs().reload_changed(); // its tab follows
	if (!plan.notify || !plan.edited(text)) {
		changed(plan, plan.edited(text) ? "Saved (the planner is not told)" : "Saved");
		return true;
	}
	if (pending_approval(plan)) {
		// it waits for approval: the edits go with "Approve with my edits" (or once it is answered)
		held_[plan.id] = text;
		changed(plan, "Saved \xC2\xB7 the planner waits for your approval: Approve with my edits sends them");
		return true;
	}
	notify_plan_ = plan.id;
	if (closing) notify_edits(plan.id, true);
	else {
		changed(plan, "Saved \xC2\xB7 telling the planner\xE2\x80\xA6");
		notify_timer_.start(1.5, false, [this] { notify_edits(notify_plan_, true); });
	}
	return true;
}

void PlanCenter::notify_edits(const std::string& id_ref, bool) {
	const std::string plan_id = id_ref; // id_ref may be notify_plan_, cleared below
	notify_timer_.cancel();
	if (notify_plan_ == plan_id) notify_plan_.clear();
	Plan* p = plan(plan_id);
	if (!p || !p->notify) return;
	const std::string text = read_doc(*p);
	if (!p->edited(text)) return; // a no-op since (undone, saved back)
	const std::string ref = next_ref('e');
	const std::string message = edit_message(p->known_label.empty() ? std::format("v{}", p->latest()) : p->known_label, p->known, text, ref);
	Thread& t = p->new_thread("", "", "edits", p->latest());
	t.messages.push_back({ "you", std::format("Edited the plan ({} \xE2\x86\x92 v{}+edits, {})", p->known_label, p->latest(), diff_stat(p->known, text)), now_seconds() });
	t.quote = unified_diff(p->known, text, p->known_label, "your edits", 1, 40);
	if (deliver(*p, message, "edit", t.id, ref)) {
		t.waiting = true;
		p->told(text);
		changed(*p, "The planner was told about your edits");
	} else {
		changed(*p);
	}
}

bool PlanCenter::approve(Plan& plan, const std::string& text) {
	size_t block = 0;
	if (!pending_approval(plan, &block)) {
		app_.status("Nothing waits for approval: the planner is not in plan mode's approval.");
		return false;
	}
	session::AgentView* v = app_.sessions().session_view(plan.session_key);
	if (!v) return false;
	session::Block& b = v->session().conversation().block(block);
	Json input = Json::parse(b.input_json).value_or(Json::object());
	const bool edited = !same_text(input["plan"].as_string(), text);
	// Claude Code takes the permission answer's updatedInput: the plan approved is the edited one
	input.set("plan", text);
	b.input_json = input.dump();
	b.result = edited ? "you, with your edits (Plan Review)" : std::string();
	held_.erase(plan.id);
	save_doc(plan, text, false);
	notify_timer_.cancel();
	notify_plan_.clear();
	// the approved plan is a version of its own (the call's: its cards never make another one)
	if (edited && plan.add_version(text, "user", now_seconds())) plan.versions.back().tool_id = b.tool_id;
	plan.known = text;
	plan.approved = true;
	v->session().answer(block, session::Block::Answer::Allowed);
	changed(plan, edited ? "Approved with your edits" : "Approved");
	return true;
}

// the answers: found after the message that asked, once the planner's turn is over
void PlanCenter::collect() {
	using session::Block;
	for (size_t k = 0; k < pending_.size();) {
		Pending& p = pending_[k];
		Plan* pl = plan(p.plan);
		session::AgentView* v = app_.sessions().session_view(p.key);
		if (!pl || !v) {
			++k;
			continue;
		}
		const auto& blocks = v->session().conversation().blocks();
		size_t start = p.start;
		if (p.by_ref) {
			// the user message carrying the ref (it may still be queued)
			const std::string tag = "(plan-review ref " + p.ref + ")";
			bool found = false;
			for (size_t i = blocks.size(); i-- > 0;) {
				if (blocks[i].kind == Block::Kind::User && blocks[i].text.find(tag) != std::string::npos) {
					start = i + 1;
					found = true;
					break;
				}
			}
			if (!found) {
				++k;
				continue;
			}
		}
		if (working(v->session()) || (v->session().in_turn() && v->session().pending_approvals() == 0)) {
			++k;
			continue;
		}
		std::string answer;
		for (size_t i = start; i < blocks.size(); ++i) {
			const Block& b = blocks[i];
			if (b.kind == Block::Kind::User) break; // the next message's
			if (b.kind == Block::Kind::Text && b.agent.empty() && !b.text.empty()) answer += (answer.empty() ? "" : "\n\n") + b.text;
		}
		if (answer.empty() && start >= blocks.size()) {
			++k; // nothing came yet
			continue;
		}
		if (answer.empty()) answer = "(no answer: the planner went on without a word)";
		Thread* t = pl->thread(p.thread);
		const int64_t now = now_seconds();
		if (p.kind == "grill") {
			const std::vector<GrillItem> items = parse_grill(answer);
			const Version* ver = pl->version(pl->latest());
			const auto sections = ver ? parse_sections(ver->text) : std::vector<Section>{};
			for (const GrillItem& it : items) {
				const int at = find_section(sections, it.section);
				Thread& nt = pl->new_thread(at >= 0 ? sections[static_cast<size_t>(at)].heading : it.section, {}, it.kind, pl->latest());
				nt.messages.push_back({ "planner", it.text, now });
				t = pl->thread(p.thread); // new_thread may have moved it
			}
			if (t) {
				t->waiting = false;
				t->resolved = !items.empty();
				t->messages.push_back({ "planner", items.empty() ? answer : std::format("{} point{} to look at, each on its section below.", items.size(),
															  items.size() == 1 ? "" : "s"),
					now });
			}
			changed(*pl, items.empty() ? "The planner answered (no list: see the thread)" : std::format("The planner raised {} point{}", items.size(), items.size() == 1 ? "" : "s"));
		} else if (t) {
			t->waiting = false;
			t->messages.push_back({ "planner", answer, now });
			if (p.kind == "edit") t->resolved = true;
			changed(*pl, p.kind == "edit" ? "The planner acknowledged your edits" : "The planner answered");
		}
		pending_.erase(pending_.begin() + static_cast<long>(k));
	}
}

std::vector<Step> PlanCenter::steps(const Plan& plan) {
	using session::Block;
	std::vector<Step> out;
	session::AgentView* v = app_.sessions().session_view(plan.session_key);
	if (!v) return out;
	const auto& blocks = v->session().conversation().blocks();
	for (size_t i = 0; i < blocks.size(); ++i) {
		const Block& b = blocks[i];
		Step s;
		s.block = static_cast<int>(i);
		switch (b.kind) {
		case Block::Kind::User: s.kind = Step::Kind::User; s.text = b.text; break;
		case Block::Kind::Text: s.kind = Step::Kind::Text; s.text = b.text; break;
		case Block::Kind::Tool: s.kind = Step::Kind::Tool; break;
		case Block::Kind::Approval: s.kind = Step::Kind::Approval; break;
		default: continue;
		}
		s.tool = b.tool_name;
		s.input_json = b.input_json;
		s.result = b.result;
		s.agent = b.agent;
		s.failed = b.state == Block::State::Failed;
		out.push_back(std::move(s));
	}
	return out;
}

void PlanCenter::open_file(const std::string& path) {
	if (path.empty()) return;
	std::error_code ec;
	if (fs::is_directory(path, ec)) {
		app_.status("{} is a folder.", path);
		return;
	}
	app_.docs().open(fs::path(path));
}

void PlanCenter::reveal(const Plan& plan, const TrailItem& item) {
	if (!item.path.empty() && (item.kind == TrailItem::Kind::Read || item.kind == TrailItem::Kind::Edit || item.kind == TrailItem::Kind::Other)) {
		if (review_) review_->close();
		open_file(item.path);
		return;
	}
	if (item.block < 0) return;
	if (review_) review_->close();
	app_.sessions().open_session(plan.session_key);
	if (session::AgentView* v = app_.sessions().session_view(plan.session_key)) v->jump_to_block(item.block, {});
}

// ---------------------------------------------------------------------------
//  Tests
// ---------------------------------------------------------------------------

void PlanCenter::test(const std::string& what) {
	if (what == "dump") {
		scan();
		std::string out;
		for (const auto& [id, p] : plans_) {
			out += std::format("[plan] {} source={} v{} known={} state={} notify={} approved={} file={} title=\"{}\" planner=\"{}\"\n", id, source_word(p.source),
				p.latest(), p.known_label, state_label(p.state()), p.notify ? 1 : 0, p.approved ? 1 : 0, p.file, p.title, planner_name(p));
			for (const Thread& t : p.threads) {
				out += std::format("[plan]   thread {} kind={} section=\"{}\" waiting={} resolved={} msgs={}\n", t.id, t.kind, t.section, t.waiting ? 1 : 0,
					t.resolved ? 1 : 0, t.messages.size());
				for (const Message& m : t.messages) out += std::format("[plan]     {}: {}\n", m.who, m.text.substr(0, 160));
			}
		}
		out += std::format("[plan] pending={}\n", pending_.size());
		std::fprintf(stderr, "%s", out.c_str());
		return;
	}
	if (what == "open" || what.starts_with("open:")) {
		scan();
		if (what.size() > 5) {
			open(what.substr(5));
			return;
		}
		const auto list = recent(1);
		if (list.empty()) std::fprintf(stderr, "[plan] no plan\n");
		else open(list.front()->id);
		return;
	}
	if (what == "choose" || what == "choose-all") {
		choose(what == "choose-all");
		return;
	}
	if (what.starts_with("file:")) {
		review_file(what.substr(5));
		return;
	}
	if (!review_ || !review_->is_open()) {
		const auto list = recent(1);
		if (list.empty()) {
			std::fprintf(stderr, "[plan] no plan for %s\n", what.c_str());
			return;
		}
		open(list.front()->id);
	}
	review_->test(what);
}

} // namespace ed::plan
