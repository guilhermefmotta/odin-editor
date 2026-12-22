// Finding and launching the Chromium-based browser the embedded browser drives (Chrome, Edge,
// Chromium, Brave): app bundles on macOS, Program Files and the registry's App Paths on Windows,
// PATH on Linux. It runs headless with its own profile (<config>/browser-profile, never the user's)
// and DevTools on a free port; nothing is ever downloaded.
#pragma once

#include "core/json.hpp"
#include "core/process.hpp"

#include <atomic>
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

// the command line: headless, DevTools on a free port, its own profile, no first-run screens;
// `scale` (> 0) the device pixels per CSS pixel it renders with: the screen's, so its frames have
// the screen's pixels (without it headless Chrome sends 1x frames, stretched on a Retina screen)
// (also --disable-blink-features=AutomationControlled: navigator.webdriver is false, as in a
// browser a person uses; `languages` (the system's, best first) give --lang and --accept-lang)
std::vector<std::string> chrome_args(const std::string& executable, const fs::path& profile, int width = 1280, int height = 800, float scale = 0,
	const std::vector<std::string>& languages = {});
// "--force-device-scale-factor=1.25" (no trailing zeros: "2", "1.5")
std::string scale_flag(float scale);
// "DevTools listening on ws://127.0.0.1:PORT/devtools/browser/ID" in the browser's output: the URL
std::string devtools_url_from_output(std::string_view output);
// <profile>/DevToolsActivePort ("PORT\n/devtools/browser/ID\n"): the URL
std::string devtools_url_from_port_file(std::string_view text);

// --- Looking like the browser it is ---------------------------------------------------------
// Headless Chrome says so: "HeadlessChrome/131.0.0.0" in its user agent (and, before ~M130, a
// "HeadlessChrome" brand in its client hints). Sites behind a bot check (Cloudflare's "Just a
// moment...") then ask again and again. Every page, frame and worker gets the user agent of the
// same browser with a window instead (Emulation / Network.setUserAgentOverride): the same version,
// the same platform, only "Headless" gone.

// "... HeadlessChrome/131.0.0.0 Safari/537.36" -> "... Chrome/131.0.0.0 Safari/537.36"
std::string headful_user_agent(std::string_view user_agent);
// the brand a Chromium browser puts first: "Google Chrome", "Microsoft Edge", "Brave", "" (Chromium)
std::string browser_brand(std::string_view name, std::string_view user_agent);
// the client hints' brand list as Chromium builds it for `major` (its GREASE brand, version and
// order follow from the major version): [{brand, version}]; `full` the full versions
// (fullVersionList: "131.0.6778.86", the GREASE one "24.0.0.0")
Json grease_brands(std::string_view brand, int major, std::string_view full_version, bool full);
// "en-BR,en,pt-BR,pt": the languages, each region's language after it when missing (as Chrome
// expands them); "" for none
std::string accept_languages(const std::vector<std::string>& languages);
// The params of Emulation.setUserAgentOverride / Network.setUserAgentOverride.
// `version`: Browser.getVersion's reply ({product: "HeadlessChrome/131.0.6778.86", userAgent});
// `hints`: navigator.userAgentData.getHighEntropyValues(...) read from the browser itself (its
// platform version, architecture, brands), null when it could not be read (then made up from
// the user agent); `name`: ChromeInfo::name. Brands naming Headless are replaced.
Json user_agent_override(const Json& version, const Json& hints, std::string_view name, const std::vector<std::string>& languages);

// One headless browser. start() blocks until DevTools answers (off the UI thread); stop() ends it
// and every process it started (its process group / job).
class ChromeProcess {
public:
	ChromeProcess() = default;
	~ChromeProcess();
	ChromeProcess(const ChromeProcess&) = delete;
	ChromeProcess& operator=(const ChromeProcess&) = delete;

	// the browser's DevTools URL, or "" with `error`
	std::string start(const ChromeInfo& chrome, const fs::path& profile, std::string& error, float scale = 0, int timeout_ms = 45000); // a first launch on Windows (a new profile, the antivirus) can take 20 s and more
	// ends the tree and waits for it: `grace_ms` to end by itself (Browser.close was sent), then
	// SIGTERM, then SIGKILL (Windows: the job is terminated at once)
	void stop(int grace_ms = 0);
	// the same on a thread of its own: returns at once (the UI thread never waits for a browser
	// to go); the profile is removed afterwards when `remove_profile` (a temporary one)
	void stop_later(int grace_ms = 800);
	// the browsers stop_later() is ending, waited for (at exit); false when one is still there
	static bool wait_stopped(int timeout_ms);
	bool running() const;
	const fs::path& profile() const { return profile_; }
	bool remove_profile = false;
	// the system's languages (chrome_args: --lang, --accept-lang), set before start()
	std::vector<std::string> languages;
	// any thread: a start() under way gives up (the editor is closing)
	void cancel() { cancelled_ = true; }
	bool cancelled() const { return cancelled_; }

	// POSIX: a headless browser left holding `profile` by an editor that crashed (its parent is
	// gone) is ended; true when there was one
	static bool reap_orphan(const fs::path& profile);

private:
	struct Shared {
		std::mutex mutex;
		std::condition_variable cv;
		std::string output;
		bool exited = false;
	};
	static void end_tree(Process& process, Shared& shared, int grace_ms);
	std::shared_ptr<Shared> shared_;
	std::unique_ptr<Process> process_;
	fs::path profile_;
	std::atomic<bool> cancelled_{ false };
};

} // namespace ed::browser
