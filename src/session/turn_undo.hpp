// UNDO OF A WHOLE TURN: what an engine's turn wrote, as one transaction. Every edit a session's
// engine makes goes by as an event, whatever the engine; the file's content before the turn's first
// edit and after its last one are kept, and "Undo Agent's Turn" (Cmd+Z in the chat) puts every file
// back at once, or none. A file changed since by someone else keeps that change: the turn's part is
// taken out of it (git/merge3), and when both touch the same lines nothing is undone.
//
// What a shell command wrote is not in it (no engine says which files those are): Turn::commands.
// In memory only: the last turns of this run of the editor.
#pragma once

#include <functional>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace ed::session {

using FileText = std::optional<std::string>; // nullopt: the file does not exist

struct TurnFile {
	std::string path;
	FileText before, after;
	bool corrected = false; // `before` is the engine's own word (its first result on the file)
};

struct Turn {
	std::string session, writer; // the session; the engine of it that wrote
	std::vector<TurnFile> files;
	bool commands = false; // it ran shell commands too
	bool open = true;      // still being written
};

class TurnUndo {
public:
	// how files are read and written (tests: a map); write(path, nullopt) removes the file
	struct Io {
		std::function<FileText(const std::string& path)> read;
		std::function<bool(const std::string& path, const FileText& text)> write;
	};
	struct Result {
		bool ok = false;
		std::string error;              // why nothing was changed
		std::vector<std::string> files; // the files changed
		bool commands = false;
	};
	static constexpr size_t kMaxTurns = 20;              // per session
	static constexpr size_t kMaxFile = 4 * 1024 * 1024;  // a bigger file is not kept

	// an edit is about to be made: `now` the file as it is
	void before_edit(const std::string& session, const std::string& writer, const std::string& path, FileText now);
	// the engine's word on what the file was before its edit
	void correct_before(const std::string& writer, const std::string& path, FileText before);
	// the edit was made: `now` the file as it is
	void after_edit(const std::string& writer, const std::string& path, FileText now);
	void ran_command(const std::string& session, const std::string& writer);
	void end_turn(const std::string& writer);
	void end_session_turns(const std::string& session); // nothing of it is at work any more

	bool can_undo(const std::string& session) const;
	bool can_redo(const std::string& session) const;
	Result undo(const std::string& session, const Io& io) { return apply(session, io, true); }
	Result redo(const std::string& session, const Io& io) { return apply(session, io, false); }

	// a change made by hand on the agent's work (a hunk rejected in the diff): undone the same way
	void push(const std::string& session, const std::string& path, FileText before, FileText after);

private:
	struct Stacks {
		std::vector<Turn> undo, redo;
	};
	Turn* open_turn(const std::string& writer);
	Turn& turn_of(const std::string& session, const std::string& writer);
	Result apply(const std::string& session, const Io& io, bool undo);
	std::map<std::string, Stacks> sessions_;
};

// every session's (the listener that fills it: agent_view_undo.cpp)
TurnUndo& turn_undo();
void watch_turn_undo();

} // namespace ed::session
