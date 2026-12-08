// Agent-to-agent messages and the per-teammate queues (docs/flows.md, "Agent messages & queues").
//
// The MCP tools `message_agent`, `reply`, `inbox_agent`, `queue_task`, `queue_status` land here.
// A message goes to the target teammate's RUNNING session when it has one (a user turn in it, with
// the sender named; held until that session is idle when it is in the middle of a turn), else into
// the teammate's queue (agentmsg/agent_queue), which starts a session for it when the teammate is
// free — through the same launch path as a delegation (flow/), so on the teammate's own engine and
// model (Claude, Codex, Gemini…), with the approval cards, the approval rules and the inbox.
//
// Loop protection, per conversation ("thread": a first message and everything it led to):
//   - depth: a message sent by a session that is handling a message is one hop deeper; past
//     `max_depth` it is refused (agents messaging agents messaging agents…)
//   - budget: at most `per_thread` messages / tasks in a thread; then the user is asked (an inbox
//     card) whether it may go on (`per_thread` more each time they allow it)
//   - ping-pong: `ping_pong` messages in a row going back and forth between the same two
//     teammates: the user is asked too
//   - rate: at most `per_minute` messages / tasks a minute from one teammate
//   - no message to oneself
// A message that expects a reply and whose queued task ends without one gets the task's report as
// its reply (so an engine that never calls `reply` still answers).
//
// Pure: no UI, no processes; the editor's center (agentmsg/agentmsg_center) is the Host, the tests
// have their own (scripted, or the fake engines behind flow's orchestrator).
#pragma once

#include "agentmsg/agent_queue.hpp"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ed::agentmsg {

enum class MsgState : uint8_t {
	Held,      // for a running session that is busy: delivered when its turn ends
	Delivered, // in the target session (a user turn)
	Queued,    // waiting in the target's queue (a session starts for it)
	Replied,   // answered (`reply`, or the report of its task)
	Blocked,   // refused by the loop protection
	Failed     // its task failed / was cancelled
};
std::string_view msg_state_key(MsgState s);
std::optional<MsgState> msg_state_from(std::string_view key);

struct Message {
	std::string id;            // "m4"
	std::string thread;        // the first message's id (or a queued task's)
	std::string from, to;      // teammates
	std::string from_session;  // the session that sent it
	std::string to_session;    // the session it went to ("" not yet)
	std::string text;
	std::vector<std::string> files;
	bool expect_reply = false;
	std::string reply_to;      // the message it answers ("" a new one)
	std::string reply;         // the answer's message id
	int depth = 0;
	int64_t created = 0, delivered = 0;
	MsgState state = MsgState::Held;
	std::string item;          // the queue item that carries it
	std::string note;          // why it was blocked / failed
	std::string cwd, mode;     // where a session started for it works, with which permission mode
};

Json to_json(const Message& m);
std::optional<Message> message_from_json(const Json& j);

struct Limits {
	int max_depth = 4;     // hops: a message from a session handling a message of depth d has depth d+1
	int per_thread = 24;   // messages + tasks in one conversation before the user is asked
	int per_minute = 12;   // from one teammate
	int ping_pong = 10;    // back-and-forth between the same two in a row before the user is asked
	int concurrency = 1;   // queued tasks running at once per teammate (a queue may say otherwise)
};

// the text a session gets for a message (its sender named, how to reply)
std::string message_prompt(const Message& m, const std::string& from_name);
// the prompt of a queued task (no message)
std::string task_prompt(const QueueItem& item, const std::string& from_name);
// the message / task id a user turn carries ("✉ Message m3 …", "↩ Reply m5 …", "☰ Task q4 …"), "" none
std::string trigger_in(std::string_view text);

class Router {
public:
	class Host {
	public:
		virtual ~Host() = default;
		struct Live {
			std::string session;
			bool idle = false; // can take a turn now (not working, not waiting for a permission)
		};
		// the teammate's sessions that run now, the most recently active first
		virtual std::vector<Live> live_sessions(const std::string& teammate) = 0;
		// a user turn in a session (its text as the session should read it); false: it could not
		virtual bool deliver(const std::string& session, const std::string& text) = 0;
		// a teammate the user has (enabled); `names`: how to say who exists, for an error
		virtual bool known(const std::string& teammate) = 0;
		virtual std::string roster() { return {}; }
		virtual std::string name_of(const std::string& teammate) { return teammate; }
		// starts a queue item as a session of its owner on the owner's engine / model (the
		// delegation path): its run id, "" with `error`. When it ends: Router::finished.
		virtual std::string start(const QueueItem& item, const std::string& prompt, std::string& error) = 0;
		virtual void stop(const QueueItem& item) = 0;
		// the session a run started (once it has one), "" not yet
		virtual std::string session_of_run(const std::string& run) { (void)run; return {}; }
		// what a session is handling now: the id of the message / task in its last user turn (see
		// trigger_in), nullopt when the host cannot tell (the router then uses what it delivered last)
		virtual std::optional<std::string> trigger_of(const std::string& session) { (void)session; return std::nullopt; }
		// a thread's budget is spent / it looks like ping-pong: may it go on? (an inbox card)
		virtual void ask_more(const std::string& thread, const std::string& why, std::function<void(bool)> answer) {
			(void)thread, (void)why;
			answer(false);
		}
		virtual void changed() {}
		// a message was sent / delivered / answered / blocked (the chat's thread cards)
		virtual void thread_changed(const std::string& thread) { (void)thread; }
		virtual int64_t now() = 0;
	};

