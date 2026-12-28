#include "session/view_state.hpp"

#include "core/files.hpp"
#include "core/json.hpp"

#include <algorithm>
#include <system_error>

namespace ed::session {

namespace {

bool blank(std::string_view text) {
	return std::all_of(text.begin(), text.end(), [](char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; });
}

} // namespace

bool ViewState::empty() const {
	return blank(draft) && std::all_of(queued.begin(), queued.end(), [](const std::string& q) { return blank(q); });
}

std::string view_state_json(const ViewState& state) {
	Json queued = Json::array();
	for (const std::string& q : state.queued) {
		if (!blank(q)) queued.push(Json(q));
	}
	Json out = Json::object();
	out.set("draft", Json(state.draft));
	out.set("queued", std::move(queued));
	return out.dump();
}

std::optional<ViewState> parse_view_state(std::string_view text) {
	const std::optional<Json> json = Json::parse(text);
	if (!json || !json->is_object()) return std::nullopt;
	ViewState state;
	state.draft = (*json)["draft"].as_string_or("");
	if (const Json& queued = (*json)["queued"]; queued.is_array()) {
		for (const Json& q : queued.items()) {
			if (q.is_string() && !blank(q.as_string())) state.queued.push_back(q.as_string());
		}
	}
	return state;
}

std::string view_state_composer_text(const ViewState& state) {
	std::string out = blank(state.draft) ? std::string() : state.draft;
	for (const std::string& q : state.queued) {
		if (blank(q)) continue;
		if (!out.empty()) out += "\n\n";
		out += q;
	}
	return out;
}

fs::path view_state_file(const fs::path& config_dir, const std::string& key) {
	if (key.empty() || key.find_first_of("/\\") != std::string::npos || key == "." || key == "..") return {};
	return config_dir / "session-view" / (key + ".json");
}

bool save_view_state(const fs::path& file, const ViewState& state) {
	if (file.empty()) return false;
	std::error_code ec;
	if (state.empty()) {
		fs::remove(file, ec);
		return true;
	}
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, view_state_json(state));
}

std::optional<ViewState> take_view_state(const fs::path& file) {
	if (file.empty()) return std::nullopt;
	std::string text;
	if (!files::read(file, text)) return std::nullopt;
	std::error_code ec;
	fs::remove(file, ec);
	std::optional<ViewState> state = parse_view_state(text);
	if (!state || state->empty()) return std::nullopt;
	return state;
}

} // namespace ed::session
