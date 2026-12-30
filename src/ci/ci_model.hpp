// Pipelines and merge requests of GitLab (glab) and GitHub (gh), the pure part (no widgets, no
// processes): which forge a remote is on, the pipeline tree (parent-child and multi-project
// downstream pipelines nested under their bridge jobs; GitHub's reusable-workflow jobs "a / b"
// nested by name), statuses aggregated upward, job logs cleaned, the commands of a session's
// Bash that start a pipeline, merge requests with their threads, and the Markdown handed to
// an agent. ci/ci_center.hpp runs the CLIs and shows it.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::ci {

enum class Forge : uint8_t { None, GitLab, GitHub };
const char* forge_cli(Forge forge); // "glab", "gh", ""

struct Remote {
	Forge forge = Forge::None;
	std::string host; // "gitlab.acme.io"
	std::string path; // "group/sub/repo" (GitHub: "owner/repo")
	std::string url;  // as git has it
	std::string web() const { return host.empty() ? std::string() : "https://" + host + "/" + path; }
	// GitLab's project id in an endpoint: the path URL-encoded ("group%2Fsub%2Frepo")
	std::string encoded() const;
};
// git@host:group/repo.git, ssh://git@host:2222/group/repo, https://user@host/group/repo.git.
// The forge: a host of glab's / gh's configuration, else one with "gitlab" / "github" in its name.
Remote parse_remote(std::string_view url, const std::vector<std::string>& gitlab_hosts = {}, const std::vector<std::string>& github_hosts = {});
// the host names of glab's config.yml / gh's hosts.yml ("hosts:" then indented "name:" keys)
std::vector<std::string> config_hosts(std::string_view yaml);

enum class Status : uint8_t { Unknown, Created, Pending, Waiting, Running, Manual, Scheduled, Success, Failed, Canceled, Skipped };
// GitLab's status, or GitHub's status + conclusion
Status status_of(std::string_view status, std::string_view conclusion = {});
// nothing more will happen on its own (a pipeline waiting on a manual job is done too)
bool terminal(Status s);
bool active(Status s); // created, pending, waiting, running
const char* glyph(Status s); // ✓ ✕ ◐ ⏸ ○ ⊘ »
const char* word(Status s);  // "passed", "failed", "running"...

struct Node {
	enum class Kind : uint8_t { Pipeline, Stage, Job, Bridge, Step };
	Kind kind = Kind::Job;
	std::string name;
	Status status = Status::Unknown;
	bool allow_failure = false;
	long long id = 0, project = 0;          // pipeline / job / run id; GitLab's project id
	long long down_id = 0, down_project = 0; // a bridge's downstream pipeline
	std::string url, ref, sha, source, title, user, failure_reason, stage;
	std::string created_at, started_at, finished_at;
	double duration = 0.0; // seconds (0 unknown); a running one: since it started
	std::string path;      // a name path kept across pipelines ("build/trigger-api/test"): what is folded
	std::string user_name; // the one who triggered it, as shown ("Jane Doe"); `user`: the login
	bool warnings = false; // passed with allowed failures
	bool latest = false;   // the newest pipeline of its ref (in the list)
	std::vector<Node> children;
};
Status aggregate(const std::vector<Node>& children);
// the node and its own (depth first)
void walk(const Node& node, const std::function<void(const Node&, int depth)>& visit, int depth = 0);
const Node* find_job(const Node& root, long long id);
// the node of a path ("test/unit", "deploy/trigger-api/test/unit"); nullptr when none
const Node* walk_find(const Node& root, const std::string& path);
// the jobs that failed (allow_failure ones left out), in order
std::vector<const Node*> failed_jobs(const Node& root);
// what is open unless the user folded it: what failed or still runs
bool default_open(const Node& node);
size_t count_jobs(const Node& root);

// ---- GitLab (glab api) ----
// projects/:id/pipelines (an array) or one pipeline (an object)
Node gl_pipeline(const Json& pipeline, long long project = 0);
std::vector<Node> gl_pipelines(const Json& list, long long project = 0);
// GitLab's pipelines list as GitLab shows it (one call, GraphQL): status, commit title, who
// triggered it, its stages with their statuses, duration; `after`: the page's cursor ("" the
// first); scope "" / "finished" / "branches"; `ref` "" every branch
// `downstream`: each pipeline's downstream pipelines too (children of kind Pipeline after the
// stages: GitLab's mini graph "→ ○ ○"); false for a GitLab that does not know the field
std::string gl_pipelines_query(std::string_view project_path, int first, std::string_view after, std::string_view scope, std::string_view ref, bool downstream = true);
struct PipelinePage {
	std::vector<Node> items; // Pipeline nodes, their stages as children (no jobs)
	std::string cursor;      // the next page's
	bool more = false;
	std::string error;       // GraphQL's errors
};
// `web`: "https://host" (a pipeline's path made a link)
PipelinePage gl_pipelines_page(const Json& graphql, std::string_view web);
// a merge request's pipelines (newest first), the same fields as the list
std::string gl_mr_pipelines_query(std::string_view project_path, long long iid, int first = 20, bool downstream = true);
std::vector<Node> gl_mr_pipelines(const Json& graphql, std::string_view web, std::string* error = nullptr);
// a row of the list made like the pipeline read in full: its stages' statuses, its
// downstream pipelines (the tree's bridges), its status and time
void sync_row(Node& row, const Node& tree);
// the newest of each ref in a list (newest first) marked `latest`
void mark_latest(std::vector<Node>& pipelines);
// its jobs (every page) and bridges into stages, in the order the stages run; a job retried
// shows once (its newest run)
void gl_fill(Node& pipeline, const std::vector<Json>& job_pages, const std::vector<Json>& bridge_pages);
// GET an endpoint ("projects/12/pipelines/3/jobs?per_page=100&page=1"): the JSON, nullopt on failure
using Api = std::function<std::optional<Json>(const std::string& endpoint)>;
// a pipeline with its jobs, bridges and downstream pipelines, recursively (`project`: the
// encoded path or the numeric id). Guarded: a pipeline seen twice is not followed again, at
// most `max_depth` levels and `max_pipelines` pipelines.
std::optional<Node> gl_tree(const Api& api, const std::string& project, long long pipeline, int max_depth = 6, size_t max_pipelines = 60);

