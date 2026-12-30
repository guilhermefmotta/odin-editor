// The editor keeps every session's conversation itself, whatever the engine (the engines come and go:
// a transcript of theirs may be missing, moved, or another engine's). One append-only file per session,
// by the editor's key:
//
//   <config>/session-history/<key>.jsonl
//   {"k":"user","t":"Fix the parser","w":1765960000}
//   {"k":"tool","n":"Edit","a":"src/parse.cpp","l":"Edit parse.cpp","r":"(head of the result)","s":"done"}
//   {"k":"text","t":"Done: the parser ..."}
//
// A session on several engines (session/lanes) adds, only when known: "o" who said it ("user", "editor", an
// engine's id), "om" its model, "to" the engines a message went to, "fo" the fan-out it belongs to.
//
// Written as the conversation settles (a turn's end, a stop), read when the session opens (never at
// startup): what its chat shows. An engine's transcript is read only for a session that has no such
// file yet (one from before, one of an engine's history), and then copied here.
//
// Continuing a reopened session: the engine resumes it when it can (Claude Code --resume, an ACP agent's
// session/load); when it cannot (no transcript of it, no load, another engine now) a new session of the
// engine gets the conversation kept here first (seed_handoff), once.
//
// Pure but for the file helpers (unit tested in tests/unit_session_history.cpp).
#pragma once

#include "session/agent_protocol.hpp"
#include "session/handoff.hpp"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::session {

namespace fs = std::filesystem;

// what is kept of a conversation: the user's messages, the answers, the steps (tool and argument, the
// head of the result), the turns' results and errors, the skills; not thinking, prompts or notices
bool history_kept(const Block& b);
// a block as one line (no newline at its end); a tool's result cut to `result_max` bytes
std::string history_line(const Block& b, size_t result_max = 1500);
// a line read back (nullopt: not one)
std::optional<Block> parse_history_line(std::string_view line);
// a whole file's text read back, in order (bad lines skipped)
std::vector<Block> parse_history(std::string_view text);

// The blocks [from, end) worth writing now: kept ones up to the first that still runs (a turn at work:
// the rest waits for the next write). `next`: where the next write starts.
std::string history_chunk(const std::vector<Block>& blocks, size_t from, size_t& next);

// <config>/session-history/<key>.jsonl (the key made safe for a file name)
fs::path history_file(const fs::path& config_dir, const std::string& key);
// appended (created with its folder when missing); false: cannot write
bool append_history(const fs::path& file, std::string_view text);
// the whole file again (a conversation replaced: Edit Context, a transcript imported)
bool write_history(const fs::path& file, const std::vector<Block>& blocks);

// ---- turns continued OUTSIDE Odin (`claude --resume`, Open in Terminal, codex in a terminal) ----
// The editor's copy stays the source of truth; the engine's own history only fills what is missing.
// When a session opens, the engine's history is read again only when it changed since the last look
// (SyncMark: its path, size and time, kept beside the copy as <key>.sync.json); its turns after the
// last of the copy's own are appended to the copy. Any number of opens: never twice.

// an engine's history file as the blocks the copy keeps: Claude Code's transcript (and the editor's
// ACP transcripts: the same shape), format ""; Codex's own rollout, format "codex-rollout"
std::vector<Block> engine_blocks(std::string_view text, const std::string& format, const std::string& session_id, const std::string& cwd);

// The engine's turns the copy does not have: those after the copy's last user message as the engine has
// it (its text, or the end of the engine's text: what Odin put before it there, a handoff, instructions,
// is not the user's). Several matches (the same "continue" twice): the one whose earlier messages agree
// most, the first of them. No match (another engine's history, a copy of a conversation the engine never
// had): none.
std::vector<Block> outside_turns(const std::vector<Block>& kept, const std::vector<Block>& engine);

// The live transcript the editor writes for an ACP agent with no history of its own (Kiro, Gemini...:
// AcpHistory) has every settled step of every turn, written as it came. The copy is appended as blocks
// settle too, but a crash (or a kill) can still leave it short of the end of its last turn: that end
// (the steps of the copy's last turn past the ones it has) and the turns after it. The copy's last turn
// must agree with the engine's on the steps it has (their kinds), else only the turns after it.
std::vector<Block> unsaved_tail(const std::vector<Block>& kept, const std::vector<Block>& engine);

struct SyncMark {
	std::string path;     // the engine's file looked at ('/' separators)
	uintmax_t size = 0;
	int64_t mtime = 0;    // its last write (the file clock's ticks: compared, never converted)
	bool operator==(const SyncMark&) const = default;
};
// <key>.sync.json beside the copy
fs::path sync_file(const fs::path& history);
std::optional<SyncMark> read_sync(const fs::path& history);
bool write_sync(const fs::path& history, const SyncMark& mark);
// the engine's file now (nullopt: no such file)
std::optional<SyncMark> sync_mark_of(const fs::path& engine_file);

