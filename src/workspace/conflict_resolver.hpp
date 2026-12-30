// Two bots changed the same file at the same time: Odin resolves it by itself, the user only does the
// final review ([agents] conflicts = auto, the default; "ask" keeps Compare Writers for the user).
//
//  - A conflict B3c detects (workspace/workspace_changes: a write inside another session's open turn)
//    waits until neither writer still edits the file (their claims gone, at most 2 min), then:
//      the 3-way merge (workspace/conflict_auto: base / A's write / the file now): no part truly in
//      conflict -> written at once (re-checked first: the file must still be what the merge read, else
//      merged again), both writers kept in the ledger, the entry recorded as an auto-merge and unreviewed;
//      parts in conflict -> a resolver bot: the workspace's Maestro session when it runs idle, else a
//      background session of [agents] conflict_bot (default maestro; its own engine: Claude Code, Codex,
//      any ACP agent) told both intents and the conflicting parts; its result is verified (no markers,
//      both sides' other changes there) and recorded the same way; a failure or [agents] conflict_timeout
//      is retried before it is the user's: once more by the same bot told why it was not accepted, then by
//      a different one ([agents] conflict_fallback_bot, else the same bot on another installed engine);
//      only then the file is put back and the "needs you: conflict" item left, Compare Writers prefilled
//      with the best attempt (the Activity item says every attempt and why it was not accepted).
//    Another bot writing the file while a resolver merges it: merged again from the file as it is then
//    (at most 3 times), not the user's.
//  - A worktree's Apply that git refused (flow/flow_worktree): each file merged the same way (base: the
//    worktree's start, A: the worktree's file and the run's task, B: the folder's and whoever changed it);
//    a file truly in conflict goes to a resolver bot as a live one does (both intents, the diffs, verified,
//    retried), merged in a copy under <config>/worktrees/<run>.merge, never in the folder; every file of the
//    run is written together once all merged (re-checked against the folder first), else none, the
//    worktree and its ref kept.
//  - After a restart the merges not reviewed yet are read back from the ledgers (their Activity items).
//  - Shown, never in the way: the Activity item says "Resolving conflict in a.c with Maestro…" while it
//    works, then "Merged changes from Fixo and Revi in a.c (auto)" (a toast too); the review credits
//    both writers and offers "See How It Was Merged…" (Compare Writers read only) and "Undo Merge".
//  - Workspaces sharing a folder stay apart: another workspace's ledger is read (its writer's snapshot),
//    only this workspace's is written.
//
// EDITOR_RUN "autoconflict:dump" (every job, on stderr), "autoconflict:undo:<path>".
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace ed {

class EditorApp;

class ConflictResolver {
public:
	explicit ConflictResolver(EditorApp& app);
	~ConflictResolver();
	ConflictResolver(const ConflictResolver&) = delete;
	ConflictResolver& operator=(const ConflictResolver&) = delete;
	static ConflictResolver& of(EditorApp& app);

	// listens to the ledgers and the sessions (once, at startup)
	void init();
	bool automatic() const; // [agents] conflicts = auto

	// what Odin does about a conflict now ("" state: nothing, the user's then)
	struct Status {
		std::string state; // "waiting" (a writer still edits it), "resolving" (a bot merges it)
		std::string text;  // "Resolving conflict in a.c with Maestro…"
		std::string bot;   // the resolver bot's id ("" none yet)
		std::string attempts; // the attempts not accepted so far, in one line ("" none)
	};
	// the attempts of a conflict Odin gave up on (the user's now), in one line ("" none)
	std::string history(const std::string& workspace, const std::string& path) const;
	std::optional<Status> status(const std::string& workspace, const std::string& path) const;
	// what it merged lately (this window): the Activity's done items until opened or read
	struct Done {
		std::string workspace, path, text, bot;
		int64_t at = 0; // seconds since the epoch
	};
	const std::vector<Done>& recent() const { return recent_; }
	void dismiss(const std::string& workspace, const std::string& path);
	// a resolver's failed attempt at `path` (Compare Writers starts from it), nullopt none
	std::optional<std::string> attempt(const std::string& workspace, const std::string& path) const;
	// the merge put back: the file as it was before it (only when it is still the merge's result)
	bool undo(const std::string& workspace, const std::string& path);
	void on_changed(std::function<void()> listener) { listeners_.push_back(std::move(listener)); }

	// A worktree's patch git refused to apply on `repo`: every file 3-way merged (base: `base` in the
	// worktree, A: the worktree's file, B: the folder's), the files truly in conflict by a resolver bot;
	// every one merged: all written (recorded in `workspace`'s ledger as merges), `done(true, note)`; else
	// nothing written, `done(false, why)`. `progress`: what it does meanwhile (a resolver at work)
	struct Written {
		std::string rel, before, result; // a merged file: the folder's text until now, what was written
	};
	struct WorktreeApply {
		std::string name, repo, worktree, base; // the run, the folder's repository, its worktree, its start commit
		std::vector<std::string> files;         // relative to `repo`
		std::string workspace, session, bot;    // the caller's workspace, the run's session and bot
		std::function<void(const std::vector<Written>&)> wrote; // the files were written, just now (before `done`)
	};
	void worktree_refused(const WorktreeApply& run, std::function<void(bool applied, const std::string& note)> done,
		std::function<void(const std::string&)> progress = {});
	// the worktree files being merged or Odin could not merge (the Activity's items)
	struct WorktreeItem {
		std::string name, workspace, rel, path; // the run, its workspace, the file (relative, the folder's)
		std::string state;   // "waiting", "resolving", "failed" (the user's)
		std::string text, bot, session; // what is said, the resolver bot and its session
		std::string attempt; // failed: the best attempt's copy ("" none)
		int64_t since = 0;   // epoch seconds
	};
	std::vector<WorktreeItem> worktree_items() const;
	void dismiss_worktree(const std::string& name, const std::string& rel);

	void test(const std::string& what);

private:
	struct Impl;
	std::unique_ptr<Impl> impl_;
	std::vector<Done> recent_;
	std::vector<std::function<void()>> listeners_;
	friend struct Impl;
};

} // namespace ed
