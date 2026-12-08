#include "agentmsg/messages.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <ctime>
#include <format>

namespace ed::agentmsg {

namespace {

constexpr const char* kMessageMark = "\xE2\x9C\x89 Message "; // ✉
constexpr const char* kReplyMark = "\xE2\x86\xA9 Reply ";     // ↩
constexpr const char* kTaskMark = "\xE2\x98\xB0 Task ";       // ☰
constexpr size_t kKeepMessages = 600;
constexpr size_t kReportCut = 6000;

int number_of(std::string_view id, char prefix) {
	if (id.size() < 2 || id[0] != prefix) return 0;
	int n = 0;
	for (size_t i = 1; i < id.size(); ++i) {
		if (!std::isdigit(static_cast<unsigned char>(id[i]))) return 0;
		n = n * 10 + (id[i] - '0');
	}
	return n;
}

std::string cut(std::string s, size_t max) {
	if (s.size() <= max) return s;
	size_t n = max;
	while (n > 0 && (static_cast<unsigned char>(s[n]) & 0xC0) == 0x80) --n;
	return s.substr(0, n) + "\xE2\x80\xA6";
}

std::string first_line(const std::string& s, size_t max = 100) {
	std::string l = s.substr(0, s.find('\n'));
	return cut(l, max);
}

std::string clock_text(int64_t t) {
	const std::time_t tt = static_cast<std::time_t>(t);
	std::tm tm{};
#ifdef _WIN32
	localtime_s(&tm, &tt);
#else
	localtime_r(&tt, &tm);
#endif
	return std::format("{:02}:{:02}", tm.tm_hour, tm.tm_min);
}

} // namespace

std::string_view msg_state_key(MsgState s) {
	switch (s) {
	case MsgState::Held: return "held";
	case MsgState::Delivered: return "delivered";
	case MsgState::Queued: return "queued";
	case MsgState::Replied: return "replied";
	case MsgState::Blocked: return "blocked";
	case MsgState::Failed: return "failed";
	}
	return "held";
}

std::optional<MsgState> msg_state_from(std::string_view key) {
	for (MsgState s : { MsgState::Held, MsgState::Delivered, MsgState::Queued, MsgState::Replied, MsgState::Blocked, MsgState::Failed }) {
		if (msg_state_key(s) == key) return s;
	}
	return std::nullopt;
}

Json to_json(const Message& m) {
	Json files = Json::array();
	for (const auto& f : m.files) files.push(f);
	Json j = Json::object({ { "id", m.id }, { "thread", m.thread }, { "from", m.from }, { "to", m.to }, { "text", m.text },
		{ "state", std::string(msg_state_key(m.state)) }, { "created", static_cast<double>(m.created) }, { "depth", m.depth } });
	auto opt = [&](const char* key, const std::string& v) {
		if (!v.empty()) j.set(key, v);
	};
	opt("from_session", m.from_session);
	opt("to_session", m.to_session);
	opt("reply_to", m.reply_to);
	opt("reply", m.reply);
	opt("item", m.item);
	opt("note", m.note);
	opt("cwd", m.cwd);
	opt("mode", m.mode);
	if (m.expect_reply) j.set("expect_reply", true);
	if (m.delivered) j.set("delivered", static_cast<double>(m.delivered));
	if (!m.files.empty()) j.set("files", std::move(files));
	return j;
}

std::optional<Message> message_from_json(const Json& j) {
	if (!j.is_object() || !j["id"].is_string()) return std::nullopt;
	Message m;
	m.id = j["id"].as_string();
	m.thread = j["thread"].as_string();
	m.from = j["from"].as_string();
	m.to = j["to"].as_string();
	m.text = j["text"].as_string();
	m.state = msg_state_from(j["state"].as_string()).value_or(MsgState::Delivered);
	m.created = static_cast<int64_t>(j["created"].as_number());
	m.delivered = static_cast<int64_t>(j["delivered"].as_number());
	m.depth = j["depth"].as_int(0);
	m.from_session = j["from_session"].as_string();
	m.to_session = j["to_session"].as_string();
	m.reply_to = j["reply_to"].as_string();
	m.reply = j["reply"].as_string();
	m.item = j["item"].as_string();
	m.note = j["note"].as_string();
	m.cwd = j["cwd"].as_string();
	m.mode = j["mode"].as_string();
	m.expect_reply = j["expect_reply"].as_bool(false);
	for (const Json& f : j["files"].items()) {
		if (f.is_string()) m.files.push_back(f.as_string());
	}
	return m;
}

std::string message_prompt(const Message& m, const std::string& from_name) {
	std::string out;
	if (!m.reply_to.empty())
		out = std::format("{}{} from {} ({}) to your message {} \xE2\x80\x94 thread {}\n", kReplyMark, m.id, from_name, m.from, m.reply_to, m.thread);
	else out = std::format("{}{} from {} ({}) \xE2\x80\x94 thread {}\n", kMessageMark, m.id, from_name, m.from, m.thread);
	out += m.text;
	if (!m.files.empty()) {
		out += "\n\nFiles:";
		for (const auto& f : m.files) out += "\n- " + f;
	}
	if (m.expect_reply) out += std::format("\n\n(They wait for your answer: the `reply` tool with message_id \"{}\".)", m.id);
	else if (m.reply_to.empty()) out += std::format("\n\n(To answer: the `reply` tool with message_id \"{}\".)", m.id);
	return out;
}

std::string task_prompt(const QueueItem& item, const std::string& from_name) {
	std::string out = std::format("{}{} from {} (your queue) \xE2\x80\x94 thread {}\n", kTaskMark, item.id, from_name, item.thread.empty() ? item.id : item.thread);
	out += item.task;
	if (!item.files.empty()) {
		out += "\n\nFiles:";
		for (const auto& f : item.files) out += "\n- " + f;
	}
	return out;
}

std::string trigger_in(std::string_view text) {
	size_t best = std::string_view::npos;
	std::string id;
	for (const char* mark : { kMessageMark, kReplyMark, kTaskMark }) {
		const size_t at = text.find(mark);
		if (at == std::string_view::npos || at >= best) continue;
		size_t i = at + std::char_traits<char>::length(mark);
		const size_t start = i;
		if (i < text.size() && (text[i] == 'm' || text[i] == 'q')) ++i;
		while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) ++i;
		if (i - start < 2) continue;
		best = at;
		id = std::string(text.substr(start, i - start));
	}
	return id;
}

