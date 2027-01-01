// An AI session tab (any engine): one session's conversation (ChatView), a composer,
// and the files the session changed since it started (git diff against the
// session's base revision), each with its diff, a revert and a reviewed mark.
// The tab lives in the active editor pane; closing it ends the process (the
// conversation stays in the engine's history and can be resumed).
#pragma once

#include "session/agent_session.hpp"
#include "session/session_history.hpp"
#include "engine/engine.hpp"
#include "session/ai_changes.hpp"
#include "session/changes_tree.hpp"
#include "session/chat_view.hpp"
#include "session/direct_route.hpp"
#include "session/fanout.hpp"
#include "session/fork.hpp"
#include "session/lanes.hpp"
#include "session/session_model.hpp"
#include "session/image_preview.hpp"
#include "session/question_dialog.hpp"
#include "session/stuck.hpp"
#include "session/view_state.hpp"
#include "hub/hub_model.hpp"
#include "modes/modes.hpp"
#include "core/power.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <deque>
#include <functional>
#include <memory>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

namespace ed {

class MentionPicker;
class SlashPicker;
class ModalPanel;

namespace session {
class SubagentViewer;
class SkillSheet;
class StatusSheet;
class DiagnoseSheet;
class ContextEditor;
class ContextEdit;
}

class EditorApp;

namespace session {

class AgentView {
public:
	// what the view needs from the sessions module, which owns the records
	struct Host {
		std::function<SessionRecord*(const std::string& key)> record;
		std::function<void(const std::string& key)> changed; // the record changed: save, repaint the list
		std::function<void(const std::string& key)> attention; // an approval waits / a turn ended
		std::function<void(const std::string& key)> closed;    // the tab was closed
		std::function<void(const std::string& key)> open_terminal;
		std::function<void(const std::string& key)> groups_changed; // the places the session works in changed
		std::function<void(const std::string& key)> show_builds;    // its composer's Builds button
		std::function<void(const std::string& key)> builds_changed; // a build started / ended
		// session clips: one kept (the chat's pin / menu), the modal opened
		std::function<void(const std::string& key, int block, const std::string& text)> save_clip;
		std::function<void(const std::string& key)> show_clips;
		// files Claude asked to review (mark_for_review): absolute path, note; and one reviewed
		std::function<std::vector<std::pair<std::string, std::string>>(const std::string& key)> review_marks;
		std::function<void(const std::string& key, const std::string& path)> review_done;
		// "Always allow…" on a prompt: the rule editor (session/approvals); unset: Claude Code's "always"
		std::function<void(const std::string& key, size_t block)> always_allow;
		// that engine added to the session, and made its primary (Sessions::continue_in)
		std::function<void(const std::string& key, const std::string& engine)> continue_in;
	};

	// one group per repository / worktree the session touched, and "Outside git"
	// (the agent tab's Changes pane and the sidebar's WORKING ON tree)
	struct ChangeGroup {
		fs::path root; // empty: files outside any repository
		std::string name, branch, base, error;
		std::string base_label; // "origin/develop @ 1a2b3c4": what the branch is compared with
		std::string repo;      // the repository's name (a worktree: its main checkout's folder)
		std::string head;      // HEAD's short sha (a detached HEAD is named after it)
		bool own = false;      // the session's own repository
		bool worktree = false; // a linked worktree (git worktree add)
		std::vector<ReviewFile> files; // relative to root (outside git: absolute, '/' separators)
		int conflicts = 0;             // files with merge conflicts (git diff --diff-filter=U)
		// another workspace shares this folder: the changes here that are not the session's workspace's
		// ("Other changes", folded; workspace/workspace_changes)
		bool other = false;
	};

	AgentView(EditorApp& app, Host host, const SessionRecord& record);
	~AgentView();
	AgentView(const AgentView&) = delete;
	AgentView& operator=(const AgentView&) = delete;

	const std::string& key() const { return key_; }
	// the session's transcript (~/.claude/projects/<folder>/<id>.jsonl), empty before it has an id
	fs::path transcript_path() const;
	const engine::HistoryProvider& history() const;
	// Changes shows this place only (unless "all" is on): a repository / worktree root, or
	// "Outside git" when `outside`; an empty root goes back to the session's own place
	void select_place(const fs::path& root, bool outside = false);
	// reviewed and listed files of a changes group (tests hidden when "Hide tests" is on)
	std::pair<int, int> reviewed_of(size_t group) const;
	// the primary engine's session: its conversation is the one on screen
	AgentSession& session() { return *session_; }

