// Where the account's refresh token is kept (docs/cloud.md, "What is stored where"): the
// operating system's secret store — the macOS Keychain (Security.framework), the Windows
// Credential Manager (CredWriteW), the Secret Service on Linux through `secret-tool` (libsecret)
// when it is installed and a keyring runs — else a file only its owner can read (0600).
// Only the refresh token goes there; the short-lived ID token stays in memory.
//
// ODIN_SECURE_STORE=file forces the file (tests, a headless machine); ODIN_SECURE_STORE_SERVICE
// changes the service name (tests use their own, never the real one).
#pragma once

#include <filesystem>
#include <map>
#include <memory>
#include <string>

namespace ed::account {

namespace fs = std::filesystem;

class SecureStore {
public:
	virtual ~SecureStore() = default;
	// false when there is nothing under `key` (or the store cannot be read)
	virtual bool get(const std::string& key, std::string& value) = 0;
	virtual bool set(const std::string& key, const std::string& value) = 0;
	// true when nothing is left under `key` (also when there was nothing)
	virtual bool erase(const std::string& key) = 0;
	// "Keychain", "Credential Manager", "Secret Service", "file": what Settings › Account says
	virtual std::string name() const = 0;
};

// The tests' store: in memory.
class MemoryStore : public SecureStore {
public:
	bool get(const std::string& key, std::string& value) override {
		const auto it = values.find(key);
		if (it == values.end()) return false;
		value = it->second;
		return true;
	}
	bool set(const std::string& key, const std::string& value) override {
		if (fail_writes) return false;
		values[key] = value;
		return true;
	}
	bool erase(const std::string& key) override {
		values.erase(key);
		return true;
	}
	std::string name() const override { return "memory"; }
	std::map<std::string, std::string> values;
	bool fail_writes = false;
};

// A JSON file of key -> value, written with owner-only permissions (0600; on Windows the file is
// in the user's profile, which only that user can read).
class FileStore : public SecureStore {
public:
	explicit FileStore(fs::path file) : file_(std::move(file)) {}
	bool get(const std::string& key, std::string& value) override;
	bool set(const std::string& key, const std::string& value) override;
	bool erase(const std::string& key) override;
	std::string name() const override { return "file"; }
	const fs::path& file() const { return file_; }

private:
	std::map<std::string, std::string> load() const;
	bool save(const std::map<std::string, std::string>& values) const;
	fs::path file_;
};

// The platform's store for `service` ("dev.odin.account"), the file under `fallback_file` when
// there is none (or ODIN_SECURE_STORE=file).
std::unique_ptr<SecureStore> make_secure_store(const std::string& service, const fs::path& fallback_file);
// the store of the platform itself, without fallback (nullptr when there is none): the tests of the Keychain
std::unique_ptr<SecureStore> make_platform_store(const std::string& service);
// the service name: ODIN_SECURE_STORE_SERVICE, else `fallback`
std::string store_service(const std::string& fallback);

} // namespace ed::account