// ---- GitHub (gh) ----
// gh run list --json databaseId,status,conclusion,workflowName,displayTitle,headBranch,headSha,event,createdAt,updatedAt,url
std::vector<Node> gh_runs(const Json& list);
// gh run view <id> --json ...,jobs: jobs "a / b" (reusable workflows) nested under "a", steps under each job
Node gh_run(const Json& view);

// ---- logs ----
// a GitLab trace: section_start / section_end markers gone, "\r" progress kept at its last state, ANSI stripped
std::string clean_trace(std::string_view trace);
// the last `lines` lines (and at most `bytes`)
std::string tail_lines(std::string_view text, size_t lines, size_t bytes = 60000);

// ---- what a session's Bash does ----
struct Trigger {
	enum class Kind : uint8_t { None, Push, Run, Retry };
	Kind kind = Kind::None;
	Forge forge = Forge::None; // None: git push (the remote tells)
	std::string cwd, ref, workflow;
	long long id = 0; // gh run rerun <id>: the run
};
// git push / git -C dir push, glab ci run|retry|trigger, glab pipeline run, glab api -X POST ...pipeline,
// gh workflow run, gh run rerun; "cd dir &&" before it followed
Trigger trigger_of(std::string_view command, const std::string& cwd);

// a command that reads or waits on a pipeline (or starts one): glab ci status|view|get|trace|list|run|retry,
// glab pipeline ..., glab api .../pipelines/<id>..., gh run watch|view|list|rerun, gh workflow run|view,
// git push, a pipeline URL (/-/pipelines/<id>, /actions/runs/<id>); inside loops (while / until / watch)
// and after "cd dir &&". Without any of it, a description that speaks of a pipeline ("Wait for the
// pipeline") links loosely: the newest pipeline watched in that repository, else its branch's.
struct Link {
	bool found = false, loose = false;
	Forge forge = Forge::None;
	std::string cwd, ref;
	long long id = 0; // the pipeline / run when the command names it
};
Link link_of(std::string_view command, std::string_view description, const std::string& cwd);

// a pipeline at a glance, for a card in the chat
struct Glance {
	long long id = 0;
	Status status = Status::Unknown;
	std::string ref, url;
	double duration = 0.0, started = 0.0;
	struct Item {
		std::string name, path;
		Status status = Status::Unknown;
		double duration = 0.0, started = 0.0; // started: epoch seconds of a running one (0 unknown)
		size_t done = 0, total = 0; // a downstream pipeline: its jobs ended / all
	};
	std::vector<Item> stages;     // the top pipeline's stages, in order
	std::vector<Item> running;    // jobs running now, at every level (at most `max_running`)
	size_t more_running = 0;      // the ones left out
	std::vector<Item> downstream; // the bridges of the top pipeline: their pipelines summed up
	std::vector<Item> failed;     // jobs that failed (allow_failure left out), every level
	std::string log_path;         // the job a "Log" opens: a failed one, else one that runs
};
Glance glance(const Node& pipeline, size_t max_running = 3, size_t max_downstream = 6);

// a card of a pipeline linked to a tool call / task (ci/ci_center.hpp keeps them)
struct Card {
	std::string key;               // the tool call
	std::string repo, host, branch; // "mono", "gitlab.acme.io"
	std::string who, emoji;
	bool waiting = false;          // no pipeline found yet
	bool done = false;             // it ended: nothing more will change on its own
	Glance g;
	std::vector<std::string> errors; // the first errors of the failed job's log ("svc/a.go:12: undefined: x")
	// "#123 · feat/x · gitlab.acme.io"
	std::string title() const;
	// "running · 12m 3s", "passed · 12m 3s", "failed in unit · 12m 3s", "waiting for its pipeline";
	// `now_epoch`: a running one's time counted to now
	std::string state(double now_epoch = 0.0) const;
};
Json card_json(const Card& card);
std::optional<Card> card_from(const Json& json);

