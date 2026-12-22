#include "browser/chrome.hpp"
#include "core/brand.hpp"

#include "core/files.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iterator>
#include <thread>

#ifndef _WIN32
#include <csignal>
#include <unistd.h>
#ifdef __APPLE__
#include <libproc.h>
#endif
#endif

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

std::string scale_flag(float scale) {
	char text[32];
	std::snprintf(text, sizeof text, "%.3f", static_cast<double>(scale));
	std::string value = text;
	while (value.ends_with('0')) value.pop_back();
	if (value.ends_with('.')) value.pop_back();
	return "--force-device-scale-factor=" + value;
}

std::vector<std::string> chrome_args(const std::string& executable, const fs::path& profile, int width, int height, float scale,
	const std::vector<std::string>& languages) {
	std::vector<std::string> args = { executable, "--headless=new", "--remote-debugging-port=0", "--remote-debugging-address=127.0.0.1",
		"--user-data-dir=" + files::generic(profile), "--no-first-run", "--no-default-browser-check", "--disable-sync",
		"--disable-extensions", "--disable-component-update", "--disable-background-timer-throttling", "--mute-audio",
		"--password-store=basic", "--use-mock-keychain", "--window-size=" + std::to_string(width) + "," + std::to_string(height),
		// navigator.webdriver false (bot checks look at it first)
		"--disable-blink-features=AutomationControlled" };
	if (scale > 0) args.push_back(scale_flag(scale));
	if (const std::string accept = accept_languages(languages); !accept.empty()) {
		args.push_back("--lang=" + languages.front());
		args.push_back("--accept-lang=" + accept);
	}
	args.push_back("about:blank");
	return args;
}

std::string headful_user_agent(std::string_view user_agent) {
	std::string out(user_agent);
	for (size_t at; (at = out.find("HeadlessChrome")) != std::string::npos;) out.replace(at, 14, "Chrome");
	for (size_t at; (at = out.find("Headless")) != std::string::npos;) out.erase(at, 8); // "HeadlessEdg/", "HeadlessShell"
	return out;
}

std::string browser_brand(std::string_view name, std::string_view user_agent) {
	if (name.find("Edge") != std::string_view::npos || user_agent.find(" Edg/") != std::string_view::npos) return "Microsoft Edge";
	if (name.find("Brave") != std::string_view::npos) return "Brave";
	if (name.find("Chromium") != std::string_view::npos) return {};
	return "Google Chrome";
}

Json grease_brands(std::string_view brand, int major, std::string_view full_version, bool full) {
	// components/embedder_support/user_agent_utils.cc: GetGreasedUserAgentBrandVersion and
	// GenerateBrandVersionList (the "updated" algorithm Chrome has used since M103)
	static const char* kChars[] = { " ", "(", ":", "-", ".", "/", ")", ";", "=", "?", "_" };
	static const char* kVersions[] = { "8", "99", "24" };
	constexpr int kChar = static_cast<int>(std::size(kChars));
	const int seed = major < 0 ? 0 : major;
	const std::string grease = std::string("Not") + kChars[seed % kChar] + "A" + kChars[(seed + 1) % kChar] + "Brand";
	std::string grease_version = kVersions[seed % 3];
	if (full) grease_version += ".0.0.0";
	const std::string version = full ? std::string(full_version) : std::to_string(major);
	auto entry = [](const std::string& b, const std::string& v) { return Json::object({ { "brand", b }, { "version", v } }); };
	std::vector<Json> list;
	if (brand.empty()) {
		static const int kOrders2[2][2] = { { 0, 1 }, { 1, 0 } };
		const int* order = kOrders2[seed % 2];
		list.resize(2);
		list[static_cast<size_t>(order[0])] = entry(grease, grease_version);
		list[static_cast<size_t>(order[1])] = entry("Chromium", version);
	} else {
		static const int kOrders3[6][3] = { { 0, 1, 2 }, { 0, 2, 1 }, { 1, 0, 2 }, { 1, 2, 0 }, { 2, 0, 1 }, { 2, 1, 0 } };
		const int* order = kOrders3[seed % 6];
		list.resize(3);
		list[static_cast<size_t>(order[0])] = entry(grease, grease_version);
		list[static_cast<size_t>(order[1])] = entry("Chromium", version);
		list[static_cast<size_t>(order[2])] = entry(std::string(brand), version);
	}
	Json out = Json::array();
	for (Json& e : list) out.push(std::move(e));
	return out;
}