	// ---- the engines this session runs on (session/lanes, docs/plans/multi-engine-sessions.md; agent_view_lanes.cpp) ----
	// One conversation, on screen; one lane per engine, all able to work at the same time. The primary gets
	// what the composer sends; the others what send_to_lanes gives them.
	struct LaneInfo {
		std::string engine, name;      // "codex", "Codex"
		std::string model, mode;       // as set ("" the engine's default)
		std::string session_id;        // the engine's own ("" none yet)
		AgentSession::State state = AgentSession::State::Idle;
		bool primary = false, running = false, paused = false, stuck = false;
		size_t queued = 0;             // messages of send_to_lanes waiting for its turn's end
		size_t pending = 0;            // approvals / questions waiting for the user
		double cost_usd = 0.0;         // its last turn's cost
		int64_t unseen = 0;            // blocks of the conversation it has not been told yet
	};
	std::vector<LaneInfo> lanes() const;
	// one engine's session (nullptr: the session does not run on it)
	AgentSession* lane_session(const std::string& engine);
	const AgentSession* lane_session(const std::string& engine) const;
	// by "<key>#<engine>" (session/lanes: lane_key); a plain key: the primary's
	AgentSession* session_by_key(const std::string& key);
	// by AgentSession::writer_key (the file claims)
	AgentSession* session_by_writer(const std::string& writer_key);
	// each engine's session, the primary's first
	std::vector<AgentSession*> all_sessions() const;
	// one more engine; the others are left alone, its process starts with its first message, which carries the
	// bot's persona and the conversation so far. false (and why): unknown, or there already
	bool add_lane(const std::string& engine, const std::string& model = {}, const std::string& mode = {}, std::string* error = nullptr);
	// an engine leaves: its process ends, what it said stays. The primary gone: the next one takes over.
	// false: not one of them, or the last
	bool remove_lane(const std::string& engine, std::string* error = nullptr);
	// it answers from now on, at once: an engine at work finishes its turn, the next message goes to this one with
	// what it has not seen (while a saved conversation loads: once it is there)
	bool make_primary(const std::string& engine, std::string* error = nullptr);
	// The same message to these engines, shown once; each answers in parallel (one at work gets it when its turn
	// ends). The fan-out's id, which the message and every block of the answers carry (Block::fanout); "" (and why)
	// when nothing was sent.
	// `by`: the engine that asks the others (session_fanout; "" the user).
	std::string send_to_lanes(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images = {},
		const std::vector<FileAttachment>& files = {}, std::string* error = nullptr, const std::string& by = {});
	// the user's choice among the answers of a fan-out ("" engine: all are kept)
	void pick_answer(const std::string& fanout, const std::string& engine);
	// ---- a fan-out, each engine where it works best (agent_view_folders.cpp) ----
	// What the composer calls to send one message to several of the session's engines. `folders`: Same, all in the
	// session's folder (what two write in one file is merged as two bots' is); Worktrees, each in a git worktree of its
	// own made from the folder as it is (uncommitted changes included), its changes a card to compare, apply, undo or
	// discard; Auto: what fan_out_folders says. A folder without git: the same folder, and the chat says so. The
	// fan-out's id as send_to_lanes ("" and why: nothing was sent).
	std::string fan_out(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images = {},
		const std::vector<FileAttachment>& files = {}, LaneFolders folders = LaneFolders::Auto, std::string* error = nullptr, const std::string& by = {});
	// what Auto does with this message (never Auto): the composer's choice shows it
	LaneFolders fan_out_folders(const std::vector<std::string>& engines, const std::string& text) const;
	// Worktrees can be chosen here; false: `why` ("its folder is not a git repository")
	bool can_give_worktrees(std::string* why = nullptr) const;
	// (flow/flow_lanes) the engines at rest leave their worktrees; one of them works in, or has a message for, this one
	void leave_copies();
	bool holds_copy(const std::string& name) const;
	void note_lanes(const std::string& key, const std::string& text); // every engine is told with its next message
	// told (UI thread) when a lane comes, goes, becomes the primary or changes state
	void on_lanes_changed(std::function<void()> listener) { lane_listeners_.push_back(std::move(listener)); }
	// every engine together: one waits for the user: Waiting; else one works: Working; else one starts; else the primary's
	AgentSession::State state() const;
	size_t pending_approvals() const;
	bool any_running() const;     // a process of any of them runs
	bool lanes_at_work() const;   // an engine beside the primary is at work, or has something waiting
	void interrupt_lanes();       // the turns at work interrupted, every engine's
	void stop_lanes();            // every process ended
	void apply_engine_scope(const std::vector<std::string>& add_dirs, const std::string& system_prompt); // Sessions::apply_scope, every engine
	// ---- Lean / Terse (modes/modes.hpp; session/agent_view_modes.cpp) ----
	// its modes again, on every engine it runs on (they changed here, in its bot or in Settings › AI)
	void apply_modes();
	// its own level of a mode ("" its bot's / the settings'), kept in its record
	void set_session_mode(modes::Mode mode, const std::string& level);
	// the output condenser on / off for this session only (Send ▾; condense/engines.hpp)
	void set_session_condense(bool on);
	void test_lane(const std::string& what); // EDITOR_RUN lane:<what>
	bool valid() const;
	// shows the tab (adding it to the active pane when it is not in one)
	void show();
	// takes the tab out of the panes; the session keeps running (another workspace is open)
	void detach();
	// its tab is in one of the panes (a session opened here, wherever it runs)
	bool in_panes() const;
	// it has work under way a closed tab must not end: a turn, a question / permission waiting, background
	// tasks, queued messages, a usage-limit pause that resumes by itself (docs/plans/multitasking.md B2b)
	bool keeps_running() const;
	// the composer's text and the queued messages kept for when its view is built again (session/view_state);
	// given back into the composer by restore_view_state (false: nothing was kept)
	void save_view_state() const;
	bool restore_view_state();
	// where its chat is now (scroll anchor, cards opened, selection: docs/plans/multitasking.md M6), and put
	// back (once its saved conversation is shown when it is still loading)
	ViewPlace chat_place() const;
	void set_chat_place(const ViewPlace& place);
	// the sidebar's TEAM & BOTS rows pushed again (or left alone when it is not the session in front)
	void refresh_presence();
	void focus_composer();
	// starts Claude now (a new session: its models and permission mode show at once)
	void start_now();
	// a saved session: its transcript rendered from the .jsonl, the next turn resumes it
	void load_transcript(const fs::path& jsonl);
	// A saved session reopened: the conversation the editor kept (session/session_history), else the
	// engine's transcript `jsonl` (a session from before that copy: imported into it). Both missing: an
	// empty chat.
	// `outside`: the engine's own history of it, whose turns continued outside Odin (`claude --resume`, a
	// terminal) the copy takes (session/session_history: sync_history)
	void load_saved(const fs::path& jsonl, EngineSource outside = {});
	// an open tab (not at work): the turns continued outside Odin since, taken now
	void sync_outside(EngineSource outside);
	// the conversation's settled blocks written to the editor's history (what is new since the last write)
	void save_history();
	// "@path " typed into the composer
	void insert_mention(const std::string& text);
	// at the message box's caret (a clip inserted)
	void insert_into_composer(const std::string& text);
	// a context block for the next message, as a chip above the composer (src/browser: an element
	// picked in the page with its picture, the page's console errors): `markdown` goes after the text
	void attach_context(const std::string& label, const std::string& markdown, const std::string& png);
	// a browser tab chosen in the "@" list: its design (browser/design.hpp) read, then a chip;
	// `token`: how the message names it ("stitch-home")
	void attach_page(uint64_t tab, const std::string& token);
	// the tab's widgets (src/browser fills the header's browser chip and the composer's strip)
	Rid root() const { return root_; }
	// the chat scrolled to a block whose text still starts with `start`
	bool jump_to_block(int block, const std::string& start);
	// the text of a block, the chat's selection
	std::string block_text(int block) const;
	std::string chat_selection() const;
	// the 📌 button's count
	void set_clip_count(size_t n);
	// files dropped on the composer or the chat (and EDITOR_RUN drop:): images attached, others mentioned
	void accept_files(const std::vector<fs::path>& paths);
	// every file the bot flagged for review is marked reviewed (ai.accept_all)
	void accept_all_changes();
	// everything the agent's last turn wrote, undone (or redone) at once: Mod+Z in the conversation
	void undo_turn(bool redo);
	bool can_undo_turn(bool redo) const;
	// replaces what the composer holds (not sent), and gives it the keyboard
	void set_composer_text(const std::string& text);
	// sends what the composer has, as the Send button does (an engine switch that takes over)
	void send_composer() { send(); }
	// a message from the editor (a review's comments): sent now, or queued while a turn is at work
	// (the chip above the composer), without touching what the user is typing. false: not delivered
	bool deliver(const std::string& text, bool front = true); // front false: the tab in front stays (nothing sent while a limit pauses it)
	// "Use" in the engine switcher, the engine pill's menu, "engine:" in the tests: the engine added when the
	// session does not run on it, and made its primary, at once (a turn at work goes on where it is)
	void continue_on(const std::string& engine_id);
	// updates this session's permission mode when Settings › AI's global bypass switch changes
	void apply_bypass(bool on);
	// the engine pill's menu: the engines it runs on, the primary changed, another one added
	void choose_engine(); // the engines it does not run on yet, to add one
	// the context meter's menu: its numbers, compact / continue fresh, Token Usage
	void choose_context();
	// Continue fresh / Edit Context: the record drops the old engine session id (its name stays)
	void forget_engine_session();
	// "Edit Context…" (the context menu, the palette's claude.edit_context): the modal that curates what the
	// model carries (session/context_editor); tests: EDITOR_RUN ctx-edit:<what>
	void edit_context();
	void test_context_edit(const std::string& what);
	// the context editor's Apply: the same engine restarted fresh in this tab with only what `edit` keeps,
	// the pinned notes (saved with the session) and the summary; false (and why, on the status bar)
	// while a turn runs
	bool apply_context_edit(const ContextEdit& edit, const std::string& notes, const std::string& summary);
	// only the change groups of these folders (an external panel's selected item); empty: all
	void set_scope_filter(std::vector<fs::path> scope);
	void refresh_changes();
	// the session's workspace's changes (or which workspaces share folders) changed: GIT CHANGES is
	// split again ("Other changes"), no git run
	void reisolate();
	// a bot's question: its dialog (the block, or the newest one waiting when npos); false: none shown
	bool ask(size_t block = static_cast<size_t>(-1));
	// what this session waits for, answered in a dialog: its question; else, when its turn ended waiting
	// (set_status), its last words with a field for the answer. false: nothing to ask (a permission has its card)
	bool ask_waiting();
	// AI CHANGES: what the session's own tools changed, from its transcript (session/ai_changes)
	struct AiRow {
		std::string path;   // absolute, '/' separators
		std::string shown;  // relative to the session's folder / a workspace root / "~/"
		char state = 'M';   // M modified, A created, D deleted, R back as it was, ? baseline unknown
		int added = 0, removed = 0, edits = 0;
	};
	void refresh_ai();
	const std::vector<AiRow>& ai_rows() const { return ai_rows_; }
	void show_ai_diff(const std::string& path);
	void review_diff(const std::string& diff_key, std::function<void()> again); // Accept / Reject on its hunks
	std::string asker_name(const std::string& agent) const; // the bot that asks: a teammate's name, else its id
	void tell_screen_reader(); // the conversation's name says what the agent does; a change of it is read
	std::string told_state_, told_name_;
	void files_changed_here(); // files written by an undo: the editor, git and the changes read again
	void show_ai_diff_text(const std::string& key, const std::string& title, const std::string& text, const fs::path& dir, const std::string& path);
	void show_ai_all(const std::string& only_root = {});
	// AI CHANGES: a repository's header (its files under it)
	void add_ai_group_header(const std::string& root, int added, int removed, int files_count);
	std::set<std::string> ai_collapsed_; // AI CHANGES groups folded (their root)
	// after a frame: the Changes headers fitted again when the pane's width changed
	void refit();
	// one diff tab of everything the session changed
	void show_all_diffs();
	const std::vector<ChangeGroup>& groups() const { return groups_; }
	void show_diff(size_t group, const std::string& path);
	void diff_group(size_t group);
	void mark_file_reviewed(const fs::path& root, const fs::path& file);
	// a file of a group is marked reviewed (in the session record)
	bool file_reviewed(size_t group, const ReviewFile& file) const;
	// what Claude reports through the editor's MCP tools (set_status), under the title
	void set_agent_status(std::string text, std::string state);
	// a repository / worktree the session works in becomes a folder of the workspace
	void keep_group(size_t group);
	// the sessions list: "working · 2 agents", "needs you", "2 agents running", "paused until 20:40", ""
	std::string activity_summary() const;
	// the main agent works or waits, or an agent / command it started runs
	bool busy() const { return session_->conversation().activity().active() || lanes_busy(); }
	// "Claude: Diagnose Changes": GIT CHANGES' inputs and decisions in <config>/logs/changes-diagnose.txt
	void diagnose_changes();
	// Zen mode: the conversation alone (the changes pane hidden)
	void set_zen(bool on);
	// the first agent this session started, in its viewer (EDITOR_RUN subagent, tests)
	void open_first_agent();
	// the sheet of a skill card (its block); tests: the first skill the session used
	void open_skill(size_t block);
	void open_first_skill();
	// tests: the chat's first match of `text` selected, as Mod+F does it
	void test_find(const std::string& text);
	// AI CHANGES again (Claude asked for a review, one was reviewed)
	void update_ai();
	// its title changed (claude_sessions: renamed, the engine named it): its tab and header follow
	void titles_changed();
	// its name edited in place in its header (Enter keeps it, Esc cancels)
	void begin_rename();