// What a session's copy becomes when it opens, given the engine's file (`engine_file` empty, or not
// there: the copy unchanged). The new turns are appended to the copy (its file) and returned with the
// copy's blocks; the mark is written. `imported`: how many blocks came from the engine.
struct EngineSource {
	fs::path file;
	std::string format;   // "" Claude Code's transcript shape, "codex-rollout"
	std::string session_id, cwd;
	fs::path search_root; // `file` not known: found by the session's id under it (Codex's ~/.codex/sessions)
	bool live = false;    // `file` is the editor's live ACP transcript (unsaved_tail, not outside_turns)
	std::string engine;   // whose it is: the origin of what is taken from it ("" left unknown)
};
std::vector<Block> sync_history(const fs::path& history, const std::vector<Block>& kept, const EngineSource& source, size_t& imported);

// The first message of a new engine session that continues a reopened one (its engine could not resume
// it, or it runs on another engine now): the conversation so far, wrapped as a handoff. The blocks
// are the chat's; a user message at their end is the one being sent (left out: it follows the handoff).
// "" when there is nothing before it (a new session). `transcript_file`: the whole conversation written
// there by the caller (referenced when it is too long to go inline in `inline_max`).
std::string seed_handoff(const std::vector<Block>& blocks, const HandoffInfo& info, const std::string& transcript_file,
	size_t inline_max = 60000);
// ---- a session on several engines (session/lanes) ----
// What a lane has not seen since its last turn: `blocks` from `from` on, without what `lane` said itself and
// the messages it got. The user's other messages, the other engines' answers labelled with their engine and
// model, the files they changed (path, short stat), the pinned notes when they changed. An answer still being
// written is left for the next time (`next` stops there). It comes from the editor, in its own tag, never in
// the user's name. "" when there is nothing new.
struct DeltaOptions {
	std::function<std::string(const std::string& engine)> name; // "codex" -> "Codex" (none: the id)
	std::vector<std::string> working;                           // the engines in a turn now
	std::vector<uint64_t> later;                                // messages of its own that wait their turn: it hears up to the first
	std::optional<std::string> notes;                           // the pinned notes, when changed since ("" removed)
	std::string history_file;                                   // where the whole conversation is ("" not said)
	size_t reply_max = 20000;                                   // one answer's share, bytes
	size_t total_max = 120000;                                  // past it only the latest part goes (the file has the rest)
};
struct Delta {
	std::string text; // to put before the lane's next message ("" nothing)
	size_t next = 0;  // the block the next delta starts at
};
Delta delta_handoff(const std::vector<Block>& blocks, size_t from, const std::string& lane, const DeltaOptions& options = {});
// where in `blocks` the copy's `kept` first blocks end (history_kept ones counted; negative: the end), and back
size_t kept_position(const std::vector<Block>& blocks, int64_t kept);
int64_t kept_count(const std::vector<Block>& blocks, size_t position);
// the blocks seed_handoff hands over (the trailing user message out; none: empty)
std::vector<Block> seed_blocks(const std::vector<Block>& blocks);

// ---- what is kept on disk ----
// A session's own files (its copy, its sync mark, its pinned notes) go with its record. At start, on a
// worker, what is left over is pruned:
//  - session-history: a copy (or a sync mark) of an Odin session ("<seconds>-<n>" keys: sessions.tsv
//    always keeps their records) whose record is gone, not written in the last `min_age_s`. An engine's
//    session ("h-<id>") keeps its copy without a record (the editor's copy is its source of truth);
//  - handoffs/*.md ("<ms>-<first 12 of the key>[-fresh|-edited].md"): older than `max_age_s`, or past the
//    newest `keep`, but never a live record's newest one (its engine may read it again).

// the record key a history file name stands for (its safe form, "" not a history file): "<k>.jsonl", "<k>.sync.json"
std::string history_stem(std::string_view file_name);
struct DiskFile {
	std::string name;    // the file's name in its folder
	int64_t mtime_s = 0; // its last write, seconds since the epoch
};
// the history files to delete; `live`: the safe form (as history_file names it) of every record's key
std::vector<std::string> orphan_histories(const std::vector<DiskFile>& files, const std::vector<std::string>& live, int64_t now_s,
	int64_t min_age_s = 24 * 3600);
// "<k>" of a handoff's name ("" not one)
std::string handoff_owner(std::string_view file_name);
// the handoff files to delete; `live`: every record's key
std::vector<std::string> handoffs_to_prune(std::vector<DiskFile> files, const std::vector<std::string>& live, int64_t now_s, size_t keep = 200,
	int64_t max_age_s = 30 * 24 * 3600);
// a key as history_file names its file ("a/b" -> "a_b")
std::string safe_key(const std::string& key);

} // namespace ed::session
