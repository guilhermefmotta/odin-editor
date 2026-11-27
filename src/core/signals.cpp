#include "core/signals.hpp"

#include <vector>

namespace ed::signals {

namespace {
std::map<int, Listener>& listeners() {
	static std::map<int, Listener> l;
	return l;
}
int g_next = 1;
} // namespace

int subscribe(Listener listener) {
	const int id = g_next++;
	listeners()[id] = std::move(listener);
	return id;
}

void unsubscribe(int id) { listeners().erase(id); }

bool wanted() { return !listeners().empty(); }

void emit(const Signal& signal) {
	// a listener may subscribe / unsubscribe while told: a copy is walked
	std::vector<Listener> now;
	for (const auto& [id, l] : listeners()) now.push_back(l);
	for (const Listener& l : now) l(signal);
}

} // namespace ed::signals