// ---------------------------------------------------------------------------

Router::Router(Host& host, fs::path dir) : host_(host), dir_(dir), store_(std::move(dir)) {}

void Router::load() {
	store_.load(host_.now());
	messages_.clear();
	order_.clear();
	std::string text;
	if (FILE* f =
#ifdef _WIN32
			_wfopen((dir_ / "messages.json").c_str(), L"rb")
#else
			std::fopen((dir_ / "messages.json").c_str(), "rb")
#endif
	) {
		char buf[8192];
		size_t n = 0;
		while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) text.append(buf, n);
		std::fclose(f);
	}
	if (const auto j = Json::parse(text); j && j->is_object()) {
		for (const Json& it : (*j)["messages"].items()) {
			auto m = message_from_json(it);
			if (!m) continue;
			next_ = std::max(next_, number_of(m->id, 'm'));
			// a message held for a session of before: that session is gone, the queue takes it
			if (m->state == MsgState::Held) {
				m->state = MsgState::Queued;
				m->to_session.clear();
			}
			order_.push_back(m->id);
			messages_[m->id] = std::move(*m);
		}
		for (const auto& [t, n] : (*j)["allowance"].members()) allowance_[t] = n.as_int(0);
	}
	// a queued message whose item is gone (never written: a crash between the two files) goes in again
	for (const std::string& id : order_) {
		Message& m = messages_[id];
		if (m.state != MsgState::Queued) continue;
		if (!m.item.empty() && store_.find(m.item)) continue;
		QueueItem item;
		item.owner = m.to;
		item.from = m.from;
		item.from_session = m.from_session;
		item.task = m.text;
		item.files = m.files;
		item.message = m.id;
		item.thread = m.thread;
		item.depth = m.depth;
		item.cwd = m.cwd;
		item.mode = m.mode;
		item.created = m.created;
		m.item = store_.enqueue(std::move(item)).id;
	}
}

