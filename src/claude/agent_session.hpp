// One AI session as the UI sees it: its conversation, its state, its model and permission
// mode. The engine behind it (engine::EngineSession: Claude Code today) runs the process and
// hands it neutral events (engine/engine.hpp).
#pragma once

#include "claude/agent_protocol.hpp"
#include "claude/usage_limit.hpp"
#include "core/process.hpp"
#include "engine/engine.hpp"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed::claude {

struct ModelChoice {
	std::string value, label, resolved; // "opus", "Opus 5.5", "claude-opus-5-5"
};

class AgentSession {
public:
	enum class State { Idle, Starting, Working, Waiting, Exited };

	// `engine`: the engine id ("" the default one)
	AgentSession(std::string key, fs::path cwd, std::string engine = {});
	~AgentSession();
	AgentSession(const AgentSession&) = delete;
	AgentSession& operator=(const AgentSession&) = delete;

	const std::string& key() const { return key_; }
	const fs::path& cwd() const { return cwd_; }
	Conversation& conversation() { return conversation_; }
	const Conversation& conversation() const { return conversation_; }
	State state() const { return state_; }
	bool running() const { return backend_ && backend_->running(); }
	const std::string& engine_id() const { return engine_id_; }
	// Claude Code's session id (from init), or the one given to resume
	std::string session_id() const;
	void set_resume_id(std::string id) { resume_id_ = std::move(id); }
	// NAME=value entries added to Claude's environment (the editor's MCP endpoint, this session's key)
	void set_extra_env(std::vector<std::string> env) { extra_env_ = std::move(env); }

	const std::string& model() const { return model_; }
	const std::string& permission_mode() const { return mode_; }
	const std::vector<ModelChoice>& models() const { return models_; }
	void set_model(std::string model);
	void set_permission_mode(std::string mode);
	// the team it can delegate to (a --agents file) and the teammate it runs as ("": plain Claude)
	void set_team(std::string agents_file, std::string agent) {
		agents_file_ = std::move(agents_file);
		agent_ = std::move(agent);
	}
	const std::string& agent() const { return agent_; }

	// starts the process (resuming the session when it has an id); true when it runs
	bool start();
	// starts the process when needed (resuming the session), then sends the turn
	bool send(const std::string& text);
	// with images (dropped or pasted in the composer): sent as image blocks
	bool send(const std::string& text, const std::vector<ImageAttachment>& images);
	void interrupt();
	// one background task (its Claude Code task id): the stop_task control request
	bool can_stop_task() const;
	void stop_task(const std::string& task_id);
	void stop();
	// its name, kept by the engine too (Claude Code: rename_session) when it runs and keeps names
	bool rename(const std::string& title);
	// a title asked of the engine (the answer: on_title); false when it cannot (not running, no such thing)
	bool generate_title(const std::string& description, bool persist);
	// approvals waiting for the user: the main agent's, a subagent's, a background agent's
	size_t pending_approvals() const { return conversation_.pending_approvals(); }
	// the answer to an approval block (can_use_tool, elicitation)
	void answer(size_t block, Block::Answer answer);
	// the answers to Claude's AskUserQuestion block ({question, answer}); skipping it is
	// answer(block, Denied), which tells Claude the user skipped the question
	void answer_questions(size_t block, const std::vector<std::pair<std::string, std::string>>& answers);
	// the wall-clock time (core/power::wall_now) of the last word from the process, or of the last
	// message sent: how long a working session has been silent (stall detection)
	double last_event() const { return last_event_; }
	// the stderr of the process (its last few KB), for errors
	const std::string& errors() const { return errors_; }
	// the user stopped it (interrupt / stop) since the last message sent: never resumed by itself
	bool stopped_by_user() const { return stopped_by_user_; }
	// what was in progress, for a resume: the background tasks still running (their words), the
	// user's last message
	std::vector<std::string> running_tasks() const;
	std::string last_request() const;

	// The editor's approval rules (claude/approvals): asked when a prompt arrives, before it is
	// shown; an answer answers it at once (`why` written on its card). Set once by the app.
	struct AutoAnswer {
		Block::Answer answer = Block::Answer::Allowed;
		std::string why; // "rule Bash(go test:*)"
	};
	using Approver = std::function<std::optional<AutoAnswer>(const AgentSession& session, const Block& block)>;
	static void set_approver(Approver approver);

	// UI thread: blocks changed (repaint), the state changed, a turn ended,
	// a tool wrote files, an approval is waiting
	std::function<void()> on_changed;
	std::function<void()> on_state;
	std::function<void()> on_turn_finished;
	std::function<void()> on_files_touched;
	std::function<void()> on_approval;
	// a turn ended because a usage / rate limit was hit (claude/usage_limit), after on_turn_finished
	std::function<void(const UsageLimit& limit)> on_usage_limit;
	// the engine named the session: `source` "custom" (a user's name), "ai" (its own, kept), "generated"
	std::function<void(const std::string& title, const std::string& source)> on_title;

private:
	void on_events(std::vector<engine::Event> events);
	void handle(const engine::Event& event);
	void set_state(State state);
	engine::StartParams params() const;

	std::string key_, engine_id_;
	std::vector<std::string> extra_env_;
	fs::path cwd_;
	std::string resume_id_, model_, mode_, agents_file_, agent_;
	std::vector<ModelChoice> models_;
	std::unique_ptr<engine::EngineSession> backend_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	Conversation conversation_;
	State state_ = State::Idle;
	std::string errors_;
	double last_event_ = 0.0;
	bool in_turn_ = false; // a message was sent and its result has not come
	bool stopped_by_user_ = false;
	LimitWatch limits_;
	std::optional<UsageLimit> limit_hit_; // seen in this batch of events
};

} // namespace ed::claude
