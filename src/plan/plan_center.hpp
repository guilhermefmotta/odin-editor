// Plan Review: the plans the planners make, reviewed with them (docs/features.md, "Plan Review").
//
// Where plans come from (scanned in the open sessions' conversations, every engine):
//   - Claude's plan mode: ExitPlanMode (its input's `plan`), on its approval card or, from a transcript,
//     its tool card; each new call is a version, the card's answer says if it was approved
//   - an ACP agent's plan (session/update "plan": the TodoWrite the protocol maps it to), as a checklist;
//     a change of its entries' text is a version (a status change refreshes the last one)
//   - a plan file a session wrote (Write / Edit of plan*.md, plano*.md, plans/…, planos/…): each
//     write is a version
// A plan is kept in <config>/plans/<session key>/ (plan.json, file-<name>.json); an engine's plan is
// materialized there as plan-v<N>.md (what the user edits), a plan file is edited in place.
//
// The review (plan/plan_review): the plan as an editable markdown document, "How it was made" (the
// planner's trail, evidence per section), threads anchored to sections, versions and their diffs.
// Messages go to the planner's session (resumed when it ended; queued while it works; while its plan
// waits for approval a question goes back as feedback, the plan's "Keep planning"); its answer is
// found after the message (its ref) once the turn is over. The user's edits, on save / close, go as
// ONE message with a diff (debounced, never for nothing, per-plan "Notify planner on save").
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "plan/plan_model.hpp"

#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {

namespace session {
class AgentView;
}

namespace plan {

namespace fs = std::filesystem;

class PlanReview;

class PlanCenter : public Module {
public:
	explicit PlanCenter(EditorApp& app);
	~PlanCenter() override;
	void init() override;
	void shutdown() override;

	// ---- entry points ----
	bool has_plan(const std::string& session_key);
	// the session's latest plan (the session menu)
	void review_session(const std::string& session_key);
	// the plan card of a session's conversation (ExitPlanMode's "Review Plan…")
	void review_block(const std::string& session_key, size_t block);
	// a plan file (its tab, the palette): the plan of the session that wrote it
	void review_file(const fs::path& file);
	// "AI: Review Plan…": the recent plans of the workspace shown (its sessions'), one picked; the menu's
	// last item lists every workspace's (`all_workspaces`)
	void choose(bool all_workspaces = false);
	void open(const std::string& plan_id);
	// tests (EDITOR_RUN plan:<what>): open, grill, ask:<text>, select:<section>, edit:<text> (appended),
	// replace:<a>=><b>, save, close, approve, resolve:<n>, apply:<n>, again:<n>:<text>, view:<n>, side:trail|threads,
	// notify:on|off, dump
	void test(const std::string& what);

	// ---- what the review does ----
	Plan* plan(const std::string& id);
	std::vector<const Plan*> recent(size_t max = 12) const;
	// recent(), only the plans of sessions of workspace `workspace` ("" every one; a plan whose session is
	// not known to any workspace counts as the shown one's); `hidden`: how many were left out
	std::vector<const Plan*> recent_in(const std::string& workspace, size_t max, size_t* hidden = nullptr) const;
	// the file the user edits (the plan file, else plan-v<N>.md in the plan's folder: written when missing)
	fs::path doc_path(const Plan& plan) const;
	std::string read_doc(const Plan& plan) const;
	// the user saved (closing: the review closes): written; the edits told to the planner (debounced;
	// at once when closing); false when it could not be written
	bool save_doc(Plan& plan, const std::string& text, bool closing);
	void ask(Plan& plan, const std::string& section, const std::string& quote, const std::string& question, const std::string& thread_id = {});
	void grill(Plan& plan);
	void apply(Plan& plan, const std::string& thread_id);
	void resolve(Plan& plan, const std::string& thread_id);
	void set_notify(Plan& plan, bool on);
	// the planner's plan waits for approval (ExitPlanMode's card): its block
	bool pending_approval(const Plan& plan, size_t* block = nullptr);
	// approved with the user's text as the plan (Claude takes the edited plan as the approved one)
	bool approve(Plan& plan, const std::string& text);
	// the planner's conversation as steps (its trail; empty when the session is not open)
	std::vector<Step> steps(const Plan& plan);
	// a trail item clicked: the file opened, else the chat scrolled to it
	void reveal(const Plan& plan, const TrailItem& item);
	void open_file(const std::string& path);
	// who made it ("Planner · Claude Code")
	std::string planner_name(const Plan& plan) const;
	void seen(Plan& plan);
	void save(const Plan& plan) const;
	// the review's status line ("" none)
	const std::string& note(const std::string& plan_id) const;

private:
	void load();
	void scan();
	void scan_view(session::AgentView& view);
	Plan& plan_for(session::AgentView& view, Source source, const std::string& file);
	void collect();
	bool deliver(Plan& plan, const std::string& text, const std::string& kind, const std::string& thread_id, const std::string& ref);
	void notify_edits(const std::string& plan_id, bool now);
	void changed(Plan& plan, const std::string& note = {});
	fs::path folder(const Plan& plan) const;
	std::string next_ref(char kind);

	struct Pending {
		std::string plan, thread, kind, ref, key;
		size_t start = 0;    // the conversation's size when it went as feedback (by_ref false)
		bool by_ref = true;  // its answer follows the user message carrying the ref
		bool turn_seen = false;
	};
	std::map<std::string, Plan> plans_;
	std::vector<Pending> pending_;
	std::map<std::string, std::string> seen_sig_;   // session key -> what was scanned
	std::map<std::string, std::string> acp_ident_;  // plan id -> its ACP entries' text
	std::map<std::string, std::string> notes_;      // plan id -> the status line
	std::map<std::string, std::string> held_;       // plan id -> edits held while its plan waits for approval
	std::string notify_plan_;                        // the plan whose edits wait for the debounce
	Timer timer_, notify_timer_;
	int ref_seq_ = 0;
	std::unique_ptr<PlanReview> review_;
	Rid menu_ = R_INVALID_ID;
	std::vector<std::string> menu_ids_;
};

} // namespace plan
} // namespace ed
