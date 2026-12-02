#include "engine/engine_picker.hpp"

namespace ed::engine {

EnginePicker EnginePicker::make(const std::vector<EngineProfile>& profiles, const std::map<std::string, Detection>& found,
	const std::string& default_id, const std::string& preferred) {
	EnginePicker picker;
	for (const EngineProfile& p : profiles) {
		PickerItem item;
		item.id = p.id;
		item.name = p.name;
		const auto it = found.find(p.id);
		const Detection d = it == found.end() ? Detection{} : it->second;
		item.status = status_line(p, d);
		item.ready = d.state == Detection::State::Ready || d.state == Detection::State::NeedsLogin;
		item.missing = d.state == Detection::State::Missing;
		if (item.missing) item.hint = p.install;
		else if (d.state == Detection::State::NeedsLogin) item.hint = p.login;
		item.is_default = p.id == default_id;
		picker.items_.push_back(std::move(item));
	}
	if (!(!preferred.empty() && picker.select(preferred)) && !picker.select(default_id) && !picker.items_.empty()) picker.selected_ = 0;
	return picker;
}

const PickerItem* EnginePicker::current() const {
	return selected_ >= 0 && selected_ < static_cast<int>(items_.size()) ? &items_[static_cast<size_t>(selected_)] : nullptr;
}

std::string EnginePicker::selected_id() const {
	const PickerItem* item = current();
	return item ? item->id : std::string();
}

bool EnginePicker::select(const std::string& id) {
	for (size_t i = 0; i < items_.size(); ++i) {
		if (items_[i].id == id) {
			selected_ = static_cast<int>(i);
			return true;
		}
	}
	return false;
}

void EnginePicker::select_index(int index) {
	if (index >= 0 && index < static_cast<int>(items_.size())) selected_ = index;
}

void EnginePicker::step(int delta) {
	if (items_.empty()) return;
	const int n = static_cast<int>(items_.size());
	selected_ = ((selected_ < 0 ? 0 : selected_) + delta % n + n) % n;
}

std::string EnginePicker::label(size_t index) const {
	if (index >= items_.size()) return {};
	const PickerItem& item = items_[index];
	if (item.missing) return item.name + "  \xE2\x80\x94";             // "Codex  —": not installed
	if (!item.hint.empty()) return item.name + "  \xE2\x9A\xA0";       // "Codex  ⚠": needs login
	return item.name;
}

} // namespace ed::engine