std::string Router::new_id() { return std::format("m{}", ++next_); }

const Message* Router::message(const std::string& id) const {
	auto it = messages_.find(id);
	return it == messages_.end() ? nullptr : &it->second;
}

std::vector<const Message*> Router::thread(const std::string& id) const {
	std::vector<const Message*> out;
	for (const std::string& m : order_) {
		const Message& msg = messages_.at(m);
		if (msg.thread == id) out.push_back(&msg);
	}
	return out;
}

int Router::allowance(const std::string& thread) const {
	auto it = allowance_.find(thread);
	return it == allowance_.end() ? 0 : it->second;
}

Message& Router::add(Message m) {
	const std::string id = m.id;
	order_.push_back(id);
	messages_[id] = std::move(m);
	return messages_[id];
}

void Router::save_messages() {
	// the newest ones (a thread's older messages go first when there are too many)
	while (order_.size() > kKeepMessages) {
		messages_.erase(order_.front());
		order_.erase(order_.begin());
	}
	Json list = Json::array();
	for (const std::string& id : order_) list.push(to_json(messages_.at(id)));
	Json allow = Json::object();
	for (const auto& [t, n] : allowance_) allow.set(t, n);
	std::string error;
	write_atomic(dir_ / "messages.json", Json::object({ { "version", 1 }, { "messages", std::move(list) }, { "allowance", std::move(allow) } }).dump(), error);
}

Router::Origin Router::origin_of(const std::string& session) {
	if (session.empty()) return {};
	std::string trigger;
	if (const auto t = host_.trigger_of(session)) trigger = *t;
	if (!trigger.empty()) {
		if (const Message* m = message(trigger)) return { m->thread, m->depth };
		if (const QueueItem* i = store_.find(trigger)) return { i->thread.empty() ? i->id : i->thread, i->depth };
	}
	auto it = session_origin_.find(session);
	return it == session_origin_.end() ? Origin{} : it->second;
}

std::string Router::check(const std::string& from, const std::string& to, const Origin& o, bool& ask) {
	ask = false;
	if (to.empty()) return "No teammate given (`to`).";
	if (from == to) return "That is you: a message to yourself goes nowhere.";
	if (!host_.known(to)) {
		const std::string list = host_.roster();
		return std::format("No teammate \"{}\".{}", to, list.empty() ? "" : " Teammates: " + list);
	}
	const int depth = o.thread.empty() ? 0 : o.depth + 1;
	if (depth > limits_.max_depth)
		return std::format("Too deep: this would be hop {} of a chain of agents messaging agents (at most {}). Finish your part and report "
						   "instead of handing it on.",
			depth, limits_.max_depth);
	const int64_t now = host_.now();
	auto& times = sent_times_[from];
	while (!times.empty() && times.front() <= now - 60) times.pop_front();
	if (static_cast<int>(times.size()) >= limits_.per_minute)
		return std::format("Rate limit: {} messages / tasks in the last minute from you (at most {}). Wait a little, or do it yourself.", times.size(),
			limits_.per_minute);
	if (o.thread.empty()) return {};
	// the conversation's budget
	int used = 0;
	std::vector<const Message*> msgs;
	for (const std::string& id : order_) {
		const Message& m = messages_.at(id);
		if (m.thread != o.thread || m.state == MsgState::Blocked) continue;
		++used;
		msgs.push_back(&m);
	}
	for (const auto& [who, q] : store_.queues()) {
		(void)who;
		for (const QueueItem& i : q.items) used += i.thread == o.thread && i.message.empty() ? 1 : 0;
	}
	if (used >= limits_.per_thread + allowance(o.thread)) {
		ask = true;
		return std::format("This conversation (thread {}) used its budget of {} messages / tasks.", o.thread, limits_.per_thread + allowance(o.thread));
	}
	// ping-pong: the last ones all between the same two
	const size_t floor = pp_floor_.count(o.thread) ? pp_floor_.at(o.thread) : 0;
	int run = 0;
	for (size_t k = msgs.size(); k-- > floor;) {
		const Message& m = *msgs[k];
		const bool pair = (m.from == from && m.to == to) || (m.from == to && m.to == from);
		if (!pair) break;
		++run;
	}
	if (run >= limits_.ping_pong) {
		ask = true;
		return std::format("{} and {} have sent each other {} messages in a row (thread {}): that looks like ping-pong.", host_.name_of(from), host_.name_of(to), run,
			o.thread);
	}
	return {};
}

