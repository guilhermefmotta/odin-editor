#include "account/secure_store.hpp"

#include "core/files.hpp"
#include "core/json.hpp"
#include "core/process.hpp"

#include <cstdlib>
#include <cstring>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <Security/Security.h>
#elif defined(_WIN32)
#include <windows.h>
#include <wincred.h>
#endif

#if !defined(_WIN32)
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace ed::account {

// ------------------------------------------------------------------ file

std::map<std::string, std::string> FileStore::load() const {
	std::map<std::string, std::string> out;
	std::string text;
	if (!files::read(file_, text)) return out;
	const auto j = Json::parse(text);
	if (!j || !j->is_object()) return out;
	for (const auto& [k, v] : j->members())
		if (v.is_string()) out[k] = v.as_string();
	return out;
}

bool FileStore::save(const std::map<std::string, std::string>& values) const {
	std::error_code ec;
	fs::create_directories(file_.parent_path(), ec);
	Json j = Json::object();
	for (const auto& [k, v] : values) j.set(k, v);
	const std::string text = j.dump();
	const fs::path tmp = file_.string() + ".tmp";
#if defined(_WIN32)
	if (!files::write(tmp, text)) return false;
#else
	// created 0600 from the start: the token is never readable by others, not even for a moment
	const int fd = ::open(tmp.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) return false;
	::fchmod(fd, 0600);
	size_t done = 0;
	while (done < text.size()) {
		const ssize_t n = ::write(fd, text.data() + done, text.size() - done);
		if (n <= 0) {
			::close(fd);
			fs::remove(tmp, ec);
			return false;
		}
		done += static_cast<size_t>(n);
	}
	::fsync(fd);
	::close(fd);
#endif
	fs::rename(tmp, file_, ec);
	if (ec) {
		fs::remove(tmp, ec);
		return false;
	}
	return true;
}

bool FileStore::get(const std::string& key, std::string& value) {
	const auto values = load();
	const auto it = values.find(key);
	if (it == values.end()) return false;
	value = it->second;
	return true;
}

bool FileStore::set(const std::string& key, const std::string& value) {
	auto values = load();
	values[key] = value;
	return save(values);
}

bool FileStore::erase(const std::string& key) {
	auto values = load();
	if (!values.erase(key)) return true;
	if (values.empty()) {
		std::error_code ec;
		fs::remove(file_, ec);
		return !ec;
	}
	return save(values);
}

// ------------------------------------------------------------------ platform stores

namespace {

#if defined(__APPLE__)

struct CfRelease {
	CFTypeRef ref;
	~CfRelease() {
		if (ref) CFRelease(ref);
	}
};

CFStringRef cf(const std::string& s) { return CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(s.data()), static_cast<CFIndex>(s.size()), kCFStringEncodingUTF8, false); }

class KeychainStore : public SecureStore {
public:
	explicit KeychainStore(std::string service) : service_(std::move(service)) {}
	std::string name() const override { return "Keychain"; }

	bool get(const std::string& key, std::string& value) override {
		CFStringRef svc = cf(service_), acct = cf(key);
		CfRelease r1{ svc }, r2{ acct };
		const void* keys[] = { kSecClass, kSecAttrService, kSecAttrAccount, kSecReturnData, kSecMatchLimit };
		const void* vals[] = { kSecClassGenericPassword, svc, acct, kCFBooleanTrue, kSecMatchLimitOne };
		CFDictionaryRef query = CFDictionaryCreate(nullptr, keys, vals, 5, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CfRelease r3{ query };
		CFTypeRef result = nullptr;
		if (SecItemCopyMatching(query, &result) != errSecSuccess || !result) return false;
		CfRelease r4{ result };
		if (CFGetTypeID(result) != CFDataGetTypeID()) return false;
		const auto data = static_cast<CFDataRef>(result);
		value.assign(reinterpret_cast<const char*>(CFDataGetBytePtr(data)), static_cast<size_t>(CFDataGetLength(data)));
		return true;
	}

	bool set(const std::string& key, const std::string& value) override {
		CFStringRef svc = cf(service_), acct = cf(key);
		CFDataRef data = CFDataCreate(nullptr, reinterpret_cast<const UInt8*>(value.data()), static_cast<CFIndex>(value.size()));
		CfRelease r1{ svc }, r2{ acct }, r3{ data };
		const void* qkeys[] = { kSecClass, kSecAttrService, kSecAttrAccount };
		const void* qvals[] = { kSecClassGenericPassword, svc, acct };
		CFDictionaryRef query = CFDictionaryCreate(nullptr, qkeys, qvals, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CfRelease r4{ query };
		const void* ukeys[] = { kSecValueData };
		const void* uvals[] = { data };
		CFDictionaryRef update = CFDictionaryCreate(nullptr, ukeys, uvals, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CfRelease r5{ update };
		OSStatus status = SecItemUpdate(query, update);
		if (status == errSecItemNotFound) {
			CFStringRef label = cf("Odin account");
			CfRelease r6{ label };
			// only while the Mac is unlocked, never synced to other devices through iCloud
			const void* akeys[] = { kSecClass, kSecAttrService, kSecAttrAccount, kSecValueData, kSecAttrLabel, kSecAttrAccessible };
			const void* avals[] = { kSecClassGenericPassword, svc, acct, data, label, kSecAttrAccessibleWhenUnlockedThisDeviceOnly };
			CFDictionaryRef add = CFDictionaryCreate(nullptr, akeys, avals, 6, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
			CfRelease r7{ add };
			status = SecItemAdd(add, nullptr);
		}
		return status == errSecSuccess;
	}

	bool erase(const std::string& key) override {
		CFStringRef svc = cf(service_), acct = cf(key);
		CfRelease r1{ svc }, r2{ acct };
		const void* keys[] = { kSecClass, kSecAttrService, kSecAttrAccount };
		const void* vals[] = { kSecClassGenericPassword, svc, acct };
		CFDictionaryRef query = CFDictionaryCreate(nullptr, keys, vals, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
		CfRelease r3{ query };
		const OSStatus status = SecItemDelete(query);
		return status == errSecSuccess || status == errSecItemNotFound;
	}

private:
	std::string service_;
};

#elif defined(_WIN32)

std::wstring widen(const std::string& s) {
	if (s.empty()) return {};
	const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
	std::wstring out(static_cast<size_t>(n), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
	return out;
}

class CredentialStore : public SecureStore {
public:
	explicit CredentialStore(std::string service) : service_(std::move(service)) {}
	std::string name() const override { return "Credential Manager"; }

	bool get(const std::string& key, std::string& value) override {
		PCREDENTIALW cred = nullptr;
		if (!CredReadW(target(key).c_str(), CRED_TYPE_GENERIC, 0, &cred) || !cred) return false;
		value.assign(reinterpret_cast<const char*>(cred->CredentialBlob), cred->CredentialBlobSize);
		CredFree(cred);
		return true;
	}

	bool set(const std::string& key, const std::string& value) override {
		std::wstring name = target(key), user = widen(key);
		CREDENTIALW cred{};
		cred.Type = CRED_TYPE_GENERIC;
		cred.TargetName = name.data();
		cred.UserName = user.data();
		cred.CredentialBlobSize = static_cast<DWORD>(value.size());
		cred.CredentialBlob = reinterpret_cast<LPBYTE>(const_cast<char*>(value.data()));
		cred.Persist = CRED_PERSIST_LOCAL_MACHINE; // this computer only (not the roaming profile)
		return CredWriteW(&cred, 0) != FALSE;
	}

	bool erase(const std::string& key) override {
		return CredDeleteW(target(key).c_str(), CRED_TYPE_GENERIC, 0) != FALSE || GetLastError() == ERROR_NOT_FOUND;
	}

private:
	std::wstring target(const std::string& key) const { return widen(service_ + "/" + key); }
	std::string service_;
};

#else

// the Secret Service (GNOME Keyring, KWallet) through secret-tool, libsecret's command: no link
// to libsecret, nothing when it is not installed or no keyring answers
class SecretToolStore : public SecureStore {
public:
	SecretToolStore(std::string tool, std::string service) : tool_(std::move(tool)), service_(std::move(service)) {}
	std::string name() const override { return "Secret Service"; }

	bool get(const std::string& key, std::string& value) override {
		const ProcessResult r = Process::run({ tool_, "lookup", "service", service_, "account", key }, files::home());
		if (!r.started || r.exit_code != 0 || r.out.empty()) return false;
		value = r.out;
		while (!value.empty() && value.back() == '\n') value.pop_back();
		return true;
	}

	bool set(const std::string& key, const std::string& value) override {
		const ProcessResult r = Process::run({ tool_, "store", "--label=Odin account", "service", service_, "account", key }, files::home(), value);
		return r.started && r.exit_code == 0;
	}

	bool erase(const std::string& key) override {
		const ProcessResult r = Process::run({ tool_, "clear", "service", service_, "account", key }, files::home());
		return r.started;
	}

	// a store and a read back of a probe: a keyring answers
	bool works() {
		const std::string probe = "probe";
		if (!set("odin-probe", probe)) return false;
		std::string back;
		const bool ok = get("odin-probe", back) && back == probe;
		erase("odin-probe");
		return ok;
	}

private:
	std::string tool_, service_;
};

#endif

} // namespace

std::string store_service(const std::string& fallback) {
	const char* s = std::getenv("ODIN_SECURE_STORE_SERVICE");
	return s && *s ? std::string(s) : fallback;
}

std::unique_ptr<SecureStore> make_platform_store(const std::string& service) {
#if defined(__APPLE__)
	// a HOME without a login keychain (an isolated test run): the system would ask to create one
	if (!fs::is_directory(files::home() / "Library" / "Keychains")) return nullptr;
	return std::make_unique<KeychainStore>(service);
#elif defined(_WIN32)
	return std::make_unique<CredentialStore>(service);
#else
	const std::string tool = Process::which("secret-tool");
	if (tool.empty()) return nullptr;
	auto store = std::make_unique<SecretToolStore>(tool, service);
	if (!store->works()) return nullptr;
	return store;
#endif
}

std::unique_ptr<SecureStore> make_secure_store(const std::string& service, const fs::path& fallback_file) {
	const char* forced = std::getenv("ODIN_SECURE_STORE");
	if (!(forced && std::strcmp(forced, "file") == 0))
		if (auto store = make_platform_store(store_service(service))) return store;
	return std::make_unique<FileStore>(fallback_file);
}

} // namespace ed::account
