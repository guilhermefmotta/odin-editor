#include "a.hpp"
namespace ed {
Panel::Panel(EditorApp& app) : app_(app) {}
void Panel::add(const Item& it, std::vector<Item> more) { last_ = it; run(1); }
std::unique_ptr<Timer> Panel::make() { auto t = std::make_unique<Timer>(); t->tick(2); return t; }
void Panel::run(int x) { if (x) run(x - 1); stop(); }
void Panel::stop() { Timer t; t.tick(1); helper(); }
static void helper() {}
}