	Router(Host& host, fs::path dir);
	void set_limits(Limits l) { limits_ = l; }
	const Limits& limits() const { return limits_; }
	// the queues and the messages (<dir>/messages.json) as they were
	void load();

	struct Sent {
		std::string id;      // the message
		std::string route;   // "session" (delivered now), "held" (its session is busy), "queued"
		std::string session; // where it went
		std::string item;    // the queue item carrying it
	};
	// `from` sends `text` to teammate `to` from session `from_session`
	std::optional<Sent> send(const std::string& from_session, const std::string& from, const std::string& to, const std::string& text,
		const std::vector<std::string>& files, bool expect_reply, const std::string& cwd, const std::string& mode, std::string& error);
	// an answer to message `id` (to its sender: its session when it still runs)
	std::optional<Sent> reply(const std::string& from_session, const std::string& from, const std::string& id, const std::string& text, std::string& error);
	// the messages for `teammate` (in `session` or waiting for it): unanswered ones that expect a
	// reply, and the newest others
	std::vector<const Message*> inbox(const std::string& teammate, const std::string& session, size_t max = 20) const;
	std::string inbox_text(const std::string& teammate, const std::string& session) const;
	// a task in `to`'s queue; its id, "" with `error`
	std::string queue_task(const std::string& from_session, const std::string& from, const std::string& to, const std::string& task, Priority priority,
		const std::string& after, const std::string& cwd, const std::string& mode, std::string& error);
	std::string status_text(const std::string& teammate) const;

	// the controls (the Queue view, tests); false with `error`
	bool pause(const std::string& id, std::string& error);
	bool resume(const std::string& id, std::string& error);
	bool cancel(const std::string& id, std::string& error);
	bool reassign(const std::string& id, const std::string& to, std::string& error);
	bool reorder(const std::string& id, size_t index, std::string& error);
	bool archive(const std::string& id, std::string& error);
	void pause_queue(const std::string& teammate, bool paused);

	// starts what may start, delivers what waits for an idle session (call it when sessions change)
	void pump();
	// a run ended (the host's start): report, failed / stopped, a note
	void finished(const std::string& run, const std::string& report, bool failed, bool stopped, const std::string& note);

	QueueStore& store() { return store_; }
	const QueueStore& store() const { return store_; }
	const Message* message(const std::string& id) const;
	const std::map<std::string, Message>& messages() const { return messages_; }
	// a thread's messages in order
	std::vector<const Message*> thread(const std::string& id) const;
	// extra messages the user allowed in a thread
	int allowance(const std::string& thread) const;

private:
	struct Origin {
		std::string thread;
		int depth = 0;
	};
	Origin origin_of(const std::string& session);
	// the loop protection: "" when it may go, else why not (asked of the user when `ask`)
	std::string check(const std::string& from, const std::string& to, const Origin& o, bool& ask);
	Message& add(Message m);
	std::optional<Sent> route(Message& m, const std::string& prefer_session, const std::string& cwd, const std::string& mode, std::string& error);
	void deliver_held();
	void start_runnable();
	void save_messages();
	std::string new_id();
	size_t thread_size(const std::string& thread) const;
	// an inbox card: may this conversation go on (once per thread while it waits)
	void ask_user(const std::string& thread, const std::string& why);

	Host& host_;
	fs::path dir_;
	Limits limits_;
	QueueStore store_;
	std::map<std::string, Message> messages_;
	std::vector<std::string> order_;                // the messages, oldest first
	std::map<std::string, Origin> session_origin_;  // what the router delivered last in a session
	std::map<std::string, int> allowance_;          // a thread -> messages the user allowed beyond the budget
	std::map<std::string, size_t> pp_floor_;        // a thread -> its messages before the user's last "go on" (ping-pong counts after)
	std::set<std::string> asking_;                  // threads whose question is in the inbox
	std::map<std::string, std::deque<int64_t>> sent_times_; // a teammate -> when it sent lately
	int next_ = 0;
	bool pumping_ = false;
};

} // namespace ed::agentmsg
