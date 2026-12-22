// The Plan Review sheet (plan/plan_center: where plans come from, how the planner is told): a
// dismissible modal over the editor. The plan as an editable markdown document; on the right "How it
// was made" (evidence per section, the planner's trail: a click opens the file / the chat there) or the
// threads; Show › the versions and their diffs. Few buttons: Ask the Planner…, Grill This Plan, Save,
// Close, Approve with My Edits (only while plan mode waits for approval). States: Draft, Waiting for
// planner, Updated vN, Approved.
#pragma once

#include "plan/plan_model.hpp"

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;

namespace plan {

class PlanCenter;

class PlanReview {
public:
	PlanReview(EditorApp& app, PlanCenter& center);
	~PlanReview();
	PlanReview(const PlanReview&) = delete;
	PlanReview& operator=(const PlanReview&) = delete;

	void open(const std::string& plan_id);
	bool is_open() const;
	void close();
	const std::string& plan_id() const { return plan_id_; }
	// the plan changed (a version, an answer, a state): the header, the side, the document when untouched
	void refresh();
	void test(const std::string& what);

private:
	struct Hit {
		PlanReview* self = nullptr;
		std::function<void()> fn;
	};
	struct View {
		enum class Kind { Copy, Version, Diff } kind = Kind::Copy;
		int a = 0, b = 0; // versions (0: your copy)
	};
	bool build();
	Plan* plan();
	std::string text() const;
	void load_doc();
	void save(bool closing);
	void render_header();
	void render_side();
	void render_trail(Plan& p);
	void render_threads(Plan& p);
	void render_views();
	void show_view(int index);
	void annotate();
	void begin_ask(const std::string& thread_id);
	void send_ask();
	void end_ask();
	void select_section(const std::string& name);
	void on_click(Rid button, std::function<void()> fn, bool fixed);
	static void on_hit(Rid button, void* user_data);
	static void on_text_changed(Rid editor, void* user_data);
	static int on_editor_event(Rid editor, const REvent* event, void* user_data);
	Rid add_xml(Rid parent, const std::string& xml);

	EditorApp& app_;
	PlanCenter& center_;
	std::unique_ptr<ModalPanel> modal_;
	std::string plan_id_;
	Rid root_ = R_INVALID_ID, box_ = R_INVALID_ID, editor_ = R_INVALID_ID, viewer_ = R_INVALID_ID, side_ = R_INVALID_ID;
	Rid state_ = R_INVALID_ID, state_box_ = R_INVALID_ID, sub_ = R_INVALID_ID, views_ = R_INVALID_ID, note_ = R_INVALID_ID;
	Rid notify_ = R_INVALID_ID, approve_ = R_INVALID_ID, askbox_ = R_INVALID_ID, ask_about_ = R_INVALID_ID, ask_input_ = R_INVALID_ID;
	Rid tab_trail_ = R_INVALID_ID, tab_threads_ = R_INVALID_ID;
	std::string loaded_;      // the document as loaded / last saved
	std::string loaded_path_; // the file it came from
	int loaded_version_ = 0;  // the plan's latest version then
	bool threads_mode_ = false;
	bool syncing_ = false;
	int view_ = 0;
	std::vector<View> view_list_;
	// the question being written: its section, quote, thread ("" a new one)
	std::string ask_section_, ask_quote_, ask_thread_;
	std::vector<std::unique_ptr<Hit>> hits_, row_hits_;
	std::vector<TrailItem> trail_; // what the side shows (clicks)
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace plan
} // namespace ed
