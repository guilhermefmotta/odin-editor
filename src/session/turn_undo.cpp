#include "session/turn_undo.hpp"

#include "git/merge3.hpp"

#include <algorithm>
#include <format>

namespace ed::session {

namespace {

std::string name_of(const std::string& path) {
	const size_t slash = path.find_last_of("/\\");
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool changes(const Turn& t) {
	return std::any_of(t.files.begin(), t.files.end(), [](const TurnFile& f) { return f.before != f.after; });
}

} // namespace

Turn* TurnUndo::open_turn(const std::string& writer) {
	for (auto& [key, s] : sessions_) {
		for (auto t = s.undo.rbegin(); t != s.undo.rend(); ++t)
			if (t->open && t->writer == writer) return &*t;
	}
	return nullptr;
}

Turn& TurnUndo::turn_of(const std::string& session, const std::string& writer) {
	if (Turn* t = open_turn(writer)) return *t;
	Stacks& s = sessions_[session];
	Turn t;
	t.session = session;
	t.writer = writer;
	s.undo.push_back(std::move(t));
	if (s.undo.size() > kMaxTurns) s.undo.erase(s.undo.begin());
	return s.undo.back();
}

void TurnUndo::before_edit(const std::string& session, const std::string& writer, const std::string& path, FileText now) {
	if (path.empty() || (now && now->size() > kMaxFile)) return;
	Turn& t = turn_of(session, writer);
	if (std::any_of(t.files.begin(), t.files.end(), [&](const TurnFile& f) { return f.path == path; })) return;
	t.files.push_back({ path, now, now, false });
}

void TurnUndo::correct_before(const std::string& writer, const std::string& path, FileText before) {
	Turn* t = open_turn(writer);
	if (!t) return;
	for (TurnFile& f : t->files) {
		if (f.path != path || f.corrected) continue;
		f.before = std::move(before);
		f.corrected = true;
		return;
	}
}

void TurnUndo::after_edit(const std::string& writer, const std::string& path, FileText now) {
	Turn* t = open_turn(writer);
	if (!t) return;
	for (TurnFile& f : t->files) {
		if (f.path != path) continue;
		f.after = std::move(now);
		f.corrected = true; // a later result speaks of the turn's own text
		// something new was written: what was undone before it cannot come back
		if (f.after != f.before) sessions_[t->session].redo.clear();
		return;
	}
}

void TurnUndo::ran_command(const std::string& session, const std::string& writer) { turn_of(session, writer).commands = true; }

void TurnUndo::end_turn(const std::string& writer) {
	Turn* t = open_turn(writer);
	if (!t) return;
	t->open = false;
	if (changes(*t)) return;
	// nothing to undo in it
	std::vector<Turn>& list = sessions_[t->session].undo;
	std::erase_if(list, [t](const Turn& x) { return &x == t; });
}

void TurnUndo::end_session_turns(const std::string& session) {
	const auto it = sessions_.find(session);
	if (it == sessions_.end()) return;
	for (Turn& t : it->second.undo) t.open = false;
	std::erase_if(it->second.undo, [](const Turn& t) { return !changes(t); });
}

bool TurnUndo::can_undo(const std::string& session) const {
	const auto it = sessions_.find(session);
	return it != sessions_.end() && !it->second.undo.empty() && std::any_of(it->second.undo.begin(), it->second.undo.end(), changes);
}

bool TurnUndo::can_redo(const std::string& session) const {
	const auto it = sessions_.find(session);
	return it != sessions_.end() && !it->second.redo.empty();
}

void TurnUndo::push(const std::string& session, const std::string& path, FileText before, FileText after) {
	Stacks& s = sessions_[session];
	Turn t;
	t.session = session;
	t.open = false;
	t.files.push_back({ path, std::move(before), std::move(after), true });
	s.undo.push_back(std::move(t));
	if (s.undo.size() > kMaxTurns) s.undo.erase(s.undo.begin());
	s.redo.clear();
}

TurnUndo::Result TurnUndo::apply(const std::string& session, const Io& io, bool undo) {
	Result out;
	const auto it = sessions_.find(session);
	if (it == sessions_.end()) {
		out.error = undo ? "The agent has not changed a file to undo." : "Nothing to redo.";
		return out;
	}
	std::vector<Turn>& from = undo ? it->second.undo : it->second.redo;
	std::vector<Turn>& to = undo ? it->second.redo : it->second.undo;
	// (a turn still open that wrote nothing is not one to undo)
	auto turn = std::find_if(from.rbegin(), from.rend(), changes);
	if (turn == from.rend()) {
		out.error = undo ? "The agent has not changed a file to undo." : "Nothing to redo.";
		return out;
	}
	if (turn->open) {
		out.error = "The agent is still working: stop it first, then undo.";
		return out;
	}
	struct Write {
		std::string path;
		FileText was, now;
	};
	std::vector<Write> writes;
	std::string blocked;
	for (const TurnFile& f : turn->files) {
		if (f.before == f.after) continue;
		const FileText current = io.read(f.path);
		if (current == f.after) {
			writes.push_back({ f.path, current, f.before });
			continue;
		}
		// changed since: that change stays, the turn's goes, when they are apart
		bool merged = false;
		if (current && f.after && f.before) {
			merge3::Merge m;
			m.init(*f.after, *current, *f.before);
			m.apply_non_conflicting(true, merge3::Side::Ours);
			if (m.unresolved() == 0) {
				std::string text = m.result_text();
				if (m.crlf() && text.find("\r\n") == std::string::npos) {
					std::string crlf;
					for (char c : text) {
						if (c == '\n') crlf += '\r';
						crlf += c;
					}
					text = std::move(crlf);
				}
				writes.push_back({ f.path, current, std::move(text) });
				merged = true;
			}
		}
		if (!merged) blocked += (blocked.empty() ? "" : ", ") + name_of(f.path);
	}
	if (!blocked.empty()) {
		out.error = std::format("Nothing was {}: {} changed since, in the same lines.", undo ? "undone" : "redone", blocked);
		return out;
	}
	for (size_t i = 0; i < writes.size(); ++i) {
		if (io.write(writes[i].path, writes[i].now)) continue;
		// all or none: what was written goes back
		for (size_t k = 0; k < i; ++k) io.write(writes[k].path, writes[k].was);
		out.error = std::format("Nothing was {}: cannot write {}.", undo ? "undone" : "redone", name_of(writes[i].path));
		return out;
	}
	Turn other;
	other.session = turn->session;
	other.writer = turn->writer;
	other.commands = turn->commands;
	other.open = false;
	for (Write& w : writes) {
		out.files.push_back(w.path);
		other.files.push_back({ w.path, std::move(w.was), std::move(w.now), true });
	}
	out.commands = turn->commands;
	from.erase(std::next(turn).base());
	to.push_back(std::move(other));
	out.ok = true;
	return out;
}

} // namespace ed::session