std::optional<Router::Sent> Router::route(Message& m, const std::string& prefer, const std::string& cwd, const std::string& mode, std::string& error) {
	(void)error;
	Sent sent;
	sent.id = m.id;
	if (m.cwd.empty()) m.cwd = cwd;
	if (m.mode.empty()) m.mode = mode;
	const auto lives = host_.live_sessions(m.to);
	const Host::Live* target = nullptr;
	for (const auto& l : lives) {
		if (!prefer.empty() && l.session == prefer) target = &l;
	}
	if (!target) {
		for (const auto& l : lives) {
			if (l.idle) {
				target = &l;
				break;
			}
		}
	}
	if (!target && !lives.empty()) target = &lives.front();
	if (target) {
		m.to_session = target->session;
		sent.session = target->session;
		if (target->idle && host_.deliver(target->session, message_prompt(m, host_.name_of(m.from)))) {
			m.state = MsgState::Delivered;
			m.delivered = host_.now();
			session_origin_[target->session] = { m.thread, m.depth };
			sent.route = "session";
		} else {
			m.state = MsgState::Held;
			sent.route = "held";
		}
	} else {
		QueueItem item;
		item.owner = m.to;
		item.from = m.from;
		item.from_session = m.from_session;
		item.task = m.text;
		item.files = m.files;
		item.message = m.id;
		item.thread = m.thread;
		item.depth = m.depth;
		item.cwd = m.cwd;
		item.mode = m.mode;
		item.created = host_.now();
		item.priority = m.reply_to.empty() ? Priority::Normal : Priority::High; // an answer someone waits for goes first
		m.item = store_.enqueue(std::move(item)).id;
		m.state = MsgState::Queued;
		m.to_session.clear();
		sent.item = m.item;
		sent.route = "queued";
	}
	const std::string thread = m.thread;
	save_messages();
	host_.thread_changed(thread);
	pump();
	host_.changed();
	return sent;
}

std::optional<Router::Sent> Router::send(const std::string& from_session, const std::string& from, const std::string& to, const std::string& text,
	const std::vector<std::string>& files, bool expect_reply, const std::string& cwd, const std::string& mode, std::string& error) {
	if (text.empty()) {
		error = "Nothing to send (`text` is empty).";
		return std::nullopt;
	}
	const Origin o = origin_of(from_session);
	Message m;
	m.id = new_id();
	m.from = from;
	m.to = to;
	m.from_session = from_session;
	m.text = text;
	m.files = files;
	m.expect_reply = expect_reply;
	m.depth = o.thread.empty() ? 0 : o.depth + 1;
	m.thread = o.thread.empty() ? m.id : o.thread;
	m.created = host_.now();
	m.cwd = cwd;
	m.mode = mode;
	bool ask = false;
	const std::string why = check(from, to, o, ask);
	if (!why.empty()) {
		if (!host_.known(to) || from == to || to.empty()) {
			--next_; // nothing recorded for a call that named nobody
			error = why;
			return std::nullopt;
		}
		m.state = MsgState::Blocked;
		m.note = why;
		const std::string thread = m.thread;
		add(std::move(m));
		save_messages();
		host_.thread_changed(thread);
		host_.changed();
		if (ask) ask_user(thread, why);
		error = "Not sent: " + why +
			(ask ? " The user was asked (in their inbox) whether this conversation may go on: send it again once they allow it, or stop here and report."
				 : "");
		return std::nullopt;
	}
	sent_times_[from].push_back(host_.now());
	Message& stored = add(std::move(m));
	return route(stored, {}, cwd, mode, error);
}

