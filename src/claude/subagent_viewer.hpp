// A subagent's own conversation, read-only, in a modal over the editor: what
// an agent the session started (Agent / Task tool) is doing or did, from
// Claude Code's subagents/agent-<id>.jsonl next to the session's transcript.
// While the agent runs, the file is read again when it grows.
#pragma once

#include "claude/agent_protocol.hpp"
#include "core/raven.hpp"

#include <Raven.h>

#include <filesystem>
#include <memory>
#include <string>

namespace ed {

class EditorApp;
class ModalPanel;

namespace claude {

class ChatView;

// a subagent's transcript in <session>/subagents: agent-<id>.jsonl, else the one whose
// .meta.json names the Agent tool call; empty when none
fs::path find_transcript(const fs::path& dir, const std::string& agent_id, const std::string& tool_use_id);

class SubagentViewer {
public:
	explicit SubagentViewer(EditorApp& app);
	~SubagentViewer();
	SubagentViewer(const SubagentViewer&) = delete;
	SubagentViewer& operator=(const SubagentViewer&) = delete;

	struct Target {
		std::string title;    // its description
		std::string state;    // "running · Bash: npm test · 41s"
		fs::path dir;         // <session>/subagents
		std::string agent_id; // agent-<id>.jsonl; empty: found by tool_use_id in the .meta.json files
		std::string tool_use_id;
		bool live = false;    // still running: read again as it grows
	};
	void open(Target target);
	// the state line of the agent shown, while it runs
	void update_state(const std::string& tool_use_id, const std::string& state, bool live);
	bool visible() const;

private:
	bool build();
	void load();

	EditorApp& app_;
	std::unique_ptr<ModalPanel> panel_;
	std::unique_ptr<ChatView> chat_;
	Conversation conversation_;
	Target target_;
	Rid title_ = R_INVALID_ID, state_ = R_INVALID_ID, chat_box_ = R_INVALID_ID;
	Timer reload_;
	uintmax_t loaded_size_ = 0;
	int generation_ = 0;
	bool loading_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace claude
} // namespace ed
