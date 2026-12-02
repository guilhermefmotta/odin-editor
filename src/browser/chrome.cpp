#include "browser/chrome.hpp"
#include "core/brand.hpp"

#include "core/files.hpp"

#include <chrono>
#include <cstdlib>
#include <thread>

#ifdef _WIN32
#include <windows.h>
#endif

namespace ed::browser {

namespace {

bool is_file(const std::string& path) {
	std::error_code ec;
	return !path.empty() && fs::is_regular_file(fs::path(path), ec);
}

#ifdef _WIN32
std::string from_wide(const std::wstring& w) {
	if (w.empty()) return {};
	const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
	std::string out(static_cast<size_t>(n), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
	return out;
}
// HKLM / HKCU \SOFTWARE\Microsoft\Windows\CurrentVersion\App Paths\<exe> (default value)
std::string app_path(const wchar_t* exe) {
	const std::wstring key = std::wstring(L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\") + exe;
	for (HKEY root : { HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE }) {
		wchar_t buffer[MAX_PATH * 2];
		DWORD size = sizeof(buffer);
		if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, buffer, &size) == ERROR_SUCCESS) return from_wide(buffer);
	}
	return {};
}
std::string env_dir(const char* name) {
	const char* v = std::getenv(name);
	return v ? std::string(v) : std::string();
}
#endif

} // namespace

std::vector<ChromeInfo> chrome_locations() {
	std::vector<ChromeInfo> out;
#if defined(__APPLE__)
	const std::string home = files::generic(files::home());
	const std::pair<const char*, const char*> bundles[] = {
		{ "Google Chrome", "Google Chrome.app/Contents/MacOS/Google Chrome" },
		{ "Chromium", "Chromium.app/Contents/MacOS/Chromium" },
		{ "Microsoft Edge", "Microsoft Edge.app/Contents/MacOS/Microsoft Edge" },
		{ "Brave", "Brave Browser.app/Contents/MacOS/Brave Browser" },
		{ "Google Chrome Canary", "Google Chrome Canary.app/Contents/MacOS/Google Chrome Canary" },
	};
	for (const auto& [name, rel] : bundles) {
		out.push_back({ std::string("/Applications/") + rel, name });
		out.push_back({ home + "/Applications/" + rel, name });
	}
#elif defined(_WIN32)
	const std::pair<const wchar_t*, const char*> registered[] = { { L"chrome.exe", "Google Chrome" }, { L"msedge.exe", "Microsoft Edge" },
		{ L"brave.exe", "Brave" } };
	for (const auto& [exe, name] : registered) {
		if (std::string p = app_path(exe); !p.empty()) out.push_back({ p, name });
	}
	const std::pair<const char*, const char*> rel[] = {
		{ "Google Chrome", "\\Google\\Chrome\\Application\\chrome.exe" },
		{ "Microsoft Edge", "\\Microsoft\\Edge\\Application\\msedge.exe" },
		{ "Brave", "\\BraveSoftware\\Brave-Browser\\Application\\brave.exe" },
		{ "Chromium", "\\Chromium\\Application\\chrome.exe" },
	};
	for (const char* base : { "PROGRAMFILES", "PROGRAMFILES(X86)", "LOCALAPPDATA" }) {
		const std::string dir = env_dir(base);
		if (dir.empty()) continue;
		for (const auto& [name, r] : rel) out.push_back({ dir + r, name });
	}
#else
	const std::pair<const char*, const char*> programs[] = {
		{ "google-chrome", "Google Chrome" }, { "google-chrome-stable", "Google Chrome" }, { "chromium", "Chromium" },
		{ "chromium-browser", "Chromium" }, { "microsoft-edge", "Microsoft Edge" }, { "microsoft-edge-stable", "Microsoft Edge" },
		{ "brave-browser", "Brave" }, { "brave", "Brave" },
	};
	for (const auto& [program, name] : programs) {
		if (std::string p = Process::which(program); !p.empty()) out.push_back({ p, name });
	}
	for (const char* p : { "/usr/bin/google-chrome", "/opt/google/chrome/chrome", "/usr/bin/chromium", "/snap/bin/chromium" })
		out.push_back({ p, "Chromium" });
#endif
	return out;
}

std::optional<ChromeInfo> find_chrome(const std::string& configured) {
	if (is_file(configured)) return ChromeInfo{ configured, fs::path(configured).stem().string() };
	if (const char* env = brand::env("CHROME"); env && is_file(env)) return ChromeInfo{ env, "Chrome" };
	for (ChromeInfo& c : chrome_locations())
		if (is_file(c.path)) return c;
	return std::nullopt;
}

std::vector<std::string> chrome_args(const std::string& executable, const fs::path& profile, int width, int height) {
	return { executable, "--headless=new", "--remote-debugging-port=0", "--remote-debugging-address=127.0.0.1",
		"--user-data-dir=" + files::generic(profile), "--no-first-run", "--no-default-browser-check", "--disable-sync",
		"--disable-extensions", "--disable-component-update", "--disable-background-timer-throttling", "--mute-audio",
		"--password-store=basic", "--use-mock-keychain", "--window-size=" + std::to_string(width) + "," + std::to_string(height), "about:blank" };
}

std::string devtools_url_from_output(std::string_view output) {
	constexpr std::string_view kMarker = "DevTools listening on ";
	const size_t at = output.find(kMarker);
	if (at == std::string_view::npos) return {};
	const size_t start = at + kMarker.size();
	size_t end = start;
	while (end < output.size() && output[end] != '\n' && output[end] != '\r' && output[end] != ' ') ++end;
	if (end == output.size()) return {}; // the line is not complete yet
	const std::string url(output.substr(start, end - start));
	return url.starts_with("ws://") ? url : std::string();
}

std::string devtools_url_from_port_file(std::string_view text) {
	const size_t nl = text.find('\n');
	if (nl == std::string_view::npos) return {};
	const int port = std::atoi(std::string(text.substr(0, nl)).c_str());
	std::string_view path = text.substr(nl + 1);
	while (!path.empty() && (path.back() == '\n' || path.back() == '\r' || path.back() == ' ')) path.remove_suffix(1);
	if (port <= 0 || port > 65535 || !path.starts_with("/devtools/")) return {};
	return "ws://127.0.0.1:" + std::to_string(port) + std::string(path);
}

ChromeProcess::~ChromeProcess() { stop(); }

std::string ChromeProcess::start(const ChromeInfo& chrome, const fs::path& profile, std::string& error, int timeout_ms) {
	stop();
	profile_ = profile;
	std::error_code ec;
	fs::create_directories(profile, ec);
	fs::remove(profile / "DevToolsActivePort", ec); // a stale one from a browser that crashed
	shared_ = std::make_shared<Shared>();
	auto shared = shared_;
	process_ = Process::spawn_tree(chrome_args(chrome.path, profile), files::home(),
		[shared](std::string_view chunk) {
			std::lock_guard lock(shared->mutex);
			if (shared->output.size() < 64 * 1024) shared->output.append(chunk);
			shared->cv.notify_all();
		},
		[shared](int) {
			std::lock_guard lock(shared->mutex);
			shared->exited = true;
			shared->cv.notify_all();
		});
	if (!process_) {
		error = "cannot start " + chrome.path;
		return {};
	}
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
	for (;;) {
		{
			std::unique_lock lock(shared->mutex);
			if (std::string url = devtools_url_from_output(shared->output); !url.empty()) return url;
			if (shared->exited) {
				error = chrome.name + " exited before DevTools was ready";
				if (!shared->output.empty()) error += ": " + shared->output.substr(0, 400);
				break;
			}
			shared->cv.wait_for(lock, std::chrono::milliseconds(100));
		}
		std::string text;
		if (files::read(profile / "DevToolsActivePort", text)) {
			if (std::string url = devtools_url_from_port_file(text); !url.empty()) return url;
		}
		if (std::chrono::steady_clock::now() > deadline) {
			error = chrome.name + " did not open DevTools in time";
			break;
		}
	}
	stop();
	return {};
}

void ChromeProcess::stop() {
	if (!process_) return;
	process_->terminate();
	// the process (and the whole tree: the pipe closes with its last member) goes; then joined
	if (shared_) {
		std::unique_lock lock(shared_->mutex);
		shared_->cv.wait_for(lock, std::chrono::seconds(5), [this] { return shared_->exited; });
	}
	process_.reset();
}

bool ChromeProcess::running() const { return process_ && process_->running(); }

} // namespace ed::browser
