#include "claude/agent_session.hpp"

#include "core/files.hpp"
#include "core/raven.hpp"

#include <cstdio>
#include <format>
#include <mutex>

namespace ed::claude {

// shared with the reader threads, which outlive nothing they touch: the
// session is reached only from the UI thread, after checking `alive`
struct AgentSession::Inbox {
	std::mutex mutex;
	std::string partial;            // reader thread only
	std::vector<std::string> lines; // complete lines, for the UI thread
	std::string errors;             // stderr tail
	bool scheduled = false;
	bool exited = false;
	int exit_code = 0;
};

AgentSession::AgentSession(std::string key, fs::path cwd) : key_(std::move(key)), cwd_(std::move(cwd)) {}

AgentSession::~AgentSession() {
	*alive_ = false;
	process_.reset(); // terminates and joins the readers
}

std::string AgentSession::session_id() const {
	const std::string& live = conversation_.info().session_id;
	return live.empty() ? resume_id_ : live;
}

std::string AgentSession::next_request_id() { return std::format("ed_{}", ++request_counter_); }

void AgentSession::set_state(State state) {
	if (state_ == state) return;
	state_ = state;
	if (on_state) on_state();
}

void AgentSession::write(const std::string& line) {
	if (process_) process_->write(line);
}

bool AgentSession::start() {
	if (running()) return true;
	process_.reset();
	auto inbox = std::make_shared<Inbox>();
	inbox_ = inbox;
	std::weak_ptr<bool> alive = alive_;
	auto schedule = [this, inbox, alive] {
		// once per frame however many chunks arrive
		{
			std::lock_guard lock(inbox->mutex);
			if (inbox->scheduled) return;
			inbox->scheduled = true;
		}
		post_ui([this, alive] {
			if (const auto a = alive.lock(); a && *a) drain();
		});
	};
	process_ = Process::spawn(
		agent_argv(session_id(), model_, mode_, agents_file_, agent_), cwd_,
		[inbox, schedule](std::string_view chunk) {
			{
				std::lock_guard lock(inbox->mutex);
				size_t start = 0;
				while (start < chunk.size()) {
					const size_t nl = chunk.find('\n', start);
					if (nl == std::string_view::npos) {
						inbox->partial.append(chunk.substr(start));
						break;
					}
					inbox->partial.append(chunk.substr(start, nl - start));
					inbox->lines.push_back(std::move(inbox->partial));
					inbox->partial.clear();
					start = nl + 1;
				}
			}
			schedule();
		},
		[inbox, schedule](int code) {
			{
				std::lock_guard lock(inbox->mutex);
				if (!inbox->partial.empty()) inbox->lines.push_back(std::move(inbox->partial));
				inbox->partial.clear();
				inbox->exited = true;
				inbox->exit_code = code;
			}
			schedule();
		},
		extra_env_, [inbox](std::string_view chunk) {
			std::lock_guard lock(inbox->mutex);
			inbox->errors.append(chunk);
			if (inbox->errors.size() > 8192) inbox->errors.erase(0, inbox->errors.size() - 8192);
		});
	if (!process_) {
		conversation_.add_notice("Cannot start Claude Code (is `claude` on your PATH?)", true);
		set_state(State::Exited);
		if (on_changed) on_changed();
		return false;
	}
	set_state(State::Starting);
	// the host's handshake: models, the permission mode in use, commands
	init_request_ = next_request_id();
	write(control_request_line(init_request_, Json::object({ { "subtype", "initialize" }, { "hooks", Json() } })));
	return true;
}

void AgentSession::drain() {
	std::vector<std::string> lines;
	bool exited = false;
	int code = 0;
	{
		std::lock_guard lock(inbox_->mutex);
		lines.swap(inbox_->lines);
		inbox_->scheduled = false;
		exited = inbox_->exited;
		code = inbox_->exit_code;
		errors_ = inbox_->errors;
	}
	const size_t before = conversation_.size();
	for (const std::string& line : lines) handle(line);
	const bool changed = !lines.empty() || conversation_.size() != before;
	if (conversation_.take_files_touched() && on_files_touched) on_files_touched();
	if (conversation_.take_turn_finished()) {
		set_state(State::Idle);
		if (on_turn_finished) on_turn_finished();
	}
	if (exited && state_ != State::Exited) {
		if (code != 0 && state_ != State::Idle) {
			std::string tail = errors_.size() > 600 ? errors_.substr(errors_.size() - 600) : errors_;
			conversation_.add_notice(std::format("Claude Code exited ({}){}{}", code, tail.empty() ? "" : "\n", tail), true);
		}
		process_.reset();
		conversation_.settle(); // nothing of it runs any more
		set_state(State::Exited);
	}
	if (changed && on_changed) on_changed();
}

// The background-task events and what the editor made of them, for diagnosis
// (<config>/logs/activity.log, kept under 1 MB).
static void log_task_event(std::string_view line, const Activity& activity) {
	const fs::path file = files::config_dir() / "logs" / "activity.log";
	std::error_code error;
	fs::create_directories(file.parent_path(), error);
	if (const auto size = fs::file_size(file, error); !error && size > 1024 * 1024) fs::rename(file, file.string() + ".1", error);
	std::string text(line.substr(0, 1500));
	text += std::format("\n  -> running {} agents {} tasks {}\n", activity.running(), activity.running_agents(), activity.tasks().size());
	if (std::FILE* f = std::fopen(file.string().c_str(), "ab")) {
		std::fwrite(text.data(), 1, text.size(), f);
		std::fclose(f);
	}
}

void AgentSession::handle(std::string_view text) {
	while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.remove_suffix(1);
	if (text.empty() || text.front() != '{') return;
	struct Log {
		std::string_view text;
		const Activity& activity;
		bool on;
		~Log() {
			if (on) log_task_event(text, activity);
		}
	} log{ text, conversation_.activity(),
		text.find("\"subtype\":\"task_") != std::string_view::npos || text.find("background_tasks_changed") != std::string_view::npos ||
			(text.find("\"tool_use\"") != std::string_view::npos && text.find("\"name\":\"Agent\"") != std::string_view::npos &&
				text.find("\"type\":\"assistant\"") != std::string_view::npos) };
	const auto value = Json::parse(text);
	if (!value || !value->is_object()) return;
	const Json& line = *value;
	const std::string& type = line["type"].as_string();
	if (type == "control_response") {
		const Json& response = line["response"];
		if (response["request_id"].as_string() == init_request_) {
			const Json& init = response["response"];
			models_.clear();
			for (const Json& m : init["models"].items()) {
				std::string label = m["displayName"].as_string();
				if (label.empty()) label = m["value"].as_string();
				models_.push_back({ m["value"].as_string(), std::move(label), m["resolvedModel"].as_string() });
			}
			if (mode_.empty()) mode_ = init["current_permission_mode"].as_string();
			if (state_ == State::Starting) set_state(State::Idle);
			if (on_state) on_state();
		}
		return;
	}
	if (type == "control_request") {
		const std::string& subtype = line["request"]["subtype"].as_string();
		if (subtype == "can_use_tool") {
			conversation_.apply(line);
			set_state(State::Waiting);
			if (on_approval) on_approval();
		} else {
			// anything else the CLI asks the host (hook callbacks, MCP): not handled here
			Json answer = Json::object({ { "type", "control_response" },
				{ "response", Json::object({ { "subtype", "error" }, { "request_id", line["request_id"] },
					{ "error", Json(std::format("unsupported request: {}", subtype)) } }) } });
			write(answer.dump() + "\n");
		}
		return;
	}
	if (type == "system" && line["subtype"].as_string() == "init") {
		if (mode_.empty()) mode_ = line["permissionMode"].as_string();
		if (model_.empty()) model_ = line["model"].as_string();
	}
	conversation_.apply(line);
	if (type == "assistant" || type == "stream_event") {
		if (state_ == State::Starting || state_ == State::Idle) set_state(State::Working);
	}
}

bool AgentSession::send(const std::string& text) { return send(text, {}); }

bool AgentSession::send(const std::string& text, const std::vector<ImageAttachment>& images) {
	if (text.empty() && images.empty()) return false;
	if (!running() && !start()) return false;
	// the chat shows the images themselves above the text
	std::vector<BlockImageRef> shown;
	for (const ImageAttachment& image : images) {
		auto ref = std::make_shared<BlockImage>();
		ref->name = image.name;
		ref->media_type = image.media_type;
		ref->data = image.data;
		shown.push_back(std::move(ref));
	}
	conversation_.add_user(text, std::move(shown));
	conversation_.activity().begin_turn();
	write(user_message_line(text, images));
	set_state(State::Working);
	if (on_changed) on_changed();
	return true;
}

void AgentSession::interrupt() {
	if (!running()) return;
	write(control_request_line(next_request_id(), Json::object({ { "subtype", "interrupt" } })));
}

void AgentSession::stop() {
	if (!process_) return;
	process_->terminate();
}

void AgentSession::set_model(std::string model) {
	model_ = std::move(model);
	if (running()) write(control_request_line(next_request_id(), Json::object({ { "subtype", "set_model" }, { "model", Json(model_) } })));
	if (on_state) on_state();
}

void AgentSession::set_permission_mode(std::string mode) {
	mode_ = std::move(mode);
	if (running()) write(control_request_line(next_request_id(), Json::object({ { "subtype", "set_permission_mode" }, { "mode", Json(mode_) } })));
	if (on_state) on_state();
}

void AgentSession::answer(size_t index, Block::Answer answer) {
	if (index >= conversation_.size()) return;
	Block& b = conversation_.block(index);
	if (b.kind != Block::Kind::Approval || b.answer != Block::Answer::Pending) return;
	b.answer = answer;
	++b.revision;
	const bool allow = answer == Block::Answer::Allowed || answer == Block::Answer::AlwaysAllowed;
	if (b.tool_name == kAskTool && !allow) {
		write(permission_response_line(b.request_id, false, b.input_json, {}, false,
			"The user skipped the question. Go on with your best judgement; you can ask again later if it still matters."));
	} else {
		write(permission_response_line(b.request_id, allow, b.input_json, b.suggestions_json, answer == Block::Answer::AlwaysAllowed));
	}
	conversation_.activity().permission_answered();
	// still waiting on another one?
	bool waiting = false;
	for (const Block& other : conversation_.blocks()) waiting = waiting || (other.kind == Block::Kind::Approval && other.answer == Block::Answer::Pending);
	set_state(waiting ? State::Waiting : State::Working);
	if (on_changed) on_changed();
}

void AgentSession::answer_questions(size_t index, const std::vector<std::pair<std::string, std::string>>& answers) {
	if (index >= conversation_.size()) return;
	Block& b = conversation_.block(index);
	if (b.kind != Block::Kind::Approval || b.answer != Block::Answer::Pending) return;
	b.answer = Block::Answer::Allowed;
	// what was answered, on the card
	b.result.clear();
	for (const auto& [question, answer] : answers) {
		if (answer.empty()) continue;
		if (!b.result.empty()) b.result += "\n";
		b.result += question + " \xE2\x86\x92 " + answer;
	}
	++b.revision;
	write(question_response_line(b.request_id, b.input_json, answers));
	conversation_.activity().permission_answered();
	bool waiting = false;
	for (const Block& other : conversation_.blocks()) waiting = waiting || (other.kind == Block::Kind::Approval && other.answer == Block::Answer::Pending);
	set_state(waiting ? State::Waiting : State::Working);
	if (on_changed) on_changed();
}

} // namespace ed::claude