void Router::ask_user(const std::string& thread, const std::string& why) {
	if (asking_.count(thread)) return; // one card per conversation at a time
	asking_.insert(thread);
	host_.ask_more(thread, why, [this, thread](bool yes) {
		asking_.erase(thread);
		if (!yes) return;
		allowance_[thread] += limits_.per_thread;
		pp_floor_[thread] = thread_size(thread);
		save_messages();
	});
}

size_t Router::thread_size(const std::string& thread) const {
	size_t n = 0;
	for (const std::string& id : order_) {
		const Message& m = messages_.at(id);
		n += m.thread == thread && m.state != MsgState::Blocked ? 1 : 0;
	}
	return n;
}

std::optional<Router::Sent> Router::reply(const std::string& from_session, const std::string& from, const std::string& id, const std::string& text, std::string& error) {
	auto it = messages_.find(id);
	if (it == messages_.end()) {
		error = std::format("No message {} (inbox_agent lists yours).", id);
		return std::nullopt;
	}
	if (text.empty()) {
		error = "Nothing to send (`text` is empty).";
		return std::nullopt;
	}
	if (!from.empty() && it->second.to != from) {
		error = std::format("{} was sent to {}, not to you.", id, host_.name_of(it->second.to));
		return std::nullopt;
	}
	const Message orig = it->second;
	Message r;
	r.id = new_id();
	r.from = orig.to;
	r.to = orig.from;
	r.from_session = from_session;
	r.text = text;
	r.reply_to = orig.id;
	r.thread = orig.thread;
	r.depth = orig.depth + 1;
	r.created = host_.now();
	r.cwd = orig.cwd;
	r.mode = orig.mode;
	bool ask = false;
	const Origin o{ orig.thread, orig.depth };
	if (const std::string why = check(r.from, r.to, o, ask); !why.empty()) {
		// an answer is never lost: it is kept (blocked) and its sender told why it did not go
		r.state = MsgState::Blocked;
		r.note = why;
		const std::string thread = r.thread;
		add(std::move(r));
		save_messages();
		host_.thread_changed(thread);
		if (ask) ask_user(thread, why);
		error = "Not sent: " + why + (ask ? " The user was asked (in their inbox) whether this conversation may go on." : "");
		return std::nullopt;
	}
	sent_times_[r.from].push_back(host_.now());
	Message& original = messages_[id];
	original.state = MsgState::Replied;
	original.reply = r.id;
	Message& stored = add(std::move(r));
	return route(stored, orig.from_session, orig.cwd, orig.mode, error);
}

std::vector<const Message*> Router::inbox(const std::string& teammate, const std::string& session, size_t max) const {
	std::vector<const Message*> waiting, others;
	for (size_t k = order_.size(); k-- > 0;) {
		const Message& m = messages_.at(order_[k]);
		if (m.state == MsgState::Blocked) continue;
		const bool mine = m.to == teammate || (!session.empty() && m.to_session == session);
		if (!mine) continue;
		if (m.expect_reply && m.reply.empty() && m.state != MsgState::Failed) waiting.push_back(&m);
		else if (others.size() < max) others.push_back(&m);
	}
	std::reverse(waiting.begin(), waiting.end());
	std::vector<const Message*> out = waiting;
	for (const Message* m : others) {
		if (out.size() >= max) break;
		out.push_back(m);
	}
	return out;
}

std::string Router::inbox_text(const std::string& teammate, const std::string& session) const {
	const auto list = inbox(teammate, session);
	if (list.empty()) return "No messages for you.";
	std::string out;
	for (const Message* m : list) {
		const bool waits = m->expect_reply && m->reply.empty();
		out += std::format("- {} from {} at {}{}{}: {}\n", m->id, m->from, clock_text(m->created), m->reply_to.empty() ? "" : " (answers " + m->reply_to + ")",
			waits ? " [waits for your reply]" : m->reply.empty() ? "" : " [answered]", cut(m->text, 1200));
	}
	out += "Answer one with `reply` {message_id, text}.";
	return out;
}

