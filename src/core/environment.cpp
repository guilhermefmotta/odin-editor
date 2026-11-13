#include "core/environment.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ed::environment {

namespace fs = std::filesystem;

namespace {

#ifdef _WIN32
constexpr char kSeparator = ';';
#else
constexpr char kSeparator = ':';
#endif

std::string get(const char* name) {
	const char* value = std::getenv(name); // UTF-8 on Windows too (the manifest's code page)
	return value ? value : "";
}

void set(const char* name, const std::string& value) {
#ifdef _WIN32
	_putenv_s(name, value.c_str()); // the CRT and the Win32 block both
#else
	setenv(name, value.c_str(), 1);
#endif
}

std::vector<std::string> split(std::string_view list) {
	std::vector<std::string> parts;
	while (!list.empty()) {
		const size_t at = list.find(kSeparator);
		std::string part(list.substr(0, at));
		if (!part.empty()) parts.push_back(std::move(part));
		list = at == std::string_view::npos ? std::string_view() : list.substr(at + 1);
	}
	return parts;
}

bool same_dir(const std::string& a, const std::string& b) {
#ifdef _WIN32
	return files::same_path(a, b);
#else
	return a == b;
#endif
}

// PATH = first, then what PATH had, then extra: each folder once, only existing extra ones
std::string merge(const std::vector<std::string>& first, const std::vector<std::string>& current, const std::vector<fs::path>& extra) {
	std::vector<std::string> out;
	auto add = [&](const std::string& dir) {
		if (dir.empty()) return;
		if (std::none_of(out.begin(), out.end(), [&](const std::string& d) { return same_dir(d, dir); })) out.push_back(dir);
	};
	for (const auto& d : first) add(d);
	for (const auto& d : current) add(d);
	std::error_code error;
	for (const auto& d : extra) {
		if (fs::is_directory(d, error)) add(fs::path(d).make_preferred().string());
	}
	std::string joined;
	for (const auto& d : out) {
		if (!joined.empty()) joined += kSeparator;
		joined += d;
	}
	return joined;
}

#ifndef _WIN32

// the newest node of nvm (~/.nvm/versions/node/v24.1.0/bin)
fs::path newest_nvm(const fs::path& home) {
	std::error_code error;
	fs::path best;
	std::string best_name;
	for (const auto& entry : fs::directory_iterator(home / ".nvm/versions/node", error)) {
		const std::string name = entry.path().filename().string();
		if (name > best_name) { // v-strings of equal length compare in order often enough; enough for a fallback
			best_name = name;
			best = entry.path() / "bin";
		}
	}
	return best;
}

// The PATH of the user's login shell (rc files of zsh, bash, fish...). Bounded:
// a shell that hangs on an rc file gives up after 3 s and the editor starts anyway.
std::vector<std::string> login_shell_path() {
	std::string shell = get("SHELL");
	if (shell.empty()) shell = "/bin/sh";
	auto result = std::make_shared<std::promise<std::string>>();
	std::future<std::string> future = result->get_future();
	std::thread([shell, result] {
		// markers around the value: rc files may print banners
		const ProcessResult r = Process::run({ shell, "-l", "-c", "printf '\\n<<PATH>>%s<<END>>' \"$PATH\"" }, files::home());
		const size_t start = r.out.find("<<PATH>>"), end = r.out.find("<<END>>");
		result->set_value(start != std::string::npos && end != std::string::npos && end > start ? r.out.substr(start + 8, end - start - 8) : "");
	}).detach();
	if (future.wait_for(std::chrono::seconds(3)) != std::future_status::ready) return {};
	return split(future.get());
}

#endif

void prepare_path() {
	const fs::path home = files::home();
	std::vector<fs::path> extra;
	std::vector<std::string> first;
#ifdef _WIN32
	const std::string appdata = get("APPDATA"), local = get("LOCALAPPDATA"), program_files = get("ProgramFiles");
	extra = { home / ".local" / "bin", home / ".claude" / "local", home / ".bun" / "bin", home / ".cargo" / "bin",
		home / "go" / "bin", home / "scoop" / "shims" };
	if (!appdata.empty()) extra.push_back(fs::path(appdata) / "npm");
	if (!local.empty()) {
		extra.push_back(fs::path(local) / "Programs" / "Git" / "cmd");
		extra.push_back(fs::path(local) / "Microsoft" / "WinGet" / "Links");
		extra.push_back(fs::path(local) / "Volta" / "bin");
	}
	if (!program_files.empty()) {
		extra.push_back(fs::path(program_files) / "Git" / "cmd");
		extra.push_back(fs::path(program_files) / "nodejs");
		extra.push_back(fs::path(program_files) / "LLVM" / "bin");
	}
#else
	// started outside a terminal (no tty on stdin): the PATH of the login shell
	if (!isatty(STDIN_FILENO)) first = login_shell_path();
	extra = { home / ".local/bin", home / ".claude/local", home / ".npm-global/bin", home / ".bun/bin",
		home / ".cargo/bin", home / "go/bin", home / ".volta/bin", "/opt/homebrew/bin", "/opt/homebrew/sbin",
		"/usr/local/bin", "/usr/bin", "/bin", "/usr/sbin", "/sbin" };
	if (fs::path nvm = newest_nvm(home); !nvm.empty()) extra.push_back(nvm);
#endif
	set("PATH", merge(first, split(get("PATH")), extra));
}

#ifdef __APPLE__
void prepare_vulkan() {
	if (!get("RAVEN_VULKAN_LIBRARY").empty()) return;
	const fs::path exe = files::executable_dir();
	const fs::path candidates[] = {
		exe / "../Frameworks/libMoltenVK.dylib", // an .app: Raven finds it on its own
		exe / "libMoltenVK.dylib",               // beside a loose executable
		"/opt/homebrew/opt/molten-vk/lib/libMoltenVK.dylib",
		"/usr/local/opt/molten-vk/lib/libMoltenVK.dylib",
	};
	std::error_code error;
	for (const auto& path : candidates) {
		if (fs::exists(path, error)) {
			if (path != candidates[0]) set("RAVEN_VULKAN_LIBRARY", fs::weakly_canonical(path, error).string());
			return;
		}
	}
}
#endif

} // namespace

void prepare() {
	prepare_path();
#ifdef __APPLE__
	prepare_vulkan();
#endif
}

void fatal(const std::string& message) {
	std::fprintf(stderr, "custom_editor: %s\n", message.c_str());
#ifdef _WIN32
	const int n = MultiByteToWideChar(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), nullptr, 0);
	std::wstring text(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, message.data(), static_cast<int>(message.size()), text.data(), n);
	MessageBoxW(nullptr, text.c_str(), L"Custom Editor", MB_OK | MB_ICONERROR);
#elif defined(__APPLE__)
	if (!isatty(STDERR_FILENO)) {
		std::string escaped;
		for (char c : message) {
			if (c == '"' || c == '\\') escaped += '\\';
			escaped += c;
		}
		Process::run({ "osascript", "-e", "display alert \"Custom Editor\" message \"" + escaped + "\" as critical" }, files::home());
	}
#else
	if (!isatty(STDERR_FILENO) && !Process::which("zenity").empty())
		Process::run({ "zenity", "--error", "--title=Custom Editor", "--text=" + message }, files::home());
#endif
}

} // namespace ed::environment
