// "Clone a Repository…": a sheet that makes a workspace straight from a git URL. The repository
// comes from a URL (typed, or offered from the clipboard) or from the user's GitHub / GitLab lists
// (gh / glab: recent ones first, searched, filtered by organization / group); it lands in "Clone
// into" (remembered, per host) under a folder named after it, on a branch (the default one, or one
// picked from git ls-remote / the forge), shallow and with submodules when asked. The clone runs as
// one process off the UI thread (git/clone), its progress in the sheet and in the Background
// panel's Other jobs (Stop there or Cancel here ends that process only); then the folder opens as
// the workspace, joins this one, and / or a new AI session starts in it. A destination on a remote
// (ssh://, wsl://, ctr://: the workspace's target) clones on that host.
//
// Reached from the palette (Git: Clone Repository…, Workspace: New from Git…), the start screen,
// "AI: New Session…" (its folder list's Clone…) and Open Remote Folder… (Clone… there).
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "git/clone.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;

class CloneSheet : public Module {
public:
	enum class After { Open, Add, None };
	struct Request {
		std::string title;         // the sheet's title ("" "Clone a Repository")
		std::string url;           // filled in ("" the clipboard's, when it is a git URL)
		std::filesystem::path parent; // "Clone into" ("" the remembered one; a remote URI clones there)
		After after = After::Open;
		bool ai = false;           // start a new AI session in it
		std::string engine;        // that session's engine ("" the default)
		// instead of After / AI: the folder handed back once cloned (AI: New Session's picker)
		std::function<void(const std::filesystem::path&)> on_cloned;
	};

	explicit CloneSheet(EditorApp& app);
	~CloneSheet() override;
	void init() override;
	void shutdown() override;
	void open();
	void open(Request request);
	// tests / screenshots: "github", "gitlab", "url:<text>", "pick:<n>", "start", "cancel", "dump"
	void test(const std::string& what);

private:
	enum class Source { Url, GitHub, GitLab };
	bool build();
	void set_source(Source source);
	void set_after(After after);
	void url_changed();
	void name_changed();
	void update_destination();
	void fetch_repos(bool search);
	void fill_repos();
	void pick(int index);
	void fetch_branches();
	void start();
	void cancel();
	void on_progress(const clone::Progress& p);
	void on_done(const clone::Job::Result& r);
	void show_error(const std::string& text);
	void set_running(bool running);
	void publish_job(const std::string& line, bool ended, bool failed, bool stopped);
	std::filesystem::path parent_path() const;
	std::filesystem::path destination() const;
	std::string target_key() const; // "" this computer, else "ssh://acme-dev"
	std::filesystem::path default_parent(const std::string& key) const;
	void load_prefs();
	void save_prefs() const;
	std::string text_of(Rid input) const;
	void set_input(Rid input, const std::string& text);

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID;
	Rid tab_url_ = R_INVALID_ID, tab_github_ = R_INVALID_ID, tab_gitlab_ = R_INVALID_ID, where_ = R_INVALID_ID;
	Rid url_page_ = R_INVALID_ID, url_ = R_INVALID_ID, url_hint_ = R_INVALID_ID;
	Rid list_page_ = R_INVALID_ID, search_ = R_INVALID_ID, owner_ = R_INVALID_ID, list_status_ = R_INVALID_ID;
	Rid parent_ = R_INVALID_ID, browse_ = R_INVALID_ID, name_ = R_INVALID_ID, branch_ = R_INVALID_ID, branches_ = R_INVALID_ID, dest_ = R_INVALID_ID;
	Rid shallow_ = R_INVALID_ID, submodules_ = R_INVALID_ID, ai_ = R_INVALID_ID;
	Rid after_open_ = R_INVALID_ID, after_add_ = R_INVALID_ID, after_none_ = R_INVALID_ID;
	Rid progress_box_ = R_INVALID_ID, phase_ = R_INVALID_ID, percent_ = R_INVALID_ID, bar_ = R_INVALID_ID, detail_ = R_INVALID_ID;
	Rid error_box_ = R_INVALID_ID, error_ = R_INVALID_ID, status_ = R_INVALID_ID, cancel_ = R_INVALID_ID, go_ = R_INVALID_ID;

	Request request_;
	Source source_ = Source::Url;
	After after_ = After::Open;
	clone::Url parsed_;
	bool name_edited_ = false, filling_ = false;
	// the lists: every repository read from the forge's hosts, the rows shown (indexes into repos_)
	std::vector<clone::Repo> repos_;
	std::vector<size_t> shown_;
	std::vector<std::string> owner_items_; // the owner combo's items ("" all)
	int picked_ = -1;                      // into repos_ (-1: the URL)
	bool has_gh_ = false, has_glab_ = false, looked_for_cli_ = false;
	int list_generation_ = 0, branch_generation_ = 0;
	std::string list_error_;
	bool listing_ = false;
	Timer search_timer_, branch_timer_;
	// the clone in progress (one at a time)
	std::shared_ptr<clone::Job> job_;
	std::string job_id_, job_name_;
	double job_since_ = 0.0;
	Request job_request_;
	After job_after_ = After::Open;
	bool job_ai_ = false;
	// remembered: "Clone into" per target, the switches
	std::vector<std::pair<std::string, std::string>> parents_;
	bool shallow_default_ = false, submodules_default_ = false;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