	// ---- slash commands, MCP servers, the engine's sign-in (session/agent_view_engine.cpp) ----
	// what the composer's "/name args" does: the editor's UI for an interactive command (true), else
	// it is sent as typed (false)
	bool run_slash(const std::string& text);
	// an MCP server's sign-in: the engine's flow (a browser page; the server reconnects once it is
	// done), else its CLI in a terminal (then reconnected until it connects)
	void mcp_authenticate(const std::string& server);
	void mcp_login_in_terminal(const std::string& server);
	void mcp_reconnect(const std::string& server);
	void mcp_toggle(const std::string& server, bool enabled);
	// the engine's own sign-in: in the session when it can, else its login command in a terminal
	void engine_login();
	// the status sheet (/status, /cost, /context): model, context, cost, MCP servers
	void show_status();
	// tests: the composer's slash list, the status sheet's text
	std::string test_engine_dump() const;
	// tests / the status bar: the context meter's text ("64% · 128k/200k", "" none) and its tooltip
	std::string context_text() const;
	std::string context_tip() const { return context_tooltip(); }

	// ---- a message typed while it works (agent_view_busy.cpp, session/fork, docs/plans/multitasking.md B4) ----
	// a parallel run of this chat for `text` (a fork: its card here, a note to the next turn when it ends);
	// false: it could not start (said in the chat)
	bool fork(const std::string& text, const std::vector<ImageAttachment>& images = {}, const std::vector<FileAttachment>& files = {}, bool isolate = false);
	// `text` written into the turn at work (Claude Code); false: no turn, or an engine that can't
	bool steer_message(const std::string& text);
	// the ▾ beside Send: Run in parallel / Steer / Queue / Interrupt & Send (the composer's message)
	void busy_menu(float x = -1.0f, float y = -1.0f);
	// the queued messages' sheet: each one edited, moved, removed, sent now
	void open_queue();
	// "Merge into this chat" of a fork's report (its delegation id): its answer quoted into the composer
	void merge_fork(const std::string& id);
	// the composer's message as a fork in a git worktree of its own (the Send menu's Run in a Worktree, B3e)
	void fork_composer_in_worktree();

private:
	void build();
	// `pick`: what a message typed while it works does (a key, the ▾ menu); none: Enter's ([ai] busy_send)
	void send(std::optional<BusySend> pick = std::nullopt, bool everyone = false); // everyone: to every engine of the session
	// the composer's message while a turn works: done the way `how` says (`chosen`: not Enter's setting);
	// false: not done (why said; the composer keeps it)
	bool send_busy(BusySend how, bool chosen, const std::string& message, const std::vector<ImageAttachment>& images,
		const std::vector<FileAttachment>& attached);
	BusySend busy_default() const;
	void wire_busy();                 // the ▾ beside Send, the queue chip's buttons
	void update_send_button(bool busy);
	void persist_queue() const;       // the queue on disk (session/view_state) at each change
	void queue_menu();                // the queue chip's "Send Now ▾"
	void interrupt_and_send();        // Interrupt & Send: asks first (the turn at work stops)
	void fill_queue_sheet();
	void commit_queue_edits();        // the sheet's fields into the queue
	bool test_busy(const std::string& what);
	Rid send_more_ = R_INVALID_ID, busy_menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> busy_actions_;
	std::unique_ptr<ModalPanel> queue_modal_;
	Rid queue_rows_ = R_INVALID_ID, queue_sheet_note_ = R_INVALID_ID;
	std::vector<Rid> queue_editors_;
	std::vector<std::function<void()>> queue_sheet_actions_;
	bool queue_restored_ = false; // given back after a restart: sent only when asked (Send / Edit)
	bool busy_shown_ = false;     // the Send button says the busy action
	void update_header();
	// the header's context meter (how full the window is) and its Compact / Continue fresh button
	void update_context();
	// the meter's button: /compact on an engine that has it, else the same engine afresh with a handoff
	bool can_compact() const;
	void compact_context();
	std::string context_tooltip() const;
	Rid ctx_label_ = R_INVALID_ID, ctx_button_ = R_INVALID_ID;
	std::string ctx_shown_; // what the meter shows now (label|level|button): repainted only when it changes
	std::string agent_status_, agent_state_;
	void update_files();
	void update_sections();
	void revert_ai(const std::string& path);
	void open_ai_menu(const std::string& path, float x, float y);
	static void on_ai_menu_item(Rid item, void* user_data);
	static int on_ai_row_event(Rid widget, const REvent* event, void* user_data);
	std::string shown_path(const fs::path& path) const;
	void revert(size_t group, const std::string& path);
	void review_group(size_t group);
	void revert_group(size_t group);
	// the key a file's "reviewed" mark is kept under in the session record
	std::string review_key(const ChangeGroup& group, const ReviewFile& file) const;
	bool in_workspace(const fs::path& root) const;
	void update_link_roots();
	void choose_model();
	void choose_mode();
	void open_menu(Rid anchor); // menu_ under a header button
	void sync_record();
	void apply_persona(AgentSession& session, const std::string& agent);
	std::string engine_handoff(const std::string& engine) const; // the hidden handoff (session/handoff)
	Timer history_timer_;         // the conversation's settled blocks appended to its history as it goes
	std::string base() const;
	std::vector<fs::path> workspace_root_paths() const;
	std::vector<fs::path> scope_filter_;
	fs::path repo() const;

