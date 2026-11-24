#include "claude/activity.hpp"

#include "claude/agent_protocol.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <format>

namespace ed::claude {

namespace {

double steady_now() {
	using namespace std::chrono;
	return duration<double>(steady_clock::now().time_since_epoch()).count();
}

Activity::Clock g_clock = &steady_now;

// one line, at most `max` bytes (never inside a character)
std::string short_line(std::string_view text, size_t max) {
	std::string out;
	for (char c : text) {
		if (c == '\n' || c == '\r') break;
		out += c == '\t' ? ' ' : c;
	}
	if (out.size() > max) {
		size_t cut = max;
		while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
		out.resize(cut);
		out += "\xE2\x80\xA6";
	}
	return out;
}

std::string text_of(const Json& content) {
	if (content.is_string()) return content.as_string();
	std::string out;
	for (const Json& item : content.items()) {
		if (item["type"].as_string() == "text") {
			if (!out.empty()) out += '\n';
			out += item["text"].as_string();
		}
	}
	return out;
}

// the word after `key` in `text` ("agentId: a1b2c3" -> "a1b2c3")
std::string word_after(std::string_view text, std::string_view key) {
	const size_t at = text.find(key);
	if (at == std::string_view::npos) return {};
	size_t i = at + key.size();
	while (i < text.size() && (text[i] == ' ' || text[i] == ':')) ++i;
	size_t end = i;
	while (end < text.size() && (std::isalnum(static_cast<unsigned char>(text[end])) || text[end] == '-' || text[end] == '_')) ++end;
	return std::string(text.substr(i, end - i));
}

bool is_agent_tool(std::string_view name) { return name == "Agent" || name == "Task"; }

SideTask::State state_of(std::string_view status) {
	if (status == "completed" || status == "done" || status == "success") return SideTask::State::Done;
	if (status == "failed" || status == "error") return SideTask::State::Failed;
	if (status == "stopped" || status == "killed" || status == "cancelled") return SideTask::State::Stopped;
	if (status == "running" || status == "pending") return SideTask::State::Running;
	return SideTask::State::Done;
}

std::string humanize_tokens(int64_t n) {
	if (n >= 1000000) return std::format("{:.1f}M", static_cast<double>(n) / 1e6);
	if (n >= 1000) return std::format("{:.1f}k", static_cast<double>(n) / 1e3);
	return std::to_string(n);
}

// "Editing src/x.cpp", "Running npm test", "Searching TODO"
std::string step_of(std::string_view tool, std::string_view arg) {
	const std::string a = short_line(arg, 70);
	auto with = [&](std::string_view verb) { return a.empty() ? std::string(verb) : std::format("{} {}", verb, a); };
	if (tool == "Edit" || tool == "MultiEdit" || tool == "NotebookEdit") return with("Editing");
	if (tool == "Write") return with("Writing");
	if (tool == "Read") return with("Reading");
	if (tool == "Bash") return with("Running");
	if (tool == "Grep" || tool == "Glob") return with("Searching");
	if (tool == "WebFetch") return with("Fetching");
	if (tool == "WebSearch") return with("Searching the web:");
	if (tool == "TodoWrite") return "Updating the plan";
	if (is_agent_tool(tool)) return with("Starting an agent:");
	if (tool.starts_with("mcp__")) {
		const size_t at = tool.rfind("__");
		return with(std::format("Using {}", tool.substr(at + 2)));
	}
	return a.empty() ? std::format("Running {}", tool) : std::format("{}: {}", tool, a);
}

// a tool's argument: the description of an agent, the command of Bash
std::string arg_of(std::string_view tool, const Json& input) {
	if (is_agent_tool(tool)) return input["description"].as_string();
	return tool_argument(tool, input);
}

} // namespace

void Activity::set_clock(Clock clock) { g_clock = clock ? clock : &steady_now; }
double Activity::now() { return g_clock(); }

void Activity::set_phase(Phase phase, std::string tool, std::string arg) {
	if (phase == phase_ && tool == tool_ && arg == tool_arg_) return;
	phase_ = phase;
	tool_ = std::move(tool);
	tool_arg_ = std::move(arg);
	since_ = now();
	if (phase != Phase::Idle && turn_since_ == 0.0) turn_since_ = since_;
	if (phase == Phase::Idle) turn_since_ = 0.0;
}

void Activity::begin_turn() {
	turn_since_ = 0.0;
	set_phase(Phase::Working);
}

void Activity::permission_answered() {
	if (phase_ == Phase::Permission) set_phase(Phase::Tool, tool_, tool_arg_);
}

void Activity::settle() {
	phase_ = Phase::Idle;
	tool_.clear();
	tool_arg_.clear();
	turn_since_ = 0.0;
	bool any = false;
	for (SideTask& t : tasks_) {
		if (t.state == SideTask::State::Running) {
			t.state = SideTask::State::Unknown;
			t.doing.clear();
			any = true;
		}
	}
	if (any) changed_tasks();
}

size_t Activity::running() const {
	return static_cast<size_t>(std::count_if(tasks_.begin(), tasks_.end(), [](const SideTask& t) { return t.state == SideTask::State::Running; }));
}

size_t Activity::running_agents() const {
	return static_cast<size_t>(std::count_if(tasks_.begin(), tasks_.end(),
		[](const SideTask& t) { return t.state == SideTask::State::Running && t.kind == SideTask::Kind::Agent; }));
}

SideTask* Activity::find(std::string_view tool_use_id, std::string_view task_id) {
	for (SideTask& t : tasks_) {
		if (!tool_use_id.empty() && t.tool_use_id == tool_use_id) return &t;
	}
	for (SideTask& t : tasks_) {
		if (!task_id.empty() && (t.task_id == task_id || t.agent_id == task_id)) return &t;
	}
	return nullptr;
}

SideTask& Activity::find_or_add(std::string_view tool_use_id, std::string_view task_id) {
	if (SideTask* t = find(tool_use_id, task_id)) return *t;
	SideTask& t = tasks_.emplace_back();
	t.tool_use_id = tool_use_id;
	t.task_id = task_id;
	t.started = now();
	t.kind = SideTask::Kind::Other;
	changed_tasks();
	return t;
}

bool Activity::apply(const Json& line) {
	const std::string& type = line["type"].as_string();
	// a subagent's own messages: its step, never the main agent's
	if (const Json& parent = line["parent_tool_use_id"]; parent.is_string() && !parent.as_string().empty() &&
		(type == "assistant" || type == "user" || type == "stream_event")) {
		apply_sub(parent.as_string(), line);
		return true;
	}
	if (type == "system") return apply_system(line);
	if (type == "stream_event") {
		const Json& event = line["event"];
		const std::string& et = event["type"].as_string();
		if (et == "content_block_start") {
			const Json& cb = event["content_block"];
			const std::string& kind = cb["type"].as_string();
			if (phase_ == Phase::Permission) return false;
			if (kind == "thinking" || kind == "redacted_thinking") set_phase(Phase::Thinking);
			else if (kind == "text") set_phase(Phase::Writing);
			else if (kind == "tool_use") {
				tool_id_ = cb["id"].as_string();
				set_phase(Phase::Tool, cb["name"].as_string());
			}
			return true;
		}
		if (et == "message_start" && phase_ == Phase::Idle) {
			set_phase(Phase::Working);
			return true;
		}
		return false;
	}
	if (type == "assistant") {
		bool changed = false;
		for (const Json& item : line["message"]["content"].items()) {
			if (item["type"].as_string() != "tool_use") continue;
			const std::string& name = item["name"].as_string();
			const Json& input = item["input"];
			const std::string& id = item["id"].as_string();
			if (phase_ != Phase::Permission) {
				tool_id_ = id;
				set_phase(Phase::Tool, name, arg_of(name, input));
			}
			if (is_agent_tool(name)) {
				SideTask& t = find_or_add(id, {});
				t.kind = SideTask::Kind::Agent;
				t.description = input["description"].as_string();
				t.agent_type = input["subagent_type"].as_string();
				t.background = input["run_in_background"].as_bool();
				changed_tasks();
			} else if (name == "Bash" && input["run_in_background"].as_bool()) {
				SideTask& t = find_or_add(id, {});
				t.kind = SideTask::Kind::Bash;
				t.background = true;
				t.command = input["command"].as_string();
				t.description = input["description"].as_string();
				changed_tasks();
			}
			changed = true;
		}
		return changed;
	}
	if (type == "user") {
		const Json& content = line["message"]["content"];
		if (content.is_string()) {
			if (content.as_string().find("<task-notification") != std::string::npos) apply_note(content.as_string());
			return true;
		}
		for (const Json& item : content.items()) {
			const std::string& kind = item["type"].as_string();
			if (kind == "text") {
				const std::string& text = item["text"].as_string();
				if (text.find("<task-notification") != std::string::npos) apply_note(text);
				continue;
			}
			if (kind != "tool_result") continue;
			const std::string& id = item["tool_use_id"].as_string();
			if (id == tool_id_ && phase_ != Phase::Permission) set_phase(Phase::Working);
			SideTask* t = find(id, {});
			if (!t) continue;
			const std::string text = text_of(item["content"]);
			const bool failed = item["is_error"].as_bool();
			if (t->kind == SideTask::Kind::Bash) {
				// "Command running in background with ID: b1x2y3"
				if (std::string bg = word_after(text, "with ID"); !bg.empty()) t->task_id = bg;
				if (failed) {
					t->state = SideTask::State::Failed;
					t->ended = now();
				}
			} else if (text.find("Async agent launched") != std::string::npos || text.find("agentId") != std::string::npos) {
				// launched in the background: it ends with a notification
				t->background = t->background || text.find("Async agent launched") != std::string::npos;
				if (std::string agent = word_after(text, "agentId"); !agent.empty()) t->agent_id = agent;
				if (!t->background) {
					t->state = failed ? SideTask::State::Failed : SideTask::State::Done;
					t->ended = now();
					t->doing.clear();
				}
			} else {
				// a foreground agent returned its answer
				t->state = failed ? SideTask::State::Failed : SideTask::State::Done;
				t->ended = now();
				t->doing.clear();
				if (t->summary.empty()) t->summary = short_line(text, 140);
			}
			changed_tasks();
		}
		return true;
	}
	if (type == "control_request") {
		const Json& request = line["request"];
		if (request["subtype"].as_string() != "can_use_tool") return false;
		set_phase(Phase::Permission, request["tool_name"].as_string(), arg_of(request["tool_name"].as_string(), request["input"]));
		return true;
	}
	if (type == "result") {
		const double cost = line["total_cost_usd"].as_number();
		const double seconds = line["duration_ms"].as_number() / 1000.0;
		const Json& usage = line["usage"];
		const auto tokens = static_cast<int64_t>(usage["input_tokens"].as_number() + usage["cache_read_input_tokens"].as_number() +
			usage["cache_creation_input_tokens"].as_number() + usage["output_tokens"].as_number());
		last_turn_ = std::format("last turn {}", elapsed(seconds));
		if (tokens > 0) last_turn_ += std::format(" \xC2\xB7 {} tokens", humanize_tokens(tokens));
		if (cost > 0.0) last_turn_ += std::format(" \xC2\xB7 ${:.2f}", cost);
		set_phase(Phase::Idle);
		return true;
	}
	return false;
}

void Activity::apply_sub(const std::string& parent, const Json& line) {
	SideTask& t = find_or_add(parent, {});
	if (t.kind == SideTask::Kind::Other) t.kind = SideTask::Kind::Agent;
	if (t.state != SideTask::State::Running) return; // a late line of a finished agent
	std::string doing = t.doing;
	const std::string& type = line["type"].as_string();
	if (type == "stream_event") {
		const Json& event = line["event"];
		if (event["type"].as_string() == "content_block_start") {
			const Json& cb = event["content_block"];
			const std::string& kind = cb["type"].as_string();
			if (kind == "thinking" || kind == "redacted_thinking") doing = "Thinking";
			else if (kind == "text") doing = "Writing";
			else if (kind == "tool_use") doing = step_of(cb["name"].as_string(), "");
		}
	} else if (type == "assistant") {
		for (const Json& item : line["message"]["content"].items()) {
			const std::string& kind = item["type"].as_string();
			if (kind == "tool_use") doing = step_of(item["name"].as_string(), arg_of(item["name"].as_string(), item["input"]));
			else if (kind == "thinking") doing = "Thinking";
			else if (kind == "text" && doing.empty()) doing = "Writing";
		}
	} else if (type == "user") {
		doing = "Working";
	}
	if (doing != t.doing) {
		t.doing = std::move(doing);
		t.doing_since = now();
		changed_tasks();
	}
}

bool Activity::apply_system(const Json& line) {
	const std::string& subtype = line["subtype"].as_string();
	if (!subtype.starts_with("task_")) return false;
	const std::string& tool_use_id = line["tool_use_id"].as_string();
	const std::string& task_id = line["task_id"].as_string();
	if (subtype == "task_started") {
		SideTask& t = find_or_add(tool_use_id, task_id);
		if (t.task_id.empty()) t.task_id = task_id;
		const std::string& task_type = line["task_type"].as_string();
		if (task_type == "local_agent" || task_type == "remote_agent") t.kind = SideTask::Kind::Agent;
		else if (task_type == "local_bash") t.kind = SideTask::Kind::Bash;
		if (t.description.empty()) t.description = line["description"].as_string();
		if (t.agent_type.empty()) t.agent_type = line["subagent_type"].as_string();
		if (line["is_backgrounded"].is_bool()) t.background = line["is_backgrounded"].as_bool();
		if (t.kind == SideTask::Kind::Agent && t.agent_id.empty()) t.agent_id = task_id;
		t.state = SideTask::State::Running;
		changed_tasks();
		return true;
	}
	SideTask* found = find(tool_use_id, task_id);
	if (subtype == "task_progress") {
		SideTask& t = found ? *found : find_or_add(tool_use_id, task_id);
		if (t.task_id.empty()) t.task_id = task_id;
		if (t.description.empty()) t.description = line["description"].as_string();
		const Json& usage = line["usage"];
		if (usage["total_tokens"].is_number()) t.tokens = static_cast<int64_t>(usage["total_tokens"].as_number());
		if (usage["tool_uses"].is_number()) t.tool_uses = static_cast<int64_t>(usage["tool_uses"].as_number());
		if (usage["duration_ms"].is_number()) t.duration_ms = static_cast<int64_t>(usage["duration_ms"].as_number());
		std::string doing = line["summary"].as_string();
		if (doing.empty() && !line["last_tool_name"].as_string().empty()) doing = step_of(line["last_tool_name"].as_string(), "");
		if (!doing.empty() && doing != t.doing) {
			t.doing = short_line(doing, 120);
			t.doing_since = now();
		}
		changed_tasks();
		return true;
	}
	if (subtype == "task_updated") {
		if (!found) return false;
		const Json& patch = line["patch"];
		if (patch["status"].is_string()) {
			const SideTask::State s = state_of(patch["status"].as_string());
			if (s != found->state) {
				found->state = s;
				if (s != SideTask::State::Running) {
					found->ended = now();
					found->doing.clear();
				}
			}
		}
		if (patch["is_backgrounded"].is_bool()) found->background = patch["is_backgrounded"].as_bool();
		if (patch["description"].is_string()) found->description = patch["description"].as_string();
		changed_tasks();
		return true;
	}
	if (subtype == "task_notification") {
		SideTask& t = found ? *found : find_or_add(tool_use_id, task_id);
		if (t.task_id.empty()) t.task_id = task_id;
		t.state = state_of(line["status"].as_string());
		t.ended = now();
		t.doing.clear();
		if (!line["summary"].as_string().empty()) t.summary = short_line(line["summary"].as_string(), 160);
		if (!line["output_file"].as_string().empty()) t.output_file = line["output_file"].as_string();
		const Json& usage = line["usage"];
		if (usage["total_tokens"].is_number()) t.tokens = static_cast<int64_t>(usage["total_tokens"].as_number());
		if (usage["tool_uses"].is_number()) t.tool_uses = static_cast<int64_t>(usage["tool_uses"].as_number());
		if (usage["duration_ms"].is_number()) t.duration_ms = static_cast<int64_t>(usage["duration_ms"].as_number());
		changed_tasks();
		return true;
	}
	return false;
}

void Activity::apply_note(std::string_view text) {
	for (const UserPiece& piece : split_task_notifications(text)) {
		if (!piece.note) continue;
		const TaskNote& n = piece.task;
		SideTask& t = find_or_add(n.tool_use_id, n.task_id);
		if (t.task_id.empty()) t.task_id = n.task_id;
		t.state = state_of(n.status.empty() ? std::string_view("completed") : std::string_view(n.status));
		if (t.ended == 0.0) t.ended = now();
		t.doing.clear();
		if (!n.summary.empty()) t.summary = short_line(n.summary, 160);
		if (t.description.empty()) t.description = short_line(n.summary, 80);
		if (!n.output_file.empty()) t.output_file = n.output_file;
		if (n.tokens >= 0) t.tokens = n.tokens;
		if (n.tool_uses >= 0) t.tool_uses = n.tool_uses;
		if (n.duration_ms >= 0) t.duration_ms = n.duration_ms;
		changed_tasks();
	}
}

std::string Activity::elapsed(double seconds) {
	const auto s = static_cast<int64_t>(std::max(0.0, seconds));
	if (s < 60) return std::format("{}s", s);
	if (s < 3600) return std::format("{}m {:02}s", s / 60, s % 60);
	return std::format("{}h {:02}m", s / 3600, (s % 3600) / 60);
}

std::string Activity::label(double at) const {
	const double t = at - since_;
	const std::string time = t >= 1.0 ? std::format(" \xC2\xB7 {}", elapsed(t)) : std::string();
	switch (phase_) {
	case Phase::Thinking: return "Thinking\xE2\x80\xA6" + (t >= 1.0 ? " " + elapsed(t) : std::string());
	case Phase::Writing: return "Writing the reply\xE2\x80\xA6";
	case Phase::Working: return "Working\xE2\x80\xA6" + (t >= 1.0 ? " " + elapsed(t) : std::string());
	case Phase::Tool: return step_of(tool_, tool_arg_) + time;
	case Phase::Permission:
		return tool_.empty() ? std::string("Waiting for your permission") : std::format("Waiting for your permission: {}", step_of(tool_, tool_arg_));
	case Phase::Idle: break;
	}
	const size_t n = running();
	if (n == 0) return {};
	const size_t agents = running_agents();
	if (agents == n) return std::format("Waiting: {} background agent{}", n, n == 1 ? "" : "s");
	return std::format("Waiting: {} background task{}", n, n == 1 ? "" : "s");
}

std::string Activity::summary() const {
	if (phase_ == Phase::Permission) return "needs you";
	const size_t agents = running_agents(), n = running();
	auto side = [&] {
		if (agents > 0) return std::format("{} agent{}", agents, agents == 1 ? "" : "s");
		return std::format("{} task{}", n, n == 1 ? "" : "s");
	};
	if (phase_ != Phase::Idle) return n > 0 ? "working \xC2\xB7 " + side() : std::string("working");
	if (n > 0) return side() + " running";
	return {};
}

std::string Activity::describe(const SideTask& task, double at) {
	std::string out;
	switch (task.state) {
	case SideTask::State::Running: {
		out = task.doing.empty() ? std::string("running") : task.doing;
		const double since = task.started > 0.0 ? at - task.started : -1.0;
		if (since >= 1.0) out += " \xC2\xB7 " + elapsed(since);
		break;
	}
	case SideTask::State::Done: out = "done"; break;
	case SideTask::State::Failed: out = "failed"; break;
	case SideTask::State::Stopped: out = "stopped"; break;
	case SideTask::State::Unknown: out = "no end recorded"; break;
	}
	if (task.state != SideTask::State::Running) {
		if (task.duration_ms >= 0) out += " \xC2\xB7 " + elapsed(static_cast<double>(task.duration_ms) / 1000.0);
		else if (task.ended > 0.0 && task.started > 0.0 && task.ended > task.started + 1.0) out += " \xC2\xB7 " + elapsed(task.ended - task.started);
	}
	if (task.tokens > 0) out += std::format(" \xC2\xB7 {} tokens", humanize_tokens(task.tokens));
	if (task.tool_uses > 0) out += std::format(" \xC2\xB7 {} tool{}", task.tool_uses, task.tool_uses == 1 ? "" : "s");
	return out;
}

} // namespace ed::claude