std::string Router::queue_task(const std::string& from_session, const std::string& from, const std::string& to, const std::string& task, Priority priority,
	const std::string& after, const std::string& cwd, const std::string& mode, std::string& error) {
	if (task.empty()) {
		error = "No task given.";
		return {};
	}
	if (!after.empty() && !store_.find(after)) {
		error = std::format("No queue item {} (for `after`).", after);
		return {};
	}
	const Origin o = origin_of(from_session);
	bool ask = false;
	if (from != "user") {
		if (const std::string why = check(from, to, o, ask); !why.empty()) {
			error = "Not queued: " + why + (ask ? " Ask the user, or stop here and report." : "");
			if (ask && !o.thread.empty()) ask_user(o.thread, why);
			return {};
		}
		sent_times_[from].push_back(host_.now());
	} else if (!host_.known(to)) {
		error = std::format("No teammate \"{}\".", to);
		return {};
	}
	QueueItem item;
	item.id = store_.next_id();
	item.owner = to;
	item.from = from.empty() ? std::string("user") : from;
	item.from_session = from_session;
	item.task = task;
	item.priority = priority;
	item.after = after;
	item.thread = o.thread.empty() ? item.id : o.thread;
	item.depth = o.thread.empty() ? 0 : o.depth + 1;
	item.cwd = cwd;
	item.mode = mode;
	item.created = host_.now();
	const std::string id = store_.enqueue(std::move(item)).id;
	pump();
	host_.changed();
	return id;
}

std::string Router::status_text(const std::string& teammate) const {
	std::string out;
	auto describe = [&](const QueueFile& q) {
		size_t queued = 0, running = 0, paused = 0;
		for (const QueueItem& i : q.items) {
			if (i.archived) continue;
			queued += i.state == ItemState::Queued;
			running += i.state == ItemState::Running;
			paused += i.state == ItemState::Paused;
		}
		out += std::format("{} ({}): {} running, {} queued, {} paused{}\n", host_.name_of(q.teammate), q.teammate, running, queued, paused,
			q.paused ? " \xE2\x80\x94 the queue is paused" : "");
		for (const QueueItem& i : q.items) {
			if (i.archived) continue;
			out += std::format("  {} [{}{}] from {}: {}", i.id, state_key(i.state), i.priority == Priority::Normal ? "" : ", " + std::string(priority_key(i.priority)), i.from,
				first_line(i.task));
			if (!i.after.empty()) out += " (after " + i.after + ")";
			if (!i.note.empty()) out += " \xE2\x80\x94 " + i.note;
			if (agentmsg::finished(i.state) && !i.result.empty()) out += "\n    \xE2\x86\xB3 " + first_line(i.result, 200);
			out += "\n";
		}
	};
	if (!teammate.empty()) {
		if (const QueueFile* q = store_.find_queue(teammate)) describe(*q);
		else out = std::format("{} has nothing queued.\n", host_.name_of(teammate));
		return out;
	}
	for (const auto& [who, q] : store_.queues()) {
		(void)who;
		if (std::any_of(q.items.begin(), q.items.end(), [](const QueueItem& i) { return !i.archived; })) describe(q);
	}
	return out.empty() ? std::string("Every queue is empty.") : out;
}

// ---- controls ----

bool Router::pause(const std::string& id, std::string& error) {
	if (!store_.pause(id, error)) return false;
	host_.changed();
	return true;
}

bool Router::resume(const std::string& id, std::string& error) {
	if (!store_.resume(id, error)) return false;
	if (const QueueItem* i = store_.find(id); i && !i->message.empty()) {
		if (auto it = messages_.find(i->message); it != messages_.end() && it->second.state == MsgState::Failed) {
			it->second.state = MsgState::Queued;
			it->second.note.clear();
			save_messages();
		}
	}
	pump();
	host_.changed();
	return true;
}