	static void on_clicked(Rid button, void* user_data);
	static int on_composer_event(Rid editor, const REvent* event, void* user_data);
	static int on_drop(Rid target, const RDropEvent* event, void* user_data);
	static void on_attachment_removed(Rid button, void* user_data);
	static void on_attachment_clicked(Rid button, void* user_data);
	void add_attachment(ImageAttachment image);
	void open_image(const BlockImageRef& image);
	// images go with the next message (chips above the composer); other files become "@path "
	void show_attachments();
	bool paste_image();
	static void on_root_destroyed(Rid widget, void* user_data);
	static void on_menu_item(Rid item, void* user_data);

	EditorApp& app_;
	Host host_;
	std::string key_;
	std::unique_ptr<AgentSession> session_;
	std::unique_ptr<ChatView> chat_;
	std::unique_ptr<MentionPicker> mentions_;
	std::unique_ptr<SlashPicker> slash_;
	std::unique_ptr<StatusSheet> status_sheet_;
	std::unique_ptr<ContextEditor> ctx_editor_;
	bool status_wanted_ = false;            // the sheet waits for the engine's status answers
	std::set<std::string> mcp_dismissed_;   // "needs sign-in" notices put off ("Later")
	void wire_engine();                     // the slash list (once built)
	void wire_engine_events(AgentSession& session, bool primary); // what an engine tells beyond its turns
	void wire_primary();                    // session_'s callbacks (again when another engine becomes the primary)
	void add_mcp_notice();                  // the chat's "🔑 <server> needs sign-in" on the main bubble
	bool mcp_notice_action(const std::string& id); // its buttons ("mcp:auth:<server>"...); false: not one
	std::string status_markdown() const;
	std::unique_ptr<QuestionDialog> questions_;
	std::vector<ImageAttachment> attachments_;
	// files attached to the next message (session/attachments): read, copied and extracted on a worker
	struct PendingFile {
		FileAttachment file;
		int id = 0;
		bool ready = false;
	};
	std::vector<PendingFile> attached_files_;
	int next_file_id_ = 0;
	std::vector<Rid> file_buttons_, file_opens_; // their chips' × and name buttons, in the same order
	static void on_file_removed(Rid button, void* user_data);
	static void on_file_clicked(Rid button, void* user_data);
	// a file to go with the next message: its "@name" token ("" when it cannot: a toast says why)
	std::string attach_file(const fs::path& path);
	// every attachment's token (images and files), for the @ list and the composer's pills
	std::vector<std::string> attachment_names() const;
	// the "@name" tokens of attachments in the composer painted as pills
	void update_tokens();
	// an attachment shown by its token: the picture, the document's preview
	bool open_attachment(const std::string& name);
	// Mod+V with paths of files as the clipboard's text (a file copied as its path): attached
	bool paste_files();
	void wire_attachments();  // the @ list's callbacks (attachments, recent ones, Browse…)
	std::string pasted_image_name() const; // "pasted-image-N.png", N the first one free in the message
	void composer_cleared(); // the message went: the @ list closed, no pills left
	void add_file_chips();    // the files' chips (show_attachments, after the images')
	bool test_attach(const std::string& what); // EDITOR_RUN sess:attach:..., mention:, pick:, attachments
	// ---- a message sent straight to bots ("@frontend fix x", agent_view_direct.cpp, session/direct_route) ----
	// the bots "@" can address: the team's enabled ones but the orchestrator
	std::vector<BotRef> direct_bots() const;
	// a message starting with bot mentions: run by the editor (flow/flow_center's direct), shown here as
	// sent to them, never this session's model's turn; false when it is not one (it goes as usual)
	bool send_direct(const std::string& text, const std::vector<ImageAttachment>& images, const std::vector<FileAttachment>& attached);
	void wire_direct();                       // the @ list's bots, the chat's "@bot" links
	void open_bot(const std::string& bot);    // an "@bot" of a sent message: its session of this chat
	std::vector<Rid> attachment_buttons_; // their × buttons, in the same order
	std::vector<BlockImageRef> attachment_refs_; // their pictures (thumbnails), in the same order
	std::vector<Rid> attachment_thumbs_;         // the thumbnail buttons, in the same order
	std::unique_ptr<ImagePreview> preview_;
	std::unique_ptr<SkillSheet> skill_sheet_;
	// the skills of this machine (session/skill_use, hub/hub_model), read again after a while
	const std::vector<hub::SkillFile>& skill_index();
	std::vector<hub::SkillFile> skill_index_;
	double skill_index_at_ = -1.0;
	Rid attachments_box_ = R_INVALID_ID;
	Rid root_ = R_INVALID_ID, composer_ = R_INVALID_ID;
	Rid title_ = R_INVALID_ID, cwd_label_ = R_INVALID_ID, state_ = R_INVALID_ID, state_box_ = R_INVALID_ID;
	Rid send_button_ = R_INVALID_ID, stop_button_ = R_INVALID_ID;
	Rid files_ = R_INVALID_ID, files_count_ = R_INVALID_ID, files_stats_ = R_INVALID_ID;
	float fitted_width_ = 0.0f;
	Rid menu_ = R_INVALID_ID;
	std::vector<std::string> menu_values_;
	bool menu_is_model_ = false;
	bool menu_is_ctx_ = false;    // the context meter's menu

