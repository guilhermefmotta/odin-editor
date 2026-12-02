// The product's names in one place: Odin (it was "Custom Editor" / custom_editor).
// The old names stay readable where users or their tools may still have them:
// CUSTOM_EDITOR_* environment variables (read as a fallback, and set next to the
// ODIN_* ones for the programs the editor starts), the customeditor:// links of old
// notifications, the old configuration folder (migrated once, core/files.cpp).
#pragma once

#include <cstdlib>
#include <string>
#include <string_view>
#include <vector>

namespace ed::brand {

inline constexpr const char* kName = "Odin";                 // what the user reads
inline constexpr const char* kExe = "odin-editor";           // the program (odin-editor.exe)
inline constexpr const char* kServerExe = "odin-server";     // the remote development server
inline constexpr const char* kConfigDir = "odin";            // <config>/odin
inline constexpr const char* kLegacyConfigDir = "custom_editor";
inline constexpr const char* kUrlScheme = "odin";            // odin://inbox/<id>
inline constexpr const char* kLegacyUrlScheme = "customeditor";
inline constexpr const char* kServerDir = ".odin-server";    // ~/.odin-server/<version>/ on a remote host
inline constexpr const char* kLegacyServerDir = ".custom-editor-server";

inline constexpr std::string_view kEnvPrefix = "ODIN_";
inline constexpr std::string_view kLegacyEnvPrefix = "CUSTOM_EDITOR_";

// "IPC" -> "ODIN_IPC" / "CUSTOM_EDITOR_IPC"
inline std::string env_name(std::string_view name) { return std::string(kEnvPrefix) + std::string(name); }
inline std::string legacy_env_name(std::string_view name) { return std::string(kLegacyEnvPrefix) + std::string(name); }

// ODIN_<name>, else CUSTOM_EDITOR_<name> (nullptr when neither is set; an empty value counts as set
// only when the other one is not set either)
inline const char* env(std::string_view name) {
	const char* now = std::getenv(env_name(name).c_str());
	if (now && *now) return now;
	const char* old = std::getenv(legacy_env_name(name).c_str());
	if (old && *old) return old;
	return now ? now : old;
}

// "ODIN_<name>=value" and "CUSTOM_EDITOR_<name>=value": the environment of a child the editor starts
// (hooks and plugins of an older install still read the old name)
inline void push_env(std::vector<std::string>& env, std::string_view name, std::string_view value) {
	env.push_back(env_name(name) + "=" + std::string(value));
	env.push_back(legacy_env_name(name) + "=" + std::string(value));
}

// both names, in this process's own environment
inline void set_env(std::string_view name, const std::string& value) {
#ifdef _WIN32
	_putenv_s(env_name(name).c_str(), value.c_str());
	_putenv_s(legacy_env_name(name).c_str(), value.c_str());
#else
	::setenv(env_name(name).c_str(), value.c_str(), 1);
	::setenv(legacy_env_name(name).c_str(), value.c_str(), 1);
#endif
}

inline void unset_env(std::string_view name) {
#ifdef _WIN32
	_putenv_s(env_name(name).c_str(), "");
	_putenv_s(legacy_env_name(name).c_str(), "");
#else
	::unsetenv(env_name(name).c_str());
	::unsetenv(legacy_env_name(name).c_str());
#endif
}

// "KEY=value" names one of the editor's variables `name` (either prefix)
inline bool is_env_entry(std::string_view entry, std::string_view name) {
	for (std::string_view prefix : { kEnvPrefix, kLegacyEnvPrefix }) {
		if (entry.size() > prefix.size() + name.size() && entry.substr(0, prefix.size()) == prefix &&
			entry.substr(prefix.size(), name.size()) == name && entry[prefix.size() + name.size()] == '=')
			return true;
	}
	return false;
}

} // namespace ed::brand