// ---- merge requests ----
struct Note {
	std::string author, body, time;
};
struct Thread {
	std::string id;
	bool resolvable = false, resolved = false;
	std::string path; // a diff note's file
	int line = 0;
	std::vector<Note> notes;
};
// a file of a merge request's diff
struct Change {
	std::string old_path, new_path;
	bool added = false, deleted = false, renamed = false;
	int plus = 0, minus = 0;
	std::string diff; // its hunks ("@@ ..."), as the forge gives them
};
struct MergeRequest {
	Forge forge = Forge::None;
	long long project = 0, iid = 0;
	std::string project_path; // "group/repo"
	std::string title, url, author, source, target, state, description, updated_at, review;
	std::string head; // the commit the user is looking at ("" unknown): a merge or an approval names it
	bool draft = false, conflicts = false, detailed = false;
	int approvals = -1, approvals_required = -1, unresolved = -1, behind = -1;
	Status pipeline = Status::Unknown;
	long long pipeline_id = 0;
	std::vector<Thread> threads;
	std::string created_at;
	std::vector<std::string> reviewers, approved_by; // logins
	std::vector<Change> changes;
	bool changes_read = false;
	std::vector<Node> pipelines; // its pipelines, as the list shows them
	bool pipelines_read = false;
};
std::vector<MergeRequest> gl_mrs(const Json& list);
// projects/:id/merge_requests/:iid?include_diverged_commits_count=true
void gl_mr_detail(MergeRequest& mr, const Json& detail);
// .../approvals
void gl_approvals(MergeRequest& mr, const Json& approvals);
// .../discussions (pages): human threads, system notes left out; `unresolved` counted
void gl_discussions(MergeRequest& mr, const std::vector<Json>& pages);
// projects/:id/merge_requests/:iid/diffs pages (an array of files each) or /changes (an object with "changes")
void gl_mr_changes(MergeRequest& mr, const std::vector<Json>& pages);
// a unified diff of several files (gh pr diff) cut per file
std::vector<Change> split_diff(std::string_view unified);
// one file's diff with its headers, as a diff tab reads it
std::string change_diff(const Change& change);
// gh pr list / gh pr view / gh search prs --json ... (an array or one object)
std::vector<MergeRequest> gh_prs(const Json& list);
// gh api graphql: repository.pullRequest.reviewThreads
void gh_threads(MergeRequest& mr, const Json& graphql);
std::string gh_threads_query(std::string_view owner, std::string_view repo, long long number);
// ---- what the merge request view does (arguments of gh / glab; `project`: GitLab's id or encoded path) ----
// a review thread closed or opened again
std::vector<std::string> resolve_args(const MergeRequest& mr, const Thread& thread, bool resolved, const std::string& project);
enum class MergeHow { Merge, Squash, Rebase }; // Rebase: GitHub only (GitLab's is a setting of the project)
// `when_ready`: the server merges it once its checks pass. The head commit goes along: one pushed since the
// view was read is refused by the server, not merged unseen
std::vector<std::string> merge_args(const MergeRequest& mr, MergeHow how, bool when_ready, const std::string& project);
enum class Verdict { Approve, RequestChanges, Comment }; // RequestChanges: GitHub only
std::vector<std::string> review_args(const MergeRequest& mr, Verdict verdict, const std::string& body, const std::string& project);
// why it cannot be merged now ("" it can): a draft, conflicts, already closed
std::string merge_blocked(const MergeRequest& mr);

// "Draft · ✓ 1/2 · 💬 3 · ⚠ conflicts · ✕ pipeline · ↓ 4 behind"
std::string badges(const MergeRequest& mr);

// ---- words ----
std::string duration_text(double seconds); // "12m 3s", "1h 2m", "45s"
std::string clock_text(double seconds);    // "00:17:43" (GitLab's list), "" when 0
double iso_seconds(std::string_view iso);  // "2026-11-26T14:45:19.123Z" (or +hh:mm): seconds since the epoch, 0 when unreadable
std::string ago(std::string_view iso, double now_epoch); // "3h ago"
// "✕ pipeline #123 failed in test:unit · 12m 3s"
std::string verdict(const Node& pipeline);
// the tree as text (MCP pipeline_status): one line per node, indented
std::string tree_text(const Node& root, size_t max_lines = 400);
std::string mr_text(const MergeRequest& mr, bool threads, bool unresolved_only);

// ---- for an agent (drafted into the composer) ----
std::string context_mr(const MergeRequest& mr, const Thread* only = nullptr);
std::string context_job(const Node& job, const Node& pipeline, std::string_view repo, std::string_view log_tail, const std::vector<std::string>& errors);
// what to do about the failed jobs (`jobs`: their context_job); `round` > 0: sent by Odin to the session whose
// push started the pipeline, for the `round`th time of `rounds`
std::string fix_request(std::string_view jobs, std::string_view ref, std::string_view dir, int round = 0, int rounds = 0);
std::string context_conflicts(const MergeRequest& mr, std::string_view repo_dir);

} // namespace ed::ci