std::string accept_languages(const std::vector<std::string>& languages) {
	std::vector<std::string> out;
	auto add = [&out](const std::string& l) {
		if (!l.empty() && std::find(out.begin(), out.end(), l) == out.end()) out.push_back(l);
	};
	for (size_t i = 0; i < languages.size(); ++i) {
		std::string l = languages[i];
		std::replace(l.begin(), l.end(), '_', '-');
		if (const size_t dot = l.find_first_of(".@"); dot != std::string::npos) l.resize(dot); // "pt_BR.UTF-8"
		if (l.empty() || l == "C" || l == "POSIX") continue;
		add(l);
		const size_t dash = l.find('-');
		if (dash == std::string::npos) continue;
		const std::string base = l.substr(0, dash);
		// "en" right after "en-US" unless a later entry is "en" itself (it keeps its own place)
		bool later = false;
		for (size_t j = i + 1; j < languages.size(); ++j) later = later || languages[j] == base;
		if (!later) add(base);
	}
	std::string text;
	for (const std::string& l : out) text += (text.empty() ? "" : ",") + l;
	return text;
}

Json user_agent_override(const Json& version, const Json& hints, std::string_view name, const std::vector<std::string>& languages) {
	const std::string raw = version["userAgent"].as_string();
	const std::string ua = headful_user_agent(raw);
	// "HeadlessChrome/131.0.6778.86", "Chrome/131.0.6778.86", "Edg/131.0.2903.70"
	std::string full = version["product"].as_string();
	if (const size_t slash = full.find('/'); slash != std::string::npos) full = full.substr(slash + 1);
	if (full.empty() || !std::isdigit(static_cast<unsigned char>(full.front()))) full = "0.0.0.0";
	const int major = std::atoi(full.c_str());
	const std::string brand = browser_brand(name, raw);
	auto headless = [](const Json& list) {
		if (!list.is_array() || list.size() == 0) return true;
		for (const Json& b : list.items())
			if (b["brand"].as_string().find("Headless") != std::string::npos) return true;
		return false;
	};
	Json meta = Json::object();
	const bool read = hints.is_object() && hints["platform"].is_string();
	meta.set("brands", read && !headless(hints["brands"]) ? hints["brands"] : grease_brands(brand, major, full, false));
	meta.set("fullVersionList", read && !headless(hints["fullVersionList"]) ? hints["fullVersionList"] : grease_brands(brand, major, full, true));
	meta.set("fullVersion", full);
	if (read) {
		meta.set("platform", hints["platform"].as_string());
		meta.set("platformVersion", hints["platformVersion"].as_string());
		meta.set("architecture", hints["architecture"].as_string());
		meta.set("model", hints["model"].as_string());
		meta.set("mobile", hints["mobile"].as_bool(false));
		meta.set("bitness", hints["bitness"].as_string_or("64"));
		meta.set("wow64", hints["wow64"].as_bool(false));
	} else {
		// made up from the user agent: what Chrome reports on that system (the OS version unknown)
		const bool mac = raw.find("Macintosh") != std::string::npos, windows = raw.find("Windows") != std::string::npos;
		meta.set("platform", mac ? "macOS" : windows ? "Windows" : "Linux");
		meta.set("platformVersion", "");
		meta.set("architecture", raw.find("aarch64") != std::string::npos || raw.find("arm") != std::string::npos ? "arm" : "x86");
		meta.set("model", "");
		meta.set("mobile", false);
		meta.set("bitness", "64");
		meta.set("wow64", false);
	}
	Json out = Json::object({ { "userAgent", ua } });
	if (const std::string accept = accept_languages(languages); !accept.empty()) out.set("acceptLanguage", accept);
	out.set("userAgentMetadata", std::move(meta));
	return out;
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

std::string ChromeProcess::start(const ChromeInfo& chrome, const fs::path& profile, std::string& error, float scale, int timeout_ms) {
	stop();
	if (cancelled_) {
		error = "cancelled";
		return {};
	}
	profile_ = profile;
	std::error_code ec;
	fs::create_directories(profile, ec);
	reap_orphan(profile); // left by an editor that crashed: it would hold the profile (and a core)
	fs::remove(profile / "DevToolsActivePort", ec); // a stale one from a browser that crashed
	shared_ = std::make_shared<Shared>();
	auto shared = shared_;
	process_ = Process::spawn_tree(chrome_args(chrome.path, profile, 1280, 800, scale, languages), files::home(),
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
		if (cancelled_) {
			error = "cancelled";
			break;
		}
	}
	stop();
	return {};
}

void ChromeProcess::end_tree(Process& process, Shared& shared, int grace_ms) {
	auto wait = [&shared](int ms) {
		std::unique_lock lock(shared.mutex);
		return shared.cv.wait_for(lock, std::chrono::milliseconds(ms), [&shared] { return shared.exited; });
	};
	if (grace_ms > 0 && wait(grace_ms)) return; // it closed by itself (Browser.close)
	process.terminate();
	if (wait(1500)) return;
	process.kill(); // a member of the tree ignored SIGTERM
	wait(3000);
}

void ChromeProcess::stop(int grace_ms) {
	if (!process_) return;
	if (shared_) end_tree(*process_, *shared_, grace_ms);
	else process_->kill();
	// (the reader is joined: the pipe closed with the last member of the tree)
	process_.reset();
	if (remove_profile) {
		std::error_code ec;
		fs::remove_all(profile_, ec);
	}
}

namespace {
struct Reapers {
	std::mutex mutex;
	std::condition_variable cv;
	int running = 0;
};
// never destroyed: a reaper may still run while the program's statics go
Reapers& reapers() {
	static auto* r = new Reapers;
	return *r;
}
} // namespace

void ChromeProcess::stop_later(int grace_ms) {
	if (!process_) return;
	std::shared_ptr<Process> process(std::move(process_));
	auto shared = shared_ ? shared_ : std::make_shared<Shared>();
	const fs::path remove = remove_profile ? profile_ : fs::path();
	{
		std::lock_guard lock(reapers().mutex);
		++reapers().running;
	}
	std::thread([process = std::move(process), shared, remove, grace_ms]() mutable {
		end_tree(*process, *shared, grace_ms);
		process.reset();
		if (!remove.empty()) {
			std::error_code ec;
			fs::remove_all(remove, ec);
		}
		std::lock_guard lock(reapers().mutex);
		--reapers().running;
		reapers().cv.notify_all();
	}).detach();
}

bool ChromeProcess::wait_stopped(int timeout_ms) {
	std::unique_lock lock(reapers().mutex);
	return reapers().cv.wait_for(lock, std::chrono::milliseconds(timeout_ms), [] { return reapers().running == 0; });
}

bool ChromeProcess::running() const { return process_ && process_->running(); }

bool ChromeProcess::reap_orphan(const fs::path& profile) {
#ifdef _WIN32
	(void)profile; // the job of the editor that started it ended it with that editor (KILL_ON_JOB_CLOSE)
	return false;
#else
	// <profile>/SingletonLock -> "host-pid" (a symbolic link Chrome keeps while it runs)
	std::error_code ec;
	const fs::path lock = profile / "SingletonLock";
	const std::string target = fs::read_symlink(lock, ec).string();
	if (ec || target.empty()) return false;
	const size_t dash = target.rfind('-');
	if (dash == std::string::npos) return false;
	char host[256] = {};
	if (gethostname(host, sizeof host - 1) != 0 || target.substr(0, dash) != host) return false;
	const pid_t pid = static_cast<pid_t>(std::atoi(target.c_str() + dash + 1));
	if (pid <= 1 || ::kill(pid, 0) != 0) return false;
	// an editor holds it (another window): its browser, not an orphan
	pid_t parent = -1;
#ifdef __APPLE__
	struct proc_bsdinfo info {};
	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof info) == static_cast<int>(sizeof info)) parent = static_cast<pid_t>(info.pbi_ppid);
#else
	std::string stat;
	if (files::read(fs::path("/proc") / std::to_string(pid) / "stat", stat)) {
		const size_t close = stat.rfind(')');
		if (close != std::string::npos) std::sscanf(stat.c_str() + close + 1, " %*c %d", &parent);
	}
#endif
	if (parent != 1) return false;
	::kill(getpgid(pid) == pid ? -pid : pid, SIGKILL);
	for (int i = 0; i < 50 && ::kill(pid, 0) == 0; ++i) std::this_thread::sleep_for(std::chrono::milliseconds(20));
	fs::remove(lock, ec);
	return true;
#endif
}

} // namespace ed::browser
