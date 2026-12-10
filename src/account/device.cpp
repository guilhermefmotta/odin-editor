#include "account/device.hpp"

#include "account/crypto.hpp"
#include "core/files.hpp"

#include <algorithm>
#include <cctype>
#include <format>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <unistd.h>
#elif defined(_WIN32)
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace ed::account {

HostOs host_os() {
#if defined(__APPLE__)
	return HostOs::MacOS;
#elif defined(_WIN32)
	return HostOs::Windows;
#else
	return HostOs::Linux;
#endif
}

std::string_view os_id(HostOs os) {
	switch (os) {
	case HostOs::MacOS: return "macos";
	case HostOs::Windows: return "windows";
	case HostOs::Linux: return "linux";
	}
	return "linux";
}

std::string host_arch() {
#if defined(__aarch64__) || defined(_M_ARM64)
	return "arm64";
#elif defined(__x86_64__) || defined(_M_X64)
	return "x64";
#elif defined(__i386__) || defined(_M_IX86)
	return "x86";
#elif defined(__arm__) || defined(_M_ARM)
	return "arm";
#else
	return "unknown";
#endif
}

namespace {

#if defined(__APPLE__)
std::string mac_platform_uuid() {
	// IOPlatformExpertDevice's IOPlatformUUID: the hardware UUID System Information shows. Port 0 is
	// the main port on every macOS version (kIOMainPortDefault is 12+, kIOMasterPortDefault deprecated).
	const io_service_t service = IOServiceGetMatchingService(0, IOServiceMatching("IOPlatformExpertDevice"));
	if (!service) return {};
	std::string out;
	if (CFTypeRef value = IORegistryEntryCreateCFProperty(service, CFSTR("IOPlatformUUID"), kCFAllocatorDefault, 0)) {
		if (CFGetTypeID(value) == CFStringGetTypeID()) {
			char buffer[128];
			if (CFStringGetCString(static_cast<CFStringRef>(value), buffer, sizeof buffer, kCFStringEncodingUTF8)) out = buffer;
		}
		CFRelease(value);
	}
	IOObjectRelease(service);
	return out;
}
#endif

#if defined(_WIN32)
std::string narrow(const wchar_t* text, int length) {
	if (length <= 0) return {};
	const int size = WideCharToMultiByte(CP_UTF8, 0, text, length, nullptr, 0, nullptr, nullptr);
	std::string out(static_cast<size_t>(std::max(0, size)), '\0');
	if (size > 0) WideCharToMultiByte(CP_UTF8, 0, text, length, out.data(), size, nullptr, nullptr);
	return out;
}

std::string windows_machine_guid() {
	// the 64-bit view even from a 32-bit process (the WOW64 view has no MachineGuid of its own)
	HKEY key = nullptr;
	if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", 0, KEY_READ | KEY_WOW64_64KEY, &key) != ERROR_SUCCESS) return {};
	wchar_t buffer[128] = {};
	DWORD type = 0, bytes = sizeof(buffer) - sizeof(wchar_t);
	std::string out;
	if (RegQueryValueExW(key, L"MachineGuid", nullptr, &type, reinterpret_cast<LPBYTE>(buffer), &bytes) == ERROR_SUCCESS && type == REG_SZ)
		out = narrow(buffer, static_cast<int>(wcsnlen(buffer, bytes / sizeof(wchar_t))));
	RegCloseKey(key);
	return out;
}
#endif

std::string trim(std::string_view s) {
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
	while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
	return std::string(s);
}

} // namespace

MachineIdSource system_machine_id_source() {
	MachineIdSource s;
#if defined(__APPLE__)
	s.mac_platform_uuid = mac_platform_uuid;
#elif defined(_WIN32)
	s.windows_machine_guid = windows_machine_guid;
#endif
	s.read_file = [](const fs::path& file, std::string& out) { return files::read(file, out); };
	return s;
}

std::string normalize_machine_id(std::string_view raw) {
	std::string id = trim(raw);
	// Windows' GUID may come with braces
	if (id.size() >= 2 && id.front() == '{' && id.back() == '}') id = id.substr(1, id.size() - 2);
	std::transform(id.begin(), id.end(), id.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	if (id.size() < 8 || id.size() > 128 || id == "uninitialized") return {};
	bool meaningful = false;
	for (const char c : id) {
		if (!std::isxdigit(static_cast<unsigned char>(c)) && c != '-') return {};
		if (c != '0' && c != '-') meaningful = true;
	}
	return meaningful ? id : std::string();
}

std::string machine_id(HostOs os, const MachineIdSource& source) {
	switch (os) {
	case HostOs::MacOS: return source.mac_platform_uuid ? normalize_machine_id(source.mac_platform_uuid()) : std::string();
	case HostOs::Windows: return source.windows_machine_guid ? normalize_machine_id(source.windows_machine_guid()) : std::string();
	case HostOs::Linux:
		if (!source.read_file) return {};
		for (const char* file : { "/etc/machine-id", "/var/lib/dbus/machine-id" }) {
			std::string text;
			if (!source.read_file(file, text)) continue;
			if (std::string id = normalize_machine_id(text); !id.empty()) return id;
		}
		return {};
	}
	return {};
}

std::string device_hash_of(std::string_view normalized_id) {
	std::string input(kDeviceSalt);
	input += normalized_id;
	return sha256_hex(input);
}

std::string device_hash(HostOs os, const MachineIdSource& source, std::string_view install_id) {
	const std::string id = machine_id(os, source);
	if (!id.empty()) return device_hash_of(id);
	return device_hash_of("install:" + std::string(install_id));
}

std::string clean_device_name(std::string_view name) {
	std::string out;
	bool space = false;
	for (const char c : name) {
		const unsigned char u = static_cast<unsigned char>(c);
		if (u < 0x20 || u == 0x7f || c == ' ') {
			space = !out.empty();
			continue;
		}
		if (space) out += ' ';
		space = false;
		out += c;
	}
	// at most 64 characters (code points), never cutting one in half
	size_t chars = 0, i = 0;
	while (i < out.size() && chars < 64) {
		const unsigned char u = static_cast<unsigned char>(out[i]);
		i += u < 0x80 ? 1 : u < 0xE0 ? 2 : u < 0xF0 ? 3 : 4;
		++chars;
	}
	if (i < out.size()) out.resize(i);
	return out;
}

std::string default_device_name() {
	std::string name;
#if defined(_WIN32)
	wchar_t buffer[MAX_COMPUTERNAME_LENGTH + 1] = {};
	DWORD size = MAX_COMPUTERNAME_LENGTH + 1;
	if (GetComputerNameW(buffer, &size)) name = narrow(buffer, static_cast<int>(size));
#else
	char buffer[256] = {};
	if (gethostname(buffer, sizeof buffer - 1) == 0) name = buffer;
	// "Danas-MacBook-Pro.local", "build-01.corp.example.com": the first label
	if (const size_t dot = name.find('.'); dot != std::string::npos && dot > 0) name.resize(dot);
#endif
	name = clean_device_name(name);
	return name.empty() ? std::string("Computer") : name;
}

std::string load_device_name(const fs::path& file) {
	std::string text;
	if (!files::read(file, text)) return {};
	const auto j = Json::parse(text);
	return j && j->is_object() ? clean_device_name((*j)["name"].as_string()) : std::string();
}

bool save_device_name(const fs::path& file, std::string_view name) {
	std::error_code ec;
	fs::create_directories(file.parent_path(), ec);
	return files::write(file, Json::object({ { "name", clean_device_name(name) } }).dump());
}

Json DeviceInfo::to_json() const {
	return Json::object({ { "hash", hash }, { "name", name }, { "os", os }, { "arch", arch }, { "version", version } });
}

DeviceList parse_device_list(const Json& j) {
	DeviceList list;
	list.known = j.is_object();
	list.limit = j["limit"].as_int();
	list.active = j["active"].as_int();
	list.enforced = j["enforced"].as_bool();
	for (const Json& d : j["devices"].items()) {
		if (!d.is_object()) continue;
		DeviceEntry e;
		e.hash = d["hash"].as_string();
		e.name = d["name"].as_string_or("Computer");
		e.os = d["os"].as_string();
		e.arch = d["arch"].as_string();
		e.version = d["version"].as_string();
		e.country = d["lastIpCountry"].as_string();
		e.first_seen = static_cast<int64_t>(d["firstSeen"].as_number() / 1000.0);
		e.last_seen = static_cast<int64_t>(d["lastSeen"].as_number() / 1000.0);
		e.revoked = d["revoked"].as_bool();
		e.blocked = d["blocked"].as_bool();
		e.active = d["active"].as_bool(!e.revoked);
		e.current = d["current"].as_bool();
		if (!e.hash.empty()) list.devices.push_back(std::move(e));
	}
	if (!j.has("active")) list.active = static_cast<int>(std::count_if(list.devices.begin(), list.devices.end(), [](const DeviceEntry& e) { return e.active; }));
	return list;
}

std::string os_label(std::string_view os) {
	if (os == "macos") return "macOS";
	if (os == "windows") return "Windows";
	if (os == "linux") return "Linux";
	return os.empty() ? std::string("Unknown OS") : std::string(os);
}

std::string device_count_text(const DeviceList& list) {
	if (list.enforced && list.limit > 0) return std::format("{} of {} devices", list.active, list.limit);
	return std::format("{} device{}", list.active, list.active == 1 ? "" : "s");
}

std::string ago_text(int64_t t, int64_t now) {
	if (t <= 0) return "never";
	const int64_t d = now - t;
	if (d < 90) return "just now";
	if (d < 3600) return std::format("{} min ago", d / 60);
	if (d < 86400) return std::format("{} h ago", d / 3600);
	const int64_t days = d / 86400;
	return std::format("{} day{} ago", days, days == 1 ? "" : "s");
}

std::string device_detail(const DeviceEntry& device, int64_t now) {
	std::string out = os_label(device.os);
	if (!device.version.empty()) out += " \xC2\xB7 " + device.version;
	out += device.current ? std::string(" \xC2\xB7 in use now") : " \xC2\xB7 last seen " + ago_text(device.last_seen, now);
	if (!device.country.empty()) out += " \xC2\xB7 " + device.country;
	return out;
}

} // namespace ed::account
