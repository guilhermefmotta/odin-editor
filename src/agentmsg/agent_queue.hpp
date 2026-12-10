// A FIFO work queue per teammate (docs/flows.md, "Agent messages & queues"): the tasks waiting for
// that teammate, who queued each one and who owns it, persisted across restarts in
// <config>/queues/<teammate>.json — written crash-safe (a sibling file, flushed to the disk, then
// renamed over the old one: a crash leaves the old file or the new one, never half of one).
//
// Order: the queue's list order is the order they start in. A new item goes after the last
// unfinished item of the same or a higher priority (so FIFO among equals, "high" before "normal");
// a drag in the Queue view (reorder) overrides it. One item runs per teammate at a time by default
// (`concurrency`); a paused item or a paused queue is skipped; `after` holds an item back until
// another one is done (it fails when that one failed or was cancelled).
//
// Pure: no UI, no processes; the router (agentmsg/messages) and the editor's center drive it.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::agentmsg {

namespace fs = std::filesystem;

enum class ItemState : uint8_t { Queued, Running, Paused, Done, Failed, Cancelled };
std::string_view state_key(ItemState state);
std::optional<ItemState> state_from(std::string_view key);
inline bool finished(ItemState s) { return s == ItemState::Done || s == ItemState::Failed || s == ItemState::Cancelled; }

enum class Priority : int8_t { Low = -1, Normal = 0, High = 1, Urgent = 2 };
std::string_view priority_key(Priority p);
// "low" / "normal" / "high" / "urgent" (any case; "" normal); nullopt for another word
std::optional<Priority> priority_from(std::string_view key);

struct QueueItem {
	std::string id;            // "q12"
	std::string owner;         // the teammate whose queue it is in: who does it
	std::string from;          // who queued it: a teammate id, or "user"
	std::string from_session;  // the session that queued it ("" the user)
	std::string task;          // what to do (a message's text, with its sender, for a message)
	Priority priority = Priority::Normal;
	ItemState state = ItemState::Queued;
	int64_t created = 0, started = 0, ended = 0;
	std::string after;         // an item that must be done before this one starts
	std::string message;       // the message it carries ("" a plain task)
	std::string thread;        // the conversation it belongs to (loop protection)
	int depth = 0;             // how many agent hops led to it
	std::string cwd, mode;     // where it runs, the permission mode of whoever queued it
	std::string engine, model; // overrides ("" the teammate's own)
	std::string run;           // the delegation that runs / ran it (flow's "d<n>")
	std::string session;       // the session that ran it
	std::string result;        // its report (cut), or why it failed
	std::string note;          // "reassigned from revi", "interrupted: the editor closed"
	std::vector<std::string> files;
	bool archived = false;     // finished and put away (hidden; kept in the file until pruned)
};

Json to_json(const QueueItem& item);
std::optional<QueueItem> item_from_json(const Json& j);

struct QueueFile {
	std::string teammate;
	bool paused = false;   // the whole queue: nothing new starts
	int concurrency = 0;   // tasks at once (0: the default, [agents] queue_concurrency)
	std::vector<QueueItem> items;
};

Json to_json(const QueueFile& q);
std::optional<QueueFile> queue_from_json(const Json& j);

// writes `data` beside `path`, flushes it to the disk, renames it over `path` (atomic on POSIX and
// NTFS). On failure the old file stays as it was; false with `error`.
bool write_atomic(const fs::path& path, std::string_view data, std::string& error);

// a teammate id as a file name ("odin:revi" -> "odin_revi")
std::string file_stem(std::string_view teammate);

class QueueStore {
public:
	explicit QueueStore(fs::path dir);

	// reads every <dir>/*.json (stray temporary files ignored; a corrupt file set aside as
	// .corrupt-<time>). An item that was running when the editor went away is paused with a note.
	void load(int64_t now);
	const fs::path& dir() const { return dir_; }

	const std::map<std::string, QueueFile>& queues() const { return queues_; }
	QueueFile& queue(const std::string& teammate);
	const QueueFile* find_queue(const std::string& teammate) const;
	QueueItem* find(const std::string& id);
	const QueueItem* find(const std::string& id) const;
	std::string next_id();

	// in by priority (after the last unfinished item of the same or a higher one); saved
	QueueItem& enqueue(QueueItem item);
	// to `index` among its queue's items (the Queue view's drag); saved
	bool reorder(const std::string& id, size_t index, std::string& error);
	// controls; each saves. pause: a queued item is skipped; resume: back in line; cancel: any
	// unfinished one (the caller stops it when it ran: `was` tells); reassign: to another
	// teammate's queue (in line there, a note), never a running one; archive: a finished one put away
	bool pause(const std::string& id, std::string& error);
	bool resume(const std::string& id, std::string& error);
	bool cancel(const std::string& id, ItemState& was, std::string& error);
	bool reassign(const std::string& id, const std::string& to, std::string& error);
	bool archive(const std::string& id, std::string& error);
	// every finished item of the queue ("" every queue) archived; how many
	size_t archive_finished(const std::string& teammate);
	void set_queue_paused(const std::string& teammate, bool paused);
	void set_concurrency(const std::string& teammate, int n);

	// the items that may start now, in the order they should, given each queue's concurrency
	// (0: `default_concurrency`); items whose `after` failed come back in `blocked`
	std::vector<std::string> runnable(int default_concurrency, std::vector<std::string>* blocked = nullptr) const;
	// a queue's unfinished items (queued, paused, running), not archived
	size_t pending(const std::string& teammate) const;
	size_t running(const std::string& teammate) const;

	// writes one queue's file now (the controls do); false with `last_error()`
	bool save(const std::string& teammate);
	const std::string& last_error() const { return last_error_; }
	// keep at most this many archived items per queue (oldest dropped when saved)
	void set_archive_limit(size_t n) { archive_limit_ = n; }

private:
	fs::path file_of(const std::string& teammate) const;
	std::pair<QueueFile*, size_t> locate(const std::string& id);
	fs::path dir_;
	std::map<std::string, QueueFile> queues_;
	int next_ = 0;
	size_t archive_limit_ = 200;
	std::string last_error_;
};

} // namespace ed::agentmsg