bool Router::cancel(const std::string& id, std::string& error) {
	ItemState was = ItemState::Queued;
	if (!store_.cancel(id, was, error)) return false;
	const QueueItem item = *store_.find(id);
	if (was == ItemState::Running) host_.stop(item);
	if (!item.message.empty()) {
		if (auto it = messages_.find(item.message); it != messages_.end() && it->second.state == MsgState::Queued) {
			it->second.state = MsgState::Failed;
			it->second.note = "its task was cancelled";
			save_messages();
			host_.thread_changed(it->second.thread);
		}
	}
	pump();
	host_.changed();
	return true;
}

bool Router::reassign(const std::string& id, const std::string& to, std::string& error) {
	if (!host_.known(to)) {
		error = std::format("No teammate \"{}\".", to);
		return false;
	}
	if (!store_.reassign(id, to, error)) return false;
	if (const QueueItem* i = store_.find(id); i && !i->message.empty()) {
		if (auto it = messages_.find(i->message); it != messages_.end()) {
			it->second.to = to;
			it->second.state = MsgState::Queued;
			it->second.note = "reassigned to " + to;
			save_messages();
			host_.thread_changed(it->second.thread);
		}
	}
	pump();
	host_.changed();
	return true;
}

bool Router::reorder(const std::string& id, size_t index, std::string& error) {
	if (!store_.reorder(id, index, error)) return false;
	pump();
	host_.changed();
	return true;
}

bool Router::archive(const std::string& id, std::string& error) {
	if (!store_.archive(id, error)) return false;
	host_.changed();
	return true;
}

void Router::pause_queue(const std::string& teammate, bool paused) {
	store_.set_queue_paused(teammate, paused);
	pump();
	host_.changed();
}

// ---- running ----

void Router::pump() {
	if (pumping_) return;
	pumping_ = true;
	deliver_held();
	start_runnable();
	// the sessions the running items got (a delegation starts its session a little later)
	std::set<std::string> touched;
	for (const auto& [who, q] : store_.queues()) {
		for (const QueueItem& i : q.items) {
			if (i.state != ItemState::Running || i.run.empty() || !i.session.empty()) continue;
			const std::string s = host_.session_of_run(i.run);
			if (s.empty()) continue;
			QueueItem* item = store_.find(i.id);
			item->session = s;
			session_origin_[s] = { item->thread.empty() ? item->id : item->thread, item->depth };
			if (!item->message.empty()) {
				if (auto it = messages_.find(item->message); it != messages_.end()) {
					it->second.to_session = s;
					if (it->second.state == MsgState::Queued) {
						it->second.state = MsgState::Delivered;
						it->second.delivered = host_.now();
					}
					host_.thread_changed(it->second.thread);
				}
			}
			touched.insert(who);
		}
	}
	for (const std::string& who : touched) store_.save(who);
	if (!touched.empty()) save_messages();
	pumping_ = false;
}

void Router::deliver_held() {
	std::set<std::string> busy; // sessions given a turn in this pass
	bool any = false;
	for (const std::string& id : std::vector<std::string>(order_)) {
		Message& m = messages_[id];
		if (m.state != MsgState::Held) continue;
		const auto lives = host_.live_sessions(m.to);
		const Host::Live* live = nullptr;
		for (const auto& l : lives) {
			if (l.session == m.to_session) live = &l;
		}
		if (!live) {
			// its session ended: the queue takes it (a session starts for it)
			QueueItem item;
			item.owner = m.to;
			item.from = m.from;
			item.from_session = m.from_session;
			item.task = m.text;
			item.files = m.files;
			item.message = m.id;
			item.thread = m.thread;
			item.depth = m.depth;
			item.cwd = m.cwd;
			item.mode = m.mode;
			item.created = host_.now();
			item.priority = m.reply_to.empty() ? Priority::Normal : Priority::High;
			m.item = store_.enqueue(std::move(item)).id;
			m.state = MsgState::Queued;
			m.to_session.clear();
			any = true;
			host_.thread_changed(m.thread);
			continue;
		}
		if (!live->idle || busy.count(live->session)) continue;
		if (!host_.deliver(live->session, message_prompt(m, host_.name_of(m.from)))) continue;
		m.state = MsgState::Delivered;
		m.delivered = host_.now();
		session_origin_[live->session] = { m.thread, m.depth };
		busy.insert(live->session);
		any = true;
		host_.thread_changed(m.thread);
	}
	if (any) {
		save_messages();
		host_.changed();
	}
}

