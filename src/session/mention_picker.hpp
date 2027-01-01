// "@" in the composer of an agent tab: what a message can refer to, filtered fuzzily as the user
// types ("@agvw" finds src/session/agent_view.cpp), shown above the composer:
//
//   Bots                the team's bots, first, when the "@" starts the message (only bot mentions
//                       before it): "@frontend fix x" goes straight to that bot (session/direct_route)
//   Attached            the message's attachments (pasted / dropped images, documents): "@name"
//   Browser tabs        the pages open in the editor's browser (a Claude artifact, a Stitch screen):
//                       chosen, the page's design (tokens, structure, HTML, picture) goes with the
//                       message as a chip (browser/design.hpp), "@name " written
//   Files               the workspace's files and folders: below the session's folder as paths
//                       relative to it (what Claude Code reads), the workspace's other folders as
//                       absolute paths
//   Recent attachments  files attached before (Downloads, Desktop...)
//   Browse…             any file on this computer (the native file dialog)
//
// Up / Down move, Enter or Tab chooses, Esc closes; a click chooses too. A source file of the
// session's folders writes "@path " in place of what was typed; a document (pdf, Office, csv) or a
// file the session does not reach becomes an attachment (`attach`: a chip, its "@name " written).
//
// Raven's own proposals list keeps only words that start with what was typed and stops at '/', so
// this one is the editor's (a TreeView: the files' kind words, the groups' headers).
#pragma once

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
namespace fs = std::filesystem;

class MentionPicker {
public:
	// list: a TreeView; box: what is shown / hidden around it; cwd: the session's folder
	MentionPicker(EditorApp& app, Rid composer, Rid box, Rid list, fs::path cwd);
	MentionPicker(const MentionPicker&) = delete;
	MentionPicker& operator=(const MentionPicker&) = delete;

	// the message's attachments: their "@name" tokens (images and documents)
	std::function<std::vector<std::string>()> attached;
	// a file chosen to go with the message: its token ("" when it cannot: nothing written)
	std::function<std::string(const fs::path& path)> attach;
	// files attached before (absolute), most recent first
	std::function<std::vector<std::string>()> recent;
	// the native file dialog (several files); empty when cancelled
	std::function<std::vector<fs::path>()> browse;
	// the folders the session reaches besides `cwd` (a file outside them is attached, not mentioned)
	std::function<std::vector<std::string>()> reach;
	// the bots a message can go to straight (their avatar, role; whether this chat has a session of
	// theirs that "@id" continues)
	struct Bot {
		std::string id, name, role, mascot, color;
		bool continues = false;
	};
	std::function<std::vector<Bot>()> bots;
	// the engines of the session a message can go to ("@codex", session/fanout)
	struct Engine {
		std::string id, name, note;
	};
	std::function<std::vector<Engine>()> engines;
	// the browser's open tabs; one chosen: its design goes with the message (`token`: the name
	// written after '@')
	struct Page {
		uint64_t id = 0;
		std::string title, url;
	};
	std::function<std::vector<Page>()> pages;
	std::function<void(const Page& page, const std::string& token)> pick_page;

	// the composer's text changed: open, filter or close
	void update();
	// keys while open (Up, Down, PgUp, PgDn, Enter, Tab, Esc); R_TRUE when taken
	bool handle_key(const REvent& event);
	bool visible() const { return visible_; }
	void hide();
	// reads a folder's files on a worker into extra_files_[key] (relative: paths relative to it)
	void scan(const fs::path& root, const std::string& key, bool relative);
	// the repositories / worktrees the session works in outside the workspace: offered
	// too (absolute paths), whether or not they are in the workspace's search
	void set_extra_roots(std::vector<fs::path> roots);
	// the rows shown, one per line ("H Attached", "A @x.csv", "W stitch-home", "P src/a.go", "R /abs", "B Browse…"): tests
	std::string dump() const;
	// the row at `index` of the shown ones chosen (tests: "mention:<query>" then pick)
	void choose(int index) { accept(index); }

private:
	struct Token {
		int line = 0, from = 0, to = 0; // from: the '@'; to: the caret (bytes)
		std::string query;
	};
	enum class RowKind { Header, Bot, Engine, Attached, Page, Path, Recent, Browse };
	struct Row {
		RowKind kind = RowKind::Path;
		std::string text; // a token name, a path (relative to cwd_ or absolute; '/' at the end of folders), a bot's id
	};
	std::vector<Engine> shown_engines_;
	std::vector<Bot> shown_bots_; // the bots of the rows shown (their faces, roles)
	std::vector<std::pair<std::string, Page>> shown_pages_; // the tabs of the rows shown, by token
	bool token_at_caret(Token& token) const;
	void fill(const std::string& query);
	void show_rows(std::vector<Row> rows);
	void accept(int index);
	int selected_index() const;
	void select(int index);
	// the next row that can be chosen from `from` in `step` direction (-1 none)
	int choosable(int from, int step) const;
	void write_token(const std::string& token, bool keep_open);
	fs::path absolute_of(const std::string& path) const;
	static void on_activated(Rid tree, Rid item, void* user_data);

	EditorApp& app_;
	Rid composer_, box_, list_;
	fs::path cwd_;
	bool visible_ = false;
	Token token_;
	std::vector<Row> rows_;
	std::vector<Rid> items_; // the tree's items, as rows_
	int generation_ = 0;
	std::vector<fs::path> extra_roots_;
	// the workspace's paths relative to the session's folder (and its other folders' absolute ones),
	// for the index they were made from
	std::shared_ptr<const std::vector<std::string>> ws_paths_;
	const void* ws_paths_data_ = nullptr;
	size_t ws_paths_count_ = 0;
	std::string ws_paths_prefix_;
	std::string ws_paths_scope_; // the search scope the list was built with (workspace/search_scope)
	// their files ('/' paths, folders end with '/'), scanned once per root on a worker
	std::map<std::string, std::shared_ptr<const std::vector<std::string>>> extra_files_;
	std::set<std::string> scanning_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
