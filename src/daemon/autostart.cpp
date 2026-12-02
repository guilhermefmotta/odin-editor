#include "daemon/autostart.hpp"
#include "core/brand.hpp"

#include "core/files.hpp"
#include "core/process.hpp"

#include <cstdlib>
#include <format>

#ifndef _WIN32
#include <unistd.h>
#endif

namespace ed::autostart {

namespace {

std::string xml(std::string_view s) {
	std::string out;
	for (char c : s) {
		if (c == '&') out += "&amp;";
		else if (c == '<') out += "&lt;";
		else if (c == '>') out += "&gt;";
		else if (c == '"') out += "&quot;";
		else out += c;
	}
	return out;
}

std::string override_dir() {
	const char* d = brand::env(kDirEnv);
	return d ? std::string(d) : std::string();
}

std::string run_error(const ProcessResult& r, const std::string& what) {
	if (!r.started) return what + ": could not run it";
	std::string e = r.err.empty() ? r.out : r.err;
	while (!e.empty() && (e.back() == '\n' || e.back() == '\r')) e.pop_back();
	return std::format("{} (exit {}){}", what, r.exit_code, e.empty() ? std::string() : ": " + e);
}

#if defined(__APPLE__)
std::string gui_domain() { return std::format("gui/{}", static_cast<unsigned long>(::getuid())); }
#endif

} // namespace

std::string launch_agent_plist(const std::string& exe, const std::string& log) {
	return std::format(R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
	<key>Label</key>
	<string>{}</string>
	<key>ProgramArguments</key>
	<array>
		<string>{}</string>
		<string>--daemon</string>
	</array>
	<key>RunAtLoad</key>
	<true/>
	<key>KeepAlive</key>
	<dict>
		<key>SuccessfulExit</key>
		<false/>
	</dict>
	<key>ThrottleInterval</key>
	<integer>60</integer>
	<key>ProcessType</key>
	<string>Background</string>
	<key>StandardOutPath</key>
	<string>{}</string>
	<key>StandardErrorPath</key>
	<string>{}</string>
</dict>
</plist>
)",
		kLabel, xml(exe), xml(log), xml(log));
}

std::string systemd_unit(const std::string& exe) {
	std::string quoted = exe.find(' ') != std::string::npos ? "\"" + exe + "\"" : exe;
	return std::format(R"([Unit]
Description=Odin routines (teammates that run by themselves)

[Service]
ExecStart={} --daemon
Restart=on-failure
RestartSec=60

[Install]
WantedBy=default.target
)",
		quoted);
}

std::vector<std::string> schtasks_create(const std::string& exe) {
	return { "schtasks", "/Create", "/TN", kTaskName, "/TR", std::format("\"{}\" --daemon", exe), "/SC", "ONLOGON", "/RL", "LIMITED", "/F" };
}

bool dry_run() { return !override_dir().empty(); }

namespace {
fs::path file_in(const std::string& o, const char* label, const char* unit, const char* task_record) {
	(void)label;
	(void)unit;
	(void)task_record;
#if defined(__APPLE__)
	const fs::path base = o.empty() ? files::home() / "Library" / "LaunchAgents" : fs::path(o);
	return base / (std::string(label) + ".plist");
#elif defined(_WIN32)
	// the task lives in the Task Scheduler; this file only records it (and is the test's output)
	const fs::path base = o.empty() ? files::config_dir() / "daemon" : fs::path(o);
	return base / task_record;
#else
	fs::path base;
	if (!o.empty()) base = o;
	else if (const char* x = std::getenv("XDG_CONFIG_HOME"); x && *x) base = fs::path(x) / "systemd" / "user";
	else base = files::home() / ".config" / "systemd" / "user";
	return base / unit;
#endif
}

#ifdef _WIN32
// the links the notifications open, to this program: odin://inbox/<id>, and customeditor://
// (the notifications of before the rename)
void register_url_schemes(const std::string& exe) {
	for (const char* scheme : { brand::kUrlScheme, brand::kLegacyUrlScheme }) {
		const std::string key = std::string("HKCU\\Software\\Classes\\") + scheme;
		Process::run({ "reg", "add", key, "/ve", "/d", std::string("URL:") + brand::kName, "/f" }, {});
		Process::run({ "reg", "add", key, "/v", "URL Protocol", "/d", "", "/f" }, {});
		Process::run({ "reg", "add", key + "\\shell\\open\\command", "/ve", "/d", std::format("\"{}\" \"%1\"", exe), "/f" }, {});
	}
}
#endif
} // namespace

fs::path legacy_file_path() { return file_in(override_dir(), kLegacyLabel, kLegacyUnit, "autostart-task-custom-editor.txt"); }

void remove_legacy() {
	std::error_code ec;
	const fs::path file = legacy_file_path();
#if defined(__APPLE__)
	if (!fs::exists(file, ec)) return;
	if (!dry_run()) Process::run({ "launchctl", "bootout", gui_domain() + "/" + kLegacyLabel }, {});
	fs::remove(file, ec);
#elif defined(_WIN32)
	if (!dry_run()) {
		const ProcessResult q = Process::run({ "schtasks", "/Query", "/TN", kLegacyTaskName }, {});
		if (q.started && q.exit_code == 0) {
			Process::run({ "schtasks", "/End", "/TN", kLegacyTaskName }, {});
			Process::run({ "schtasks", "/Delete", "/TN", kLegacyTaskName, "/F" }, {});
		}
	}
	fs::remove(file, ec);
#else
	if (!fs::exists(file, ec)) return;
	if (!dry_run()) Process::run({ "systemctl", "--user", "disable", "--now", kLegacyUnit }, {});
	fs::remove(file, ec);
	if (!dry_run()) Process::run({ "systemctl", "--user", "daemon-reload" }, {});
#endif
}

