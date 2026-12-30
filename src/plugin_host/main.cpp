// odin-plugin-host: the runtime of Odin's code plugins (docs/plans/plugins.md G3, docs/plugins.md).
// The editor starts it with stdio pipes and speaks line-delimited JSON-RPC 2.0 with it; every Lua
// plugin runs in a lua_State of its own (plugin_host/lua_plugin). A thread reads stdin into a queue;
// the main thread handles the lines and runs the plugins' timers, so Lua only ever runs here.
// The host ends when stdin closes (the editor went away) or on host.shutdown.
#include "plugin_host/host.hpp"
#include "plugins/host_protocol.hpp"

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

namespace {

std::mutex mutex;
std::condition_variable wake;
std::deque<std::string> lines;
bool input_closed = false;

void read_input() {
	std::string line;
	while (std::getline(std::cin, line)) {
		{
			std::lock_guard<std::mutex> lock(mutex);
			lines.push_back(std::move(line));
		}
		wake.notify_one();
		line.clear();
	}
	{
		std::lock_guard<std::mutex> lock(mutex);
		input_closed = true;
	}
	wake.notify_one();
}

int env_int(const char* name, int fallback) {
	const char* v = std::getenv(name);
	if (!v || !*v) return fallback;
	const int n = std::atoi(v);
	return n > 0 ? n : fallback;
}

} // namespace

int main(int argc, char** argv) {
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--version") == 0) {
			std::printf("odin-plugin-host %s (plugin API %d, Lua 5.4.7)\n", ed::plugin_host::kHostVersion, ed::plugins::kHostApiVersion);
			return 0;
		}
		if (std::strcmp(argv[i], "--help") == 0) {
			std::printf("odin-plugin-host: the runtime of Odin's Lua plugins. Odin starts it; it speaks JSON-RPC on stdin / stdout.\n");
			return 0;
		}
	}
#ifdef _WIN32
	_setmode(_fileno(stdin), _O_BINARY);
	_setmode(_fileno(stdout), _O_BINARY);
#endif
	std::ios::sync_with_stdio(false);
	ed::plugin_host::Host host([](const std::string& line) {
		std::fwrite(line.data(), 1, line.size(), stdout);
		std::fputc('\n', stdout);
		std::fflush(stdout);
	});
	ed::plugin_host::Limits limits;
	limits.time_ms = env_int("ODIN_PLUGIN_TIME_MS", limits.time_ms);
	limits.memory = static_cast<size_t>(env_int("ODIN_PLUGIN_MEMORY_MB", static_cast<int>(limits.memory >> 20))) << 20;
	host.set_default_limits(limits);
	host.announce();

	// the budget is checked from inside Lua; one C call that takes far longer (parsing a huge source)
	// cannot be interrupted, so the process ends and the editor starts it again without that plugin.
	// Counted in steps of its own, not by the clock: a computer that sleeps is not a hung plugin.
	std::thread([&host, limits] {
		constexpr int step_ms = 100;
		const int allowed = (limits.time_ms * 2 + 1000) / step_ms;
		unsigned long long seen = 0;
		for (int steps = 0;;) {
			std::this_thread::sleep_for(std::chrono::milliseconds(step_ms));
			const unsigned long long now = host.slice();
			steps = now != 0 && now == seen ? steps + 1 : 0;
			seen = now;
			if (steps < allowed) continue;
			const std::string line = ed::plugins::rpc_notification("plugin.failed",
				ed::Json::object({ { "plugin", host.slice_plugin() }, { "reason", "time budget exceeded (stuck in one call)" } })).dump();
			std::fwrite(line.data(), 1, line.size(), stdout);
			std::fputc('\n', stdout);
			std::fflush(stdout);
			std::_Exit(ed::plugins::kExitPluginHung);
		}
	}).detach();

	std::thread reader(read_input);
	reader.detach(); // blocked in a read of stdin until the editor closes it; the process ends anyway
	for (;;) {
		std::deque<std::string> batch;
		bool closed = false;
		{
			std::unique_lock<std::mutex> lock(mutex);
			const auto due = host.next_deadline();
			const auto ready = [] { return !lines.empty() || input_closed; };
			if (due == ed::plugin_host::Clock::time_point::max()) wake.wait(lock, ready);
			else wake.wait_until(lock, due, ready);
			batch.swap(lines);
			closed = input_closed;
		}
		for (const std::string& line : batch) {
			host.handle_line(line);
			host.sweep();
			if (host.quitting()) break;
		}
		if (host.quitting()) break;
		host.run_timers(ed::plugin_host::Clock::now());
		host.sweep();
		if (closed && batch.empty()) break;
	}
	std::fflush(stdout);
	// no teardown of the plugins' states (the process ends) and a reader still blocked in getline does not hold the exit
	std::_Exit(0);
}