	struct Binding {
		AgentView* self;
		int what;         // which button
		std::string path; // a file row's path
		size_t group = 0; // the changes group of the row / header
	};
	std::deque<Binding> bindings_, file_bindings_;
	std::vector<ChangeGroup> groups_;
	std::vector<ChangeGroup> raw_groups_; // as git found them (groups_: split by the workspace's ledger)
	std::vector<ChangeGroup> isolated(const std::vector<ChangeGroup>& raw) const;
	std::set<std::string> collapsed_groups_; // roots ('/' paths; "" outside git)
	// folder -> its `git rev-parse --show-toplevel` ("" none), shared with the workers
	struct ToplevelCache;
	std::shared_ptr<ToplevelCache> toplevels_;
	int files_generation_ = 0;
	bool refreshing_ = false, refresh_again_ = false;
	bool transcript_pending_ = false; // load_transcript in progress: the first Changes refresh waits for it
	fs::path history_path_;           // <config>/session-history/<key>.jsonl
	size_t history_written_ = 0;      // the blocks up to here are in it
	std::optional<ViewPlace> pending_place_; // set_chat_place before its saved conversation was shown (M6)
	void apply_pending_place();
	bool transcript_part_ = false;    // the chat shows a long transcript's newest part, the whole is on its way
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	Rid tests_button_ = R_INVALID_ID, all_button_ = R_INVALID_ID;
	// AI CHANGES
	struct AiState;
	std::shared_ptr<AiState> ai_; // the transcript's log, read on workers (one refresh at a time)
	std::vector<AiRow> ai_rows_;
	bool ai_commands_ = false, ai_refreshing_ = false, ai_again_ = false;
	// what the session's agents touched (their edits, their commands' folders): the places GIT CHANGES looks at too
	std::vector<std::string> ai_touched_files_, ai_touched_dirs_;
	int ai_generation_ = 0;
	Rid ai_files_ = R_INVALID_ID, ai_count_ = R_INVALID_ID, ai_stats_ = R_INVALID_ID, ai_note_ = R_INVALID_ID;
	Rid ai_body_ = R_INVALID_ID, git_body_ = R_INVALID_ID, ai_toggle_label_ = R_INVALID_ID, git_toggle_label_ = R_INVALID_ID;
	std::deque<Binding> ai_bindings_;
	Rid ai_menu_ = R_INVALID_ID;
	std::string ai_menu_path_;
	// the place Changes shows (PLACES in the explorer, else the session's own); "" = its own
	fs::path selected_place_;
	bool selected_outside_ = false; // "Outside git" picked
	bool places_all_ = true;        // PLACES' "all" row picked: every group shown
	std::string tab_title() const;
	// "✦ " idle, "◆ " asking, "● " working (and "⧉2 " agents running): the tab says what the session does
	std::string tab_mark() const;
	size_t picked_group() const;
	void update_tab_title();
	void ask_title();  // Claude Code's own title, once, after the first turn
	void push_name();  // a name given while it was not running, sent once it runs
	bool title_asked_ = false;
	std::string name_pushed_;
	// the activity bar over the composer: the step now, the agents and commands started (session/activity)
	void update_activity();
	void rebuild_tasks();
	// the plan card: its steps (rebuilt when the plan changes; the time of the step in progress moves)
	void rebuild_plan();
	Rid plan_button_ = R_INVALID_ID, plan_label_ = R_INVALID_ID, plan_box_ = R_INVALID_ID, plan_list_ = R_INVALID_ID;
	Rid plan_time_ = R_INVALID_ID; // the elapsed time of the step in progress
	uint32_t plan_revision_ = UINT32_MAX;
	Rid activity_box_ = R_INVALID_ID, activity_spin_ = R_INVALID_ID, activity_text_ = R_INVALID_ID, activity_meta_ = R_INVALID_ID;
	// the team's presence rows (team/presence): rebuilt when who / what state changes, animated by the activity timer
	struct PresenceRow {
		std::string key; // who|state|task
		Rid row = R_INVALID_ID, avatar = R_INVALID_ID, text = R_INVALID_ID;
		int state = 0;
		double until = 0.0; // a finished / failed one: shown until then (its hop / shake)
	};
	Rid presence_box_ = R_INVALID_ID;
	std::vector<PresenceRow> presence_rows_;
	std::vector<std::string> running_before_;
	std::unordered_set<std::string> link_asked_; // tasks whose pipeline was looked for (ci::link_of)
	struct Ending {
		std::string mascot, color, name, text;
		std::string task, what; // the side task that ended, its description
		bool failed = false;
		double until = 0.0;
	};
	std::vector<Ending> endings_;
	std::vector<ChatView::LiveRow> live_rows_; // the chat's live bubbles
	void update_presence(double now);
	bool presence_animating(double now) const;
	Rid tasks_button_ = R_INVALID_ID, tasks_label_ = R_INVALID_ID, tasks_box_ = R_INVALID_ID, tasks_list_ = R_INVALID_ID;
	Rid builds_button_ = R_INVALID_ID;
	uint32_t builds_revision_ = UINT32_MAX;
	Timer activity_timer_; // only while something runs: the spinner and the elapsed times
	Timer find_timer_;     // the find widget's matches follow new messages (once they settle)
	// keeping the computer awake while it works, a sleep seen across its work, a stall (core/power)
	bool busy_reported_ = false;
	power::SleepDetector sleep_;
	double woke_at_ = 0.0;      // wall clock: when a sleep across its work ended
	bool background_ = false;
	bool nudge_pending_ = false; // Resume: "continue" sent once the stalled turn is stopped
	Timer nudge_timer_;
	std::string stall_notice() const;
	void report_busy(bool busy);
	// the pause after a usage limit: what was in progress, when it goes on (one timer, on the wall
	// clock; re-armed on wake)
	struct LimitPause {
		UsageLimit limit;
		int64_t since = 0, resume_at = 0; // resume_at 0: not by itself
		bool auto_resume = true;
		int attempt = 0;                      // the resumes in a row that hit the limit again
		std::vector<std::string> interrupted; // background work running when it was hit
		std::string last_request, custom;     // custom: the message as the user edited it
	};
	std::optional<LimitPause> pause_;
	Timer limit_timer_, limit_tick_;
	int wake_listener_ = 0;
	int limit_attempt_ = 0;
	bool reconnecting_for_resume_ = false; // a remote session's host being connected again to resume
	size_t resume_block_ = static_cast<size_t>(-1); // the user block of the last automatic / manual resume
	std::string last_request_; // carried across resumes (the resume message is no request)
	void on_usage_limit(const UsageLimit& limit);
	void arm_limit_timer();

public:
	// a routine's session: an approval it waits for does not bring its tab forward (the inbox has it)
	void set_background(bool on) { background_ = on; }
	// the header's "⇶ flow" button: the session delegated or ran a flow (src/flow)
	void set_flow_button(bool on);
	bool background() const { return background_; }
	// "" or "no activity for 12m · may be stalled" (the inbox): the stuck banner's words first
	std::string stalled() const { return stuck_ ? stuck_.text : stall_notice(); }

