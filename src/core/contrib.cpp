#include "core/contrib.hpp"

#include <algorithm>
#include <cctype>

namespace ed::contrib {

const char* place_key(Place place) {
	switch (place) {
	case Place::Status: return "status";
	case Place::Title: return "title";
	case Place::Sidebar: return "sidebar";
	}
	return "status";
}

bool place_from(std::string_view key, Place& place) {
	if (key == "status") place = Place::Status;
	else if (key == "title") place = Place::Title;
	else if (key == "sidebar") place = Place::Sidebar;
	else return false;
	return true;
}

std::string layout_id(std::string_view owner, std::string_view id) {
	return "contrib." + std::string(owner) + "." + std::string(id);
}

bool valid_key(std::string_view key) {
	if (key.empty() || key.size() > 128) return false;
	return std::all_of(key.begin(), key.end(), [](char c) {
		return std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '_' || c == '-';
	});
}

bool valid_tone(std::string_view tone) {
	static constexpr std::string_view kTones[] = { "", "muted", "dim", "accent", "amber", "red", "emerald", "cyan", "violet" };
	return std::find(std::begin(kTones), std::end(kTones), tone) != std::end(kTones);
}

bool from_json(std::string_view owner, Place place, const Json& json, Item& out, std::string& error) {
	if (!json.is_object()) {
		error = "an item is a JSON object";
		return false;
	}
	Item item;
	item.owner = std::string(owner);
	item.place = place;
	item.id = json["id"].as_string();
	if (!valid_key(item.owner)) {
		error = "a bad owner id \"" + item.owner + "\"";
		return false;
	}
	if (!valid_key(item.id)) {
		error = "a bad item id \"" + item.id + "\" (1..128 of A-Z a-z 0-9 . _ -)";
		return false;
	}
	item.text = json["text"].as_string();
	item.tooltip = json["tooltip"].as_string();
	item.icon = json["icon"].as_string();
	item.command = json["command"].as_string();
	item.args = json["args"];
	item.priority = json["priority"].as_int(0);
	item.align = json["align"].as_string_or("right");
	if (item.align != "left" && item.align != "right") {
		error = "align is \"left\" or \"right\"";
		return false;
	}
	item.tone = json["tone"].as_string();
	if (!valid_tone(item.tone)) {
		error = "an unknown tone \"" + item.tone + "\"";
		return false;
	}
	item.visible = json["visible"].as_bool(true);
	item.title = json["title"].as_string();
	item.panel = json["panel"];
	if (place == Place::Sidebar) {
		if (item.title.empty()) item.title = item.text.empty() ? item.id : item.text;
		if (!item.panel.is_null() && !item.panel.is_object()) {
			error = "a sidebar section's panel is a panel JSON v1 object";
			return false;
		}
	} else if (item.text.empty() && item.icon.empty()) {
		error = "an item needs a text or an icon";
		return false;
	}
	out = std::move(item);
	return true;
}

Json to_json(const Item& item) {
	Json j = Json::object({ { "owner", item.owner }, { "id", item.id }, { "place", place_key(item.place) } });
	if (!item.text.empty()) j.set("text", item.text);
	if (!item.tooltip.empty()) j.set("tooltip", item.tooltip);
	if (!item.icon.empty()) j.set("icon", item.icon);
	if (!item.command.empty()) j.set("command", item.command);
	if (!item.args.is_null()) j.set("args", item.args);
	j.set("priority", item.priority);
	if (item.place == Place::Status) j.set("align", item.align);
	if (!item.tone.empty()) j.set("tone", item.tone);
	j.set("visible", item.visible);
	if (item.place == Place::Sidebar) {
		j.set("title", item.title);
		j.set("layout_id", layout_id(item.owner, item.id));
		if (!item.panel.is_null()) j.set("panel", item.panel);
	}
	return j;
}

bool Registry::set(Item item, std::string* error) {
	if (!valid_key(item.owner) || !valid_key(item.id)) {
		if (error) *error = "a bad owner or item id";
		return false;
	}
	if (!valid_tone(item.tone)) {
		if (error) *error = "an unknown tone \"" + item.tone + "\"";
		return false;
	}
	for (Item& existing : items_) {
		if (existing.owner != item.owner || existing.place != item.place || existing.id != item.id) continue;
		if (existing == item) return true; // nothing changed: nobody told
		item.seq = existing.seq;            // updated in place: it keeps its order
		existing = std::move(item);
		changed();
		return true;
	}
	item.seq = next_seq_++;
	items_.push_back(std::move(item));
	changed();
	return true;
}

bool Registry::remove(std::string_view owner, Place place, std::string_view id) {
	const auto it = std::find_if(items_.begin(), items_.end(), [&](const Item& i) { return i.owner == owner && i.place == place && i.id == id; });
	if (it == items_.end()) return false;
	items_.erase(it);
	changed();
	return true;
}

size_t Registry::remove_owner(std::string_view owner) {
	const size_t n = std::erase_if(items_, [&](const Item& i) { return i.owner == owner; });
	if (n) changed();
	return n;
}

void Registry::clear() {
	if (items_.empty()) return;
	items_.clear();
	changed();
}

const Item* Registry::find(std::string_view owner, Place place, std::string_view id) const {
	for (const Item& i : items_) {
		if (i.owner == owner && i.place == place && i.id == id) return &i;
	}
	return nullptr;
}

const Item* Registry::sidebar_by_layout_id(std::string_view id) const {
	for (const Item& i : items_) {
		if (i.place == Place::Sidebar && layout_id(i.owner, i.id) == id) return &i;
	}
	return nullptr;
}

std::vector<const Item*> Registry::items(Place place) const {
	std::vector<const Item*> out;
	for (const Item& i : items_) {
		if (i.place == place && i.visible) out.push_back(&i);
	}
	std::stable_sort(out.begin(), out.end(), [](const Item* a, const Item* b) {
		if (a->priority != b->priority) return a->priority > b->priority;
		return a->seq < b->seq;
	});
	return out;
}

Json Registry::dump() const {
	Json out = Json::object();
	for (const Place place : { Place::Status, Place::Title, Place::Sidebar }) {
		Json list = Json::array();
		// the hidden ones too (after the shown ones, in the order added)
		std::vector<const Item*> all = items(place);
		for (const Item& i : items_) {
			if (i.place == place && !i.visible) all.push_back(&i);
		}
		for (const Item* i : all) list.push(to_json(*i));
		out.set(place_key(place), std::move(list));
	}
	out.set("revision", static_cast<double>(revision_));
	return out;
}

int Registry::subscribe(std::function<void()> listener) {
	const int id = next_listener_++;
	listeners_[id] = std::move(listener);
	return id;
}

void Registry::unsubscribe(int id) { listeners_.erase(id); }

void Registry::changed() {
	++revision_;
	// a listener may subscribe / unsubscribe while told: a copy is walked
	std::vector<std::function<void()>> now;
	for (const auto& [id, l] : listeners_) now.push_back(l);
	for (const auto& l : now) l();
}

Registry& registry() {
	static Registry r;
	return r;
}

} // namespace ed::contrib
