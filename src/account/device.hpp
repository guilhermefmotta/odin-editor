// This computer as Odin Cloud sees it (docs/cloud.md, "Devices"): a paid seat has at most 3 devices.
//
// The editor reads the OS's own machine id — macOS: IOPlatformUUID (IOKit); Windows:
// HKLM\SOFTWARE\Microsoft\Cryptography\MachineGuid; Linux: /etc/machine-id, else
// /var/lib/dbus/machine-id — and sends only SHA-256(kDeviceSalt || id) as lowercase hex, never the id
// itself. Without a machine id it falls back to the install id (kDeviceSalt || "install:" || id).
// With it go the install id, the OS, the CPU architecture, the editor's version and a name the user
// can change (Settings › Account; the host name at first), kept in <config>/device.json.
//
// Pure apart from system_machine_id_source() / default_device_name(): the tests use fakes.
#pragma once

#include "core/json.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::account {

namespace fs = std::filesystem;

// The salt in front of the machine id before hashing (documented in docs/cloud.md): a hash that is
// Odin's own, not the bare SHA-256 of the machine id another program could compute and match.
inline constexpr std::string_view kDeviceSalt = "odin-device-id-v1:";

enum class HostOs : uint8_t { MacOS, Windows, Linux };
HostOs host_os();
std::string_view os_id(HostOs os); // "macos", "windows", "linux"
std::string host_arch();           // "arm64", "x64", "x86", "arm", "unknown"

// Where the machine id comes from (the system's, or fakes in the tests)
struct MachineIdSource {
	std::function<std::string()> mac_platform_uuid;    // IOPlatformUUID
	std::function<std::string()> windows_machine_guid; // the registry's MachineGuid
	std::function<bool(const fs::path&, std::string&)> read_file;
};
MachineIdSource system_machine_id_source();

// trimmed, lower case; "" when it is not an id (empty, all zeros, "uninitialized", too short / long)
std::string normalize_machine_id(std::string_view raw);
// the OS's machine id, normalized ("" none)
std::string machine_id(HostOs os, const MachineIdSource& source);
// SHA-256(kDeviceSalt || id), 64 lowercase hex characters
std::string device_hash_of(std::string_view normalized_id);
// this computer's hash: the machine id's, else the install id's ("install:" + id)
std::string device_hash(HostOs os, const MachineIdSource& source, std::string_view install_id);

// the host name without ".local" / a domain ("Computer" when there is none)
std::string default_device_name();
// a name as kept: control characters out, spaces collapsed, at most 64 characters ("" when blank)
std::string clean_device_name(std::string_view name);
// <config>/device.json {"name": "..."}: "" when not set
std::string load_device_name(const fs::path& file);
bool save_device_name(const fs::path& file, std::string_view name);

// What issueLicense gets about this device
struct DeviceInfo {
	std::string hash, name, os, arch, version;
	Json to_json() const;
};

// The account's devices (listDevices, revokeDevice, a device_limit refusal)
struct DeviceEntry {
	std::string hash, name, os, arch, version, country;
	int64_t first_seen = 0, last_seen = 0; // Unix seconds
	bool revoked = false, blocked = false, active = true, current = false;
};
struct DeviceList {
	int limit = 0, active = 0;
	bool enforced = false; // the limit applies (a paid seat)
	bool known = false;    // read from Odin Cloud at least once
	std::vector<DeviceEntry> devices;
};
// {limit, active, enforced, devices:[{hash, name, os, arch, version, firstSeen, lastSeen (ms), ...}]}
DeviceList parse_device_list(const Json& j);

// "macOS", "Windows", "Linux", else the id
std::string os_label(std::string_view os);
// "2 of 3 devices" (the limit applies), "1 device", "4 devices"
std::string device_count_text(const DeviceList& list);
// "macOS · v1.5.0 · last seen 2 h ago · BR"
std::string device_detail(const DeviceEntry& device, int64_t now);
// "just now", "5 min ago", "3 h ago", "2 days ago", "never"
std::string ago_text(int64_t t, int64_t now);

} // namespace ed::account
