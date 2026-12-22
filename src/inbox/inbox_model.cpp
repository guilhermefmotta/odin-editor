#include "inbox/inbox_model.hpp"

#include "core/files.hpp"

#include <algorithm>

namespace ed::inbox {

int rank(const std::string& kind) {
	if (kind == "approval" || kind == "permission" || kind == "question") return 0;
	if (kind == "draft") return 1;
	if (kind == "stalled" || kind == "conflict" || kind == "pipeline" || kind == "paused") return 2;
	if (kind == "waiting" || kind == "review") return 3;
	return 4; // result
}

std::string kind_label(const std::string& kind) {
	if (kind == "approval") return "approve";
	if (kind == "permission") return "permission";
	if (kind == "question") return "question";
	if (kind == "draft") return "draft";
	if (kind == "stalled") return "stalled";
	if (kind == "paused") return "paused";
	if (kind == "conflict") return "conflicts";
	if (kind == "pipeline") return "pipeline";
	if (kind == "waiting") return "waiting";
	if (kind == "review") return "review";
	if (kind == "result") return "done";
	return kind;
}

Json to_json(const Item& it) {
	Json j = Json::object({ { "id", it.id }, { "kind", it.kind }, { "title", it.title }, { "body", it.body }, { "session", it.session },
		{ "who", it.who }, { "emoji", it.emoji }, { "mascot", it.mascot }, { "color", it.color }, { "dir", it.dir }, { "time", it.time } });
	if (!it.data.is_null()) j.set("data", it.data);
	if (!it.workspace.empty()) j.set("workspace", Json(it.workspace));
	return j;
}

bool from_json(const Json& j, Item& it) {
	it.id = j["id"].as_string();
	it.kind = j["kind"].as_string();
	if (it.id.empty() || it.kind.empty()) return false;
	it.title = j["title"].as_string();
	it.body = j["body"].as_string();
	it.session = j["session"].as_string();
	it.who = j["who"].as_string();
	it.emoji = j["emoji"].as_string();
	it.mascot = j["mascot"].as_string();
	it.color = j["color"].as_string();
	it.dir = j["dir"].as_string();
	it.workspace = j["workspace"].as_string();
	it.time = static_cast<int64_t>(j["time"].as_number(0));
	it.data = j["data"];
	return true;
}

bool Store::load(const fs::path& file) {
	items_.clear();
	dismissed_.clear();
	dismissed_at_.clear();
	std::string text;
	if (!files::read(file, text)) return false;
	const auto json = Json::parse(text);
	if (!json) return false;
	for (const Json& j : (*json)["items"].items()) {
		Item it;
		if (!from_json(j, it)) continue;
		it.kept = true;
		items_.push_back(std::move(it));
	}
	for (const Json& d : (*json)["dismissed"].items()) {
		const std::string id = d["id"].as_string();
		if (id.empty()) continue;
		dismissed_.insert(id);
		dismissed_at_.emplace_back(id, static_cast<int64_t>(d["time"].as_number(0)));
	}
	return true;
}

bool Store::save(const fs::path& file) const {
	Json items = Json::array();
	for (const Item& it : items_) items.push(to_json(it));
	Json dismissed = Json::array();
	for (const auto& [id, time] : dismissed_at_) dismissed.push(Json::object({ { "id", id }, { "time", time } }));
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, Json::object({ { "items", std::move(items) }, { "dismissed", std::move(dismissed) } }).dump() + "\n");
}

bool Store::add(Item item) {
	if (item.id.empty() || dismissed_.count(item.id)) return false;
	item.kept = true;
	for (Item& it : items_) {
		if (it.id == item.id) {
			it = std::move(item);
			return true;
		}
	}
	items_.push_back(std::move(item));
	return true;
}

bool Store::remove(const std::string& id) {
	const size_t before = items_.size();
	std::erase_if(items_, [&](const Item& it) { return it.id == id; });
	return items_.size() != before;
}

const Item* Store::find(const std::string& id) const {
	for (const Item& it : items_) {
		if (it.id == id) return &it;
	}
	return nullptr;
}

void Store::dismiss(const std::string& id, int64_t now) {
	remove(id);
	if (dismissed_.insert(id).second) dismissed_at_.emplace_back(id, now);
}

void Store::prune(int64_t now, size_t max_items, int64_t max_age) {
	if (items_.size() > max_items) {
		std::sort(items_.begin(), items_.end(), [](const Item& a, const Item& b) { return a.time > b.time; });
		items_.resize(max_items);
	}
	std::erase_if(dismissed_at_, [&](const auto& d) {
		if (now - d.second <= max_age) return false;
		dismissed_.erase(d.first);
		return true;
	});
	while (dismissed_at_.size() > 1000) {
		dismissed_.erase(dismissed_at_.front().first);
		dismissed_at_.erase(dismissed_at_.begin());
	}
}

void sort_items(std::vector<Item>& items) {
	std::stable_sort(items.begin(), items.end(), [](const Item& a, const Item& b) {
		const int ra = rank(a.kind), rb = rank(b.kind);
		if (ra != rb) return ra < rb;
		return a.time > b.time;
	});
}

} // namespace ed::inbox
