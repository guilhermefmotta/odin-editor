// Finding and launching the Chromium-based browser the embedded browser drives (Chrome, Edge,
// Chromium, Brave): app bundles on macOS, Program Files and the registry's App Paths on Windows,
// PATH on Linux. It runs headless with its own profile (<config>/browser-profile, never the user's)
// and DevTools on a free port; nothing is ever downloaded.
#pragma once

#include "core/process.hpp"

#include <condition_variable>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::browser {

namespace fs = std::filesystem;

inline constexpr const char* kChromeDownloadUrl = "https://www.google.com/chrome/";

struct ChromeInfo {
	std::string path; // the executable
	std::string name; // "Google Chrome", "Microsoft Edge", "Chromium", "Brave"
};

// the places a browser is looked for on this system, in order of preference (existing or not)
std::vector<ChromeInfo> chrome_locations();
// `configured` (a path) first when it exists, then ODIN_CHROME, then chrome_locations()
std::optional<ChromeInfo> find_chrome(const std::string& configured = {});

// the command line: headless, DevTools on a free port, its own profile, no first-run screens
std::vector<std::string> chrome_args(const std::string& executable, const fs::path& profile, int width = 1280, int height = 800);
// "DevTools listening on ws://127.0.0.1:PORT/devtools/browser/ID" in the browser's output: the URL
std::string devtools_url_from_output(std::string_view output);
// <profile>/DevToolsActivePort ("PORT\n/devtools/browser/ID\n"): the URL
std::string devtools_url_from_port_file(std::string_view text);

// One headless browser. start() blocks until DevTools answers (off the UI thread); stop() ends it
// and every process it started (its process group / job).
class ChromeProcess {
public:
	ChromeProcess() = default;
	~ChromeProcess();
	ChromeProcess(const ChromeProcess&) = delete;
	ChromeProcess& operator=(const ChromeProcess&) = delete;

	// the browser's DevTools URL, or "" with `error`
	std::string start(const ChromeInfo& chrome, const fs::path& profile, std::string& error, int timeout_ms = 20000);
	void stop();
	bool running() const;
	const fs::path& profile() const { return profile_; }

private:
	struct Shared {
		std::mutex mutex;
		std::condition_variable cv;
		std::string output;
		bool exited = false;
	};
	std::shared_ptr<Shared> shared_;
	std::unique_ptr<Process> process_;
	fs::path profile_;
};

} // namespace ed::browser
