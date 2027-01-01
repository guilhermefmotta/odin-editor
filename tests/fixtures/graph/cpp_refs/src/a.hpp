#pragma once
#include <string>
#include <vector>
#include <memory>
namespace ed {
class EditorApp;
struct Item { int id = 0, count = 0; std::string name; };
class Timer { public: void tick(int n); };
class Panel {
public:
	Panel(EditorApp& app);
	void add(const Item& it, std::vector<Item> more);
	std::unique_ptr<Timer> make();
	fs::path where();
	Timer::Kind kind();
	void run(int x);
	void stop();
private:
	EditorApp& app_;
	std::vector<Timer*> timers_;
	Item last_;
};
}