void Router::start_runnable() {
	std::vector<std::string> blocked;
	const auto ids = store_.runnable(limits_.concurrency, &blocked);
	for (const std::string& id : blocked) {
		QueueItem* i = store_.find(id);
		if (!i) continue;
		i->state = ItemState::Failed;
		i->ended = host_.now();
		i->result = std::format("not run: {} (its `after`) did not finish", i->after);
		store_.save(i->owner);
	}
	for (const std::string& id : ids) {
		QueueItem* i = store_.find(id);
		if (!i || i->state != ItemState::Queued) continue;
		i->state = ItemState::Running;
		i->started = host_.now();
		i->ended = 0;
		i->result.clear();
		i->session.clear();
		std::string prompt;
		if (!i->message.empty() && message(i->message)) prompt = message_prompt(*message(i->message), host_.name_of(message(i->message)->from));
		else prompt = task_prompt(*i, host_.name_of(i->from));
		const QueueItem copy = *i;
		store_.save(copy.owner);
		std::string error;
		const std::string run = host_.start(copy, prompt, error);
		i = store_.find(id);
		if (!i) continue;
		if (run.empty()) {
			i->state = ItemState::Failed;
			i->ended = host_.now();
			i->result = error.empty() ? std::string("could not start") : error;
			if (!i->message.empty()) {
				if (auto it = messages_.find(i->message); it != messages_.end()) {
					it->second.state = MsgState::Failed;
					it->second.note = i->result;
					host_.thread_changed(it->second.thread);
				}
			}
		} else i->run = run;
		store_.save(i->owner);
	}
	if (!ids.empty() || !blocked.empty()) save_messages();
}

void Router::finished(const std::string& run, const std::string& report, bool failed, bool stopped, const std::string& note) {
	if (run.empty()) return;
	QueueItem* item = nullptr;
	for (const auto& [who, q] : store_.queues()) {
		(void)who;
		for (const QueueItem& i : q.items) {
			if (i.run == run) item = store_.find(i.id);
		}
	}
	if (!item) return;
	item->ended = host_.now();
	if (item->result.empty() || item->state == ItemState::Running) item->result = cut(report.empty() ? note : report, kReportCut);
	if (item->state != ItemState::Running) {
		// cancelled meanwhile: it stays so
		store_.save(item->owner);
		host_.changed();
		return;
	}
	item->state = stopped ? ItemState::Cancelled : failed ? ItemState::Failed : ItemState::Done;
	if (!note.empty() && (failed || stopped)) item->note = note;
	const QueueItem done = *item;
	store_.save(done.owner);
	if (!done.message.empty()) {
		auto it = messages_.find(done.message);
		if (it != messages_.end()) {
			Message& m = it->second;
			if (failed || stopped) {
				m.state = MsgState::Failed;
				m.note = note.empty() ? std::string(stopped ? "stopped" : "its task failed") : note;
				host_.thread_changed(m.thread);
			} else if (m.expect_reply && m.reply.empty()) {
				// it never called `reply`: its report is the answer
				std::string error;
				const std::string text = report.empty() ? std::string("(no report)") : cut(report, kReportCut);
				Message r;
				r.id = new_id();
				r.from = m.to;
				r.to = m.from;
				r.from_session = done.session;
				r.text = text;
				r.reply_to = m.id;
				r.thread = m.thread;
				r.depth = m.depth + 1;
				r.created = host_.now();
				r.cwd = m.cwd;
				r.mode = m.mode;
				r.note = "its final report";
				m.state = MsgState::Replied;
				m.reply = r.id;
				const std::string prefer = m.from_session;
				Message& stored = add(std::move(r));
				route(stored, prefer, stored.cwd, stored.mode, error);
				return;
			} else if (m.state != MsgState::Replied) {
				host_.thread_changed(m.thread);
			}
		}
		save_messages();
	}
	pump();
	host_.changed();
}

} // namespace ed::agentmsg