	// ---- what can be done to THIS session (the header's state menu, the AI SESSIONS row's and the
	// tab's context menus, the palette, the ✕ of the lists) ----
	// the header's menu at (x, y) (window units); anchored under the state badge when x < 0
	void control_menu(float x = -1.0f, float y = -1.0f);
	// Stop: the turn interrupted (the engine's own interrupt)
	void stop_turn();
	// Force Stop: its process tree killed now; "Stopped by you" in the transcript, resumable
	void force_stop();
	// Restart: force stop, the same engine session resumed in a new process (history kept; an engine
	// that cannot resume goes on fresh with a handoff), then the queued messages delivered
	void restart_session();
	// its engine's own CLI resuming it in a terminal (Engine::resume_command)
	void open_in_terminal();
	// the approvals / questions waiting, brought into view (the question's dialog opened); a request
	// the engine made that no card shows: said, with what to do
	void show_pending();
	// the Diagnose sheet (and its text: tests, Copy)
	void diagnose();
	std::string diagnose_text() const;
	// the session says it works while its engine does nothing (session/stuck)
	const Stuck& stuck() const { return stuck_; }
	// its name in sentences ("Stopped “Fix the parser”")
	std::string display_name() const;
	// messages typed while it worked, held until the turn ends
	size_t queued() const { return queue_.size(); }
	// a message from Odin itself (Plan Review): sent now, or queued (the chip) while a turn works; the
	// composer is left alone. False when it could not go (the session does not start)
	bool say(const std::string& text);
	void send_queued_now();
	void cancel_queued();
	// tests (EDITOR_RUN sess:<what>): say:<text>, stuck, menu, kill, restart, pending, diagnose, queue:send|cancel,
	// bottom, dump
	void test_session(const std::string& what);
	// the stall notice's buttons: interrupt and tell it to go on / stop it
	void resume_stalled();
	void stop_stalled();
	// one background task stops (its ✕, its menu; the inbox, tests): key = its tool_use_id or task id
	void stop_task(const std::string& key);
	// one task's own view: an agent in the subagent viewer, a command's output file (the Background panel's Open)
	void open_task(const std::string& tool_use_id);
	// ---- a usage limit stopped it (session/usage_limit) ----
	bool paused() const { return pause_.has_value(); }
	// "paused until 20:40" ("paused · usage limit" when it does not go on by itself); "" not paused
	std::string paused_label() const;
	// when it goes on by itself (Unix seconds), 0 never
	int64_t resume_at() const { return pause_ ? pause_->resume_at : 0; }
	int64_t paused_since() const { return pause_ ? pause_->since : 0; }
	// the pause card's buttons (the inbox's, EDITOR_RUN limit:*): go on now; no automatic resume
	// (the card goes); the message it will be told
	void resume_after_limit(bool automatic);
	void cancel_auto_resume(bool quiet = false);
	void edit_resume_message();
	// what it will be told when it goes on
	std::string resume_text() const;
	// the changes drawer (badges, Mod+Alt+I): open / close it; a click on the chat closes it
	void toggle_changes();
	void expand_changes() {
		if (ai_tree_) ai_tree_->expand_all();
		if (git_tree_) git_tree_->expand_all();
	}
	void close_changes();

private:
	// the stuck check (session/stuck): every 2 s while it says it works
	Stuck stuck_;
	Timer stuck_timer_;
	StuckKind stuck_dismissed_ = StuckKind::None; // the banner hidden by the user for this episode
	Rid stuck_box_ = R_INVALID_ID, stuck_text_ = R_INVALID_ID, stuck_restart_ = R_INVALID_ID;
	void check_stuck();
	void update_stuck_banner();
	// the queued messages and their chip
	struct Queued {
		std::string text;
		std::vector<ImageAttachment> images;
		std::vector<FileAttachment> files;
		std::string fanout; // send_to_lanes: its id, and its message's block (shown already)
		uint64_t block = 0;
		bool preparing = false;                 // its worktree is being made
		std::string copy, folder, top, repo;    // the worktree it works in: its name, where in it, its top, whose copy
		bool stay = false;                      // where the engine is (a resume after a limit)
	};
	std::vector<Queued> queue_;
	// ---- the engines it runs on (agent_view_lanes.cpp) ----
	struct LaneRun {
		std::string engine;
		std::unique_ptr<AgentSession> session; // null while it is the primary: session_ is it
		LaneMirror mirror;                     // its conversation -> the one on screen
		uint64_t seen = 0;                     // the last block it was told of or said itself (its uid)
		uint64_t handed = 0;                   // the last block a handoff not sent yet tells of (restart, Edit Context)
		uint64_t sending = 0;                  // the block of the message going to it now
		std::deque<Queued> queue;              // send_to_lanes while it worked
		std::optional<std::string> reseed;     // starts over with this before its next message (Edit Context, compact)
		std::optional<LimitPause> pause;       // a usage limit (the primary's: pause_)
		int limit_attempt = 0;
		bool resumed = false;                  // its last message was a resume after a limit
		Timer limit_timer;
		std::string copy;                      // the worktree it works in ("" the session's folder)
	};
	LaneBook book_;
	std::vector<std::unique_ptr<LaneRun>> runs_; // one per lane of book_
	std::vector<std::function<void()>> lane_listeners_;
	std::string wanted_primary_;  // asked for while a saved conversation loads
	std::string stuck_engine_;    // whose stuck_ is
	bool lanes_gone_ = false;     // being destroyed
	void init_lanes(const SessionRecord& record);
	void start_lanes(const SessionRecord& record);
	void make_lane_session(LaneRun& run, const LaneRecord& lane, const std::string& agent);
	void wire_lane(LaneRun& run);
	LaneRun* run_of(const std::string& engine) const;
	LaneRun& primary_run() const;
	AgentSession& session_of_run(const LaneRun& run) const { return run.session ? *run.session : *session_; }
	std::string engine_name(const std::string& engine) const;
	std::vector<std::string> working_but(const std::string& engine) const; // the other engines in a turn
	std::string seed_lane(LaneRun& run);
	std::string delta_lane(LaneRun& run, bool handed);
	void lane_saw_all(LaneRun& run);       // up to now (a handoff made now tells it)
	void lanes_loaded();
	void apply_wanted_primary();
	void record_lanes(SessionRecord& record);
	void lanes_changed();
	void sync_lane(LaneRun& run);
	enum class Where { Home, Copies, Stay };
	std::string send_lanes(const std::vector<std::string>& engines, const std::string& text, const std::vector<ImageAttachment>& images,
		const std::vector<FileAttachment>& files, std::string* error, Where where, const std::string& by = {});
	bool give_lane(LaneRun& run, Queued message, bool next = false); // `next`: its turn in the queue came
	// ---- worktrees (agent_view_folders.cpp) ----
	void make_copies(const std::string& fanout, const std::vector<std::string>& engines, const std::string& text);
	void enter_copy(LaneRun& run, const Queued& message);
	void leave_copy(LaneRun& run);
	void drop_preparing(const std::string& why); // messages whose worktree is still being made: not sent
	bool preparing() const;
	AgentSession& at_home() { // the primary, back in the session's folder: the composer's messages go there
		if (session_->moved() && !session_->in_turn()) leave_copy(primary_run());
		return *session_;
	}
	void flush_lane(LaneRun& run);
	void reseed_lanes(const std::function<std::string(const std::string& to_engine)>& handoff);
	void reseed_lanes_from_summary();
	void settle_lanes();
	void force_stop_lanes();
	void restart_lane(const std::string& engine);
	bool lanes_busy() const;      // one that is not the primary works
	AgentSession::State lanes_state() const;
	std::string lanes_summary() const; // "Codex working"
	void pause_lane(LaneRun& run, const UsageLimit& limit);
	void arm_lane(LaneRun& run);
	void resume_lane(LaneRun& run);
	void wake_lanes();
	void check_lanes_stuck(Stuck& now, std::string& which, bool& turn);
	Stuck stuck_of(const AgentSession& s, bool resting, bool& turn) const;
	// ---- using several of them (agent_view_fanout.cpp) ----
	Rid lane_menu_ = R_INVALID_ID, lane_button_ = R_INVALID_ID; // the header's one button for its engines
	Rid lane_button() const { return lane_button_; }
	void open_lane_menu();
	std::vector<std::function<void()>> lane_actions_;
	std::vector<std::string> targets_; // the engines the composer sends to (none: the primary)
	void update_lane_chips();
	void fresh_lane_menu();
	void lane_menu(const std::string& engine);
	void lane_entries(Rid menu, const LaneInfo& lane);
	void add_entries(Rid menu);
	void lane_item(Rid menu, const std::string& text, std::function<void()> action, bool enabled = true, int checked = -1);
	void continue_primary(const std::string& engine);
	std::vector<std::pair<std::string, std::string>> models_of(const AgentSession& s) const; // value, label
	std::vector<std::pair<std::string, std::string>> modes_of(const std::string& engine) const;
	std::vector<std::string> targets() const;
	bool sends_to(const std::string& engine) const;
	void set_targets(std::vector<std::string> engines);
	void toggle_target(const std::string& engine);
	void target_all();
	void update_placeholder();
	EngineMentions mentioned(const std::string& text) const;
	bool direct_message(const std::string& text) const; // it starts with a bot (agent_view_direct.cpp)
	bool send_fanout(std::string& text, bool everyone, const std::string& context, const std::vector<ImageAttachment>& images,
		const std::vector<FileAttachment>& files);
	void send_all(); // the composer's message to every engine
	LaneFolders fan_folders_ = LaneFolders::Auto; // where they work, for the message being sent
	void wire_fanout();
	void fanout_entries(const std::function<void(const std::string&, std::function<void()>)>& add);
	// Send ▾'s "Lean: …" / "Terse: …" submenus, in `menu`
	void mode_entries(Rid menu);
	std::vector<std::function<void()>> mode_actions_;
	bool test_fanout(const std::string& what);
	void after_change(); // something new on screen: repaint, kept, the meters
	bool owns(const AgentSession* s) const;
	bool send_after_stop_ = false; // Send Now: delivered once the interrupted turn ends
	Timer queue_timer_;            // ... or after a restart when it does not end
	Rid queue_box_ = R_INVALID_ID, queue_label_ = R_INVALID_ID;
	void update_queue();
	bool flush_queue();
	// the header's ✕ and the transcript's scroll-to-bottom button
	Rid kill_button_ = R_INVALID_ID, bottom_button_ = R_INVALID_ID, bottom_count_ = R_INVALID_ID;
	size_t blocks_seen_ = 0; // the conversation's size when it stopped following
	void update_bottom_button();
	Rid control_menu_ = R_INVALID_ID;
	std::vector<std::function<void()>> control_actions_;
	std::unique_ptr<DiagnoseSheet> diagnose_sheet_;
	int spin_ = 0;
	// tasks asked to stop (their tool_use_id, else task id): "stopping…" until their end comes
	// (with the time asked: after 30 s without an end the ✕ comes back, the stop did not take)
	std::map<std::string, double> stopping_;
	Rid card_menu_ = R_INVALID_ID; // a pipeline card's ⋯ menu
	Rid task_menu_ = R_INVALID_ID; // a background task's line: Open / Stop / Copy id
	std::string task_menu_key_, task_menu_id_;
	std::string card_menu_key_;
	// the changes: badges in the header, the panel docked or in a drawer
	Rid badge_ai_ = R_INVALID_ID, badge_git_ = R_INVALID_ID, badge_dot_ = R_INVALID_ID;
	Rid side_ = R_INVALID_ID, split_ = R_INVALID_ID, drawer_ = R_INVALID_ID, side_pin_ = R_INVALID_ID;
	bool drawer_open_ = false;
	bool zen_hid_changes_ = false; // set_zen hid the docked changes: they come back with it
	size_t ai_badge_n_ = static_cast<size_t>(-1), git_badge_n_ = static_cast<size_t>(-1);
	Timer badge_flash_, inspector_flash_;
public:
	// the toolbar's inspector badge: this session's counts (when it is the one in front)
	void update_inspector(bool grew);
private:
	void remember_split();
	// the files as folder trees (session/changes_tree): AI CHANGES, GIT CHANGES; their menus' actions
	std::unique_ptr<ChangesTree> ai_tree_, git_tree_;
	std::vector<std::function<void()>> menu_actions_;
	void add_menu_item(Rid menu, const char* text, std::function<void()> action, bool enabled = true);
	void setup_trees();
	std::pair<std::string, std::string> ai_group_label(const std::string& root) const;
	// the inset groups the rows go into (one per place), R_INVALID_ID: straight in the list
	Rid ai_group_rows_ = R_INVALID_ID, git_group_rows_ = R_INVALID_ID, backdrop_ = R_INVALID_ID;
	Rid new_group(Rid parent);
	void add_group_row(Rid group, Rid fallback, Rid row);
	void apply_dock();
	void set_badge(Rid badge, const char* prefix, size_t n, size_t& last);
	bool tasks_open_ = false;
	size_t clip_count_ = 0;
	Rid plan_chat_ = R_INVALID_ID;
	void update_plan_bubble(double now);
	Rid changes_filter_ = R_INVALID_ID;
	Rid conflicts_banner_ = R_INVALID_ID;
	fs::path conflicts_root_;
	std::string filter_text_; // lower case
	bool matches_filter(std::string_view path) const;
	bool tasks_toggled_ = false; // the user opened / closed the list: no longer opened by itself
	bool tasks_auto_ = false;    // shown by itself while something runs: the running ones only
	uint32_t tasks_revision_ = UINT32_MAX;
	std::string summary_; // the last activity summary given to the sessions list
	struct TaskRow {
		std::string tool_use_id;
		Rid state = R_INVALID_ID;
	};
	std::vector<TaskRow> task_rows_;
	std::deque<Binding> task_bindings_;
	std::unique_ptr<SubagentViewer> viewer_;
};

} // namespace session
} // namespace ed