bool migrate_legacy(const std::string& exe, std::string& error) {
	std::error_code ec;
	bool legacy = fs::exists(legacy_file_path(), ec);
#ifdef _WIN32
	if (!legacy && !dry_run()) {
		const ProcessResult q = Process::run({ "schtasks", "/Query", "/TN", kLegacyTaskName }, {});
		legacy = q.started && q.exit_code == 0;
	}
#endif
	if (!legacy) return false;
	const bool ok = fs::exists(file_path(), ec) || install(exe, error);
	if (ok) remove_legacy();
	return ok;
}

fs::path file_path() { return file_in(override_dir(), kLabel, kUnit, "autostart-task.txt"); }

bool install(const std::string& exe, std::string& error) {
	const fs::path file = file_path();
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
#if defined(__APPLE__)
	const fs::path log = files::config_dir() / "logs" / "daemon.out.log";
	fs::create_directories(log.parent_path(), ec);
	if (!files::write(file, launch_agent_plist(exe, files::generic(log)))) {
		error = "cannot write " + files::generic(file);
		return false;
	}
	if (dry_run()) return true;
	Process::run({ "launchctl", "bootout", gui_domain() + "/" + kLabel }, {});
	const ProcessResult r = Process::run({ "launchctl", "bootstrap", gui_domain(), file.string() }, {});
	if (!r.started || r.exit_code != 0) {
		error = run_error(r, "launchctl bootstrap");
		return false;
	}
	remove_legacy(); // the LaunchAgent of before the rename
	return true;
#elif defined(_WIN32)
	std::string text;
	for (const std::string& a : schtasks_create(exe)) text += a + "\n";
	files::write(file, text);
	if (dry_run()) return true;
	ProcessResult r = Process::run(schtasks_create(exe), {});
	if (!r.started || r.exit_code != 0) {
		error = run_error(r, "schtasks /Create");
		return false;
	}
	// the link the notifications open: odin://inbox/<id> -> the editor on that item
	register_url_schemes(exe);
	remove_legacy(); // the task of before the rename
	r = Process::run({ "schtasks", "/Run", "/TN", kTaskName }, {});
	if (!r.started || r.exit_code != 0) {
		error = run_error(r, "schtasks /Run");
		return false;
	}
	return true;
#else
	if (!files::write(file, systemd_unit(exe))) {
		error = "cannot write " + files::generic(file);
		return false;
	}
	if (dry_run()) return true;
	Process::run({ "systemctl", "--user", "daemon-reload" }, {});
	const ProcessResult r = Process::run({ "systemctl", "--user", "enable", "--now", kUnit }, {});
	if (!r.started || r.exit_code != 0) {
		error = run_error(r, "systemctl --user enable");
		return false;
	}
	remove_legacy(); // the unit of before the rename
	return true;
#endif
}

bool uninstall(std::string& error) {
	const fs::path file = file_path();
	std::error_code ec;
	remove_legacy();
#if defined(__APPLE__)
	if (!dry_run()) Process::run({ "launchctl", "bootout", gui_domain() + "/" + kLabel }, {});
	fs::remove(file, ec);
#elif defined(_WIN32)
	if (!dry_run()) {
		Process::run({ "schtasks", "/End", "/TN", kTaskName }, {});
		const ProcessResult r = Process::run({ "schtasks", "/Delete", "/TN", kTaskName, "/F" }, {});
		Process::run({ "reg", "delete", std::string("HKCU\\Software\\Classes\\") + brand::kUrlScheme, "/f" }, {});
		Process::run({ "reg", "delete", std::string("HKCU\\Software\\Classes\\") + brand::kLegacyUrlScheme, "/f" }, {});
		if (r.started && r.exit_code != 0 && r.err.find("cannot find") == std::string::npos && r.err.find("does not exist") == std::string::npos) {
			error = run_error(r, "schtasks /Delete");
			fs::remove(file, ec);
			return false;
		}
	}
	fs::remove(file, ec);
#else
	if (!dry_run()) Process::run({ "systemctl", "--user", "disable", "--now", kUnit }, {});
	fs::remove(file, ec);
	if (!dry_run()) Process::run({ "systemctl", "--user", "daemon-reload" }, {});
#endif
	if (fs::exists(file, ec)) {
		error = "cannot remove " + files::generic(file);
		return false;
	}
	return true;
}

Status status() {
	Status s;
	const fs::path file = file_path();
	std::error_code ec;
#if defined(_WIN32)
	s.where = kTaskName;
	if (dry_run()) {
		s.installed = fs::exists(file, ec);
		return s;
	}
	const ProcessResult r = Process::run({ "schtasks", "/Query", "/TN", kTaskName }, {});
	s.installed = r.started && r.exit_code == 0;
	s.detail = s.installed ? "logon task" : "";
#else
	s.where = files::generic(file);
	s.installed = fs::exists(file, ec);
#if defined(__APPLE__)
	if (s.installed && !dry_run()) {
		const ProcessResult r = Process::run({ "launchctl", "print", gui_domain() + "/" + kLabel }, {});
		s.detail = r.started && r.exit_code == 0 ? "loaded" : "not loaded";
	}
#else
	if (s.installed && !dry_run()) {
		const ProcessResult r = Process::run({ "systemctl", "--user", "is-enabled", kUnit }, {});
		s.detail = r.out.empty() ? "" : r.out.substr(0, r.out.find('\n'));
	}
#endif
#endif
	return s;
}

} // namespace ed::autostart
