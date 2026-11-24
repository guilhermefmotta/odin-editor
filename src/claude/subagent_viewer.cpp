#include "claude/subagent_viewer.hpp"

#include "app/editor_app.hpp"
#include "claude/chat_view.hpp"
#include "core/config.hpp"
#include "core/files.hpp"
#include "core/modal_panel.hpp"
#include "editor/document_manager.hpp"

#include <format>

namespace ed::claude {

namespace {

// subagents/agent-<id>.jsonl, or the one whose .meta.json names the tool call
fs::path find_transcript(const fs::path& dir, const std::string& agent_id, const std::string& tool_use_id) {
	std::error_code error;
	if (!agent_id.empty()) {
		const fs::path p = dir / ("agent-" + agent_id + ".jsonl");
		if (fs::exists(p, error)) return p;
	}
	if (tool_use_id.empty()) return {};
	for (fs::directory_iterator it(dir, error), end; !error && it != end; it.increment(error)) {
		const fs::path p = it->path();
		const std::string name = p.filename().string();
		if (!name.ends_with(".meta.json")) continue;
		std::string text;
		if (!files::read(p, text) || text.find(tool_use_id) == std::string::npos) continue;
		const auto meta = Json::parse(text);
		if (!meta || (*meta)["toolUseId"].as_string() != tool_use_id) continue;
		return dir / (name.substr(0, name.size() - std::string_view(".meta.json").size()) + ".jsonl");
	}
	return {};
}

} // namespace

SubagentViewer::SubagentViewer(EditorApp& app) : app_(app) {}

SubagentViewer::~SubagentViewer() {
	*alive_ = false;
	reload_.cancel();
}

bool SubagentViewer::visible() const { return panel_ && panel_->visible(); }

bool SubagentViewer::build() {
	if (panel_) return true;
	const Rid find = app_.widget("findwidget");
	const Rid overlay = find != R_INVALID_ID ? Rwidget_get_parent(find) : R_INVALID_ID;
	if (overlay == R_INVALID_ID) return false;
	panel_ = std::make_unique<ModalPanel>(overlay, files::generic(app_.ui_dir()), "Agent", "sparkle", "claude.subagent");
	const std::string xml = R"(<VBox Spacing="4" Slot.Fill="1">
		<VBox Spacing="0" Slot.Padding="14,8,14,4">
			<Label Name="sub.title" TextSize="14"/>
			<Label Name="sub.state" Class="dim"/>
		</VBox>
		<Separator/>
		<VBox Name="sub.chat" Slot.Fill="1"/>
	</VBox>)";
	const Rid page = Rwidget_create_from_xml(xml.c_str(), xml.size());
	if (page == R_INVALID_ID) return false;
	Rwidget_add_child(panel_->content(), page);
	Rslot_set_fill(page, 1.0f);
	title_ = find_widget(page, "sub.title");
	state_ = find_widget(page, "sub.state");
	chat_box_ = find_widget(page, "sub.chat");
	chat_ = std::make_unique<ChatView>(Rfont_get_default(), app_.code_font(), app_.config().font_size);
	Rwidget_add_child(chat_box_, chat_->widget());
	Rslot_set_fill(chat_->widget(), 1.0f);
	chat_->set_conversation(&conversation_);
	chat_->set_placeholder("Reading the agent's transcript\xE2\x80\xA6");
	chat_->on_open_path = [this](const std::string& path) { app_.docs().open(fs::path(path)); };
	chat_->on_open_location = [this](const fs::path& path, int line, int column, int, bool) {
		app_.docs().open_at(path, { std::max(0, line - 1), std::max(0, column - 1) });
	};
	panel_->on_close = [this] { reload_.cancel(); };
	return true;
}

void SubagentViewer::open(Target target) {
	if (!build()) return;
	const bool same = target.tool_use_id == target_.tool_use_id && target.agent_id == target_.agent_id && !target.tool_use_id.empty();
	target_ = std::move(target);
	set_text(title_, target_.title.empty() ? std::string("Agent") : target_.title);
	set_text(state_, target_.state);
	if (!same) {
		conversation_.clear();
		loaded_size_ = 0;
		chat_->set_conversation(&conversation_);
	}
	panel_->open();
	load();
	if (target_.live) {
		// while it runs: read again when the file grew (a stat on a worker, one per second)
		reload_.start(1.0, true, [this] { load(); });
	} else {
		reload_.cancel();
	}
}

void SubagentViewer::update_state(const std::string& tool_use_id, const std::string& state, bool live) {
	if (!visible() || tool_use_id != target_.tool_use_id) return;
	set_text(state_, state);
	if (!live && target_.live) {
		target_.live = false;
		reload_.cancel();
		load(); // its last lines
	}
}

void SubagentViewer::load() {
	if (loading_) return;
	loading_ = true;
	const int generation = ++generation_;
	const Target target = target_;
	const uintmax_t known = loaded_size_;
	std::weak_ptr<bool> alive = alive_;
	run_async([this, alive, generation, target, known] {
		const fs::path path = find_transcript(target.dir, target.agent_id, target.tool_use_id);
		std::error_code error;
		const uintmax_t size = path.empty() ? 0 : fs::file_size(path, error);
		std::shared_ptr<Conversation> parsed;
		if (!path.empty() && !error && size != known) {
			std::string text;
			if (files::read(path, text)) {
				parsed = std::make_shared<Conversation>();
				size_t start = 0;
				while (start < text.size()) {
					size_t end = text.find('\n', start);
					if (end == std::string::npos) end = text.size();
					parsed->apply_line(std::string_view(text).substr(start, end - start));
					start = end + 1;
				}
			}
		}
		const bool missing = path.empty();
		post_ui([this, alive, generation, parsed, size, missing] {
			const auto a = alive.lock();
			if (!a || !*a) return;
			loading_ = false;
			if (generation != generation_ || !chat_) return;
			if (missing && conversation_.size() == 0) {
				chat_->set_placeholder("No transcript of this agent on disk (yet).");
				chat_->refresh();
				return;
			}
			if (!parsed) return;
			loaded_size_ = size;
			const bool first = conversation_.size() == 0;
			conversation_ = std::move(*parsed);
			// the same lines parse the same: the blocks already laid out stay, the scroll stays
			if (first) chat_->set_conversation(&conversation_);
			else chat_->refresh();
		});
	});
}

} // namespace ed::claude
