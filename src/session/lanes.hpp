// A session on several engines at once (docs/plans/multi-engine-sessions.md, M1 / M2): the pure part.
//
// The session is the editor's: one conversation, kept by the editor. Each engine that runs it is a LANE:
// an engine session of its own (session/agent_session) with its own model, permission mode and resume id. One
// lane is the primary: its AgentSession's conversation is the one on screen. The others work in
// conversations of their own, mirrored block by block into the one on screen (LaneMirror); before each of
// its turns a lane is told what it has not seen (session_history: delta_handoff).
//
// The runtime is AgentView's (session/agent_view_lanes.cpp). Unit tested in tests/unit_session_history.cpp.
#pragma once

#include "session/agent_protocol.hpp"
#include "session/session_model.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace ed::session {

// ---- a lane's key ----
// "<session key>#<engine>": where a prompt of a lane not on screen is answered, and who writes a file when
// two lanes of one session work ("#" is in no session key).
std::string lane_key(const std::string& session, const std::string& engine);
// "<key>#<engine>" -> { key, engine }; a plain key -> { key, "" }
std::pair<std::string, std::string> split_lane_key(std::string_view key);
inline std::string session_of(std::string_view key) { return split_lane_key(key).first; }

// ---- the lanes of a session, as data ----
// One lane an engine, always one primary, never empty once loaded.
class LaneBook {
public:
	LaneBook() = default;
	explicit LaneBook(std::vector<LaneRecord> lanes);
	const std::vector<LaneRecord>& all() const { return lanes_; }
	LaneRecord* find(const std::string& engine);
	const LaneRecord* find(const std::string& engine) const;
	LaneRecord& primary();
	const LaneRecord& primary() const;
	size_t size() const { return lanes_.size(); }
	// a lane more (it has seen nothing: synced 0); false: the engine runs the session already
	bool add(const std::string& engine, const std::string& model = {}, const std::string& mode = {});
	// the engine goes: what it was (its session id is the caller's to retire); the last lane stays (nullopt).
	// The primary gone: the first of the others becomes it
	std::optional<LaneRecord> remove(const std::string& engine);
	// false: not a lane, or the primary already
	bool make_primary(const std::string& engine);

private:
	std::vector<LaneRecord> lanes_;
};

// ---- a lane's conversation on screen ----
// The blocks of a lane's own conversation copied into the one on screen as they come and change: never the
// user's messages (shown once, by the view) nor blocks copied there from other lanes. A prompt is copied as
// one of another session's (Block::forward_key): its answer goes to the lane.
class LaneMirror {
public:
	// what is in `lane` now is on screen already (the lane was the primary until now)
	void known(const Conversation& lane);
	// `asks`: the name a prompt of the lane shows ("Codex"). True when the screen changed
	bool sync(const Conversation& lane, Conversation& screen, const std::string& engine, const std::string& key, const std::string& asks);

private:
	std::unordered_map<uint64_t, uint32_t> seen_; // uid -> the revision copied
};

// ---- what a lane has seen ----
// where the blocks after the one of `uid` start (0: at the first); `gone`: the block is not there any more
size_t position_after(const std::vector<Block>& blocks, uint64_t uid, bool* gone = nullptr);
// `position` moved past what is no news to `lane`: what it said, the messages it got, what is never told
size_t skip_known(const std::vector<Block>& blocks, size_t position, const std::string& lane);
// the uid of the last block before `position` (0 none)
uint64_t uid_before(const std::vector<Block>& blocks, size_t position);
// What a new engine session is seeded with while other lanes may be at work: the blocks before the message
// being sent (`sending`: its uid; 0 the last one sent to `lane`), up to the first an engine in `working` still
// writes, and a stand-in for that message at their end (seed_blocks leaves the last one out).
// `next`: where the lane's first delta starts.
std::vector<Block> seed_range(const std::vector<Block>& blocks, const std::string& lane, uint64_t sending, const std::vector<std::string>& working, size_t& next);

// "claude, codex" / "all" / "*" -> engine ids among `lanes` (names not among them in `unknown`)
std::vector<std::string> pick_lanes(std::string_view text, const LaneBook& lanes, std::vector<std::string>* unknown = nullptr);

// ---- where the engines of one message work ----
// Two engines told to change the same code get a git worktree each (their changes are compared and applied by the
// user); a question or a plan is answered in the session's folder.
enum class LaneFolders { Auto, Same, Worktrees };
struct FolderFacts {
	size_t lanes = 0;       // the engines the message goes to
	bool git = false;       // its folder is in a git repository, on this machine
	bool plan = false;      // every one of them only plans (its permission mode)
	std::string setting;    // [agents] worktree: "ask", "always", "never"
};
// what Auto comes to
LaneFolders default_folders(const FolderFacts& facts, std::string_view text);
// the message asks for changes ("fix the login", "explain it and then rename it"), in English or Portuguese; a
// question, a plan, a review does not. A guess: the fan-out's own choice wins
bool told_to_edit(std::string_view text);

// a short mark of a text (the pinned notes a lane was told): "" for a blank one
std::string text_mark(std::string_view text);

} // namespace ed::session
