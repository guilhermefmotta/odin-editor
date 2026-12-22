#include "browser/system.hpp"

#include <cstdlib>
#include <cwchar>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreServices/CoreServices.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace ed::browser {

namespace {

#if defined(__APPLE__)
std::string to_string(CFStringRef s) {
	if (!s) return {};
	char buffer[512];
	return CFStringGetCString(s, buffer, sizeof buffer, kCFStringEncodingUTF8) ? std::string(buffer) : std::string();
}
#elif defined(_WIN32)
std::string from_wide(const wchar_t* w, int n = -1) {
	const int size = WideCharToMultiByte(CP_UTF8, 0, w, n, nullptr, 0, nullptr, nullptr);
	if (size <= 0) return {};
	std::string out(static_cast<size_t>(size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, w, n, out.data(), size, nullptr, nullptr);
	while (!out.empty() && out.back() == '\0') out.pop_back();
	return out;
}
#endif

} // namespace

std::vector<std::string> system_languages() {
	std::vector<std::string> out;
#if defined(__APPLE__)
	if (CFArrayRef list = CFLocaleCopyPreferredLanguages()) {
		for (CFIndex i = 0; i < CFArrayGetCount(list) && out.size() < 6; ++i)
			if (std::string l = to_string(static_cast<CFStringRef>(CFArrayGetValueAtIndex(list, i))); !l.empty()) {
				// "zh-Hans-CN": the script is not something Accept-Language carries
				if (const size_t a = l.find('-'), b = l.rfind('-'); a != std::string::npos && b != a && b - a == 5) l.erase(a, 5);
				out.push_back(l);
			}
		CFRelease(list);
	}
#elif defined(_WIN32)
	ULONG count = 0, size = 0;
	if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, nullptr, &size) && size > 0) {
		std::wstring buffer(size, L'\0');
		if (GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &count, buffer.data(), &size)) {
			for (const wchar_t* p = buffer.c_str(); *p && out.size() < 6; p += wcslen(p) + 1) out.push_back(from_wide(p));
		}
	}
#else
	for (const char* name : { "LANGUAGE", "LC_ALL", "LANG" }) {
		const char* v = std::getenv(name);
		if (!v || !*v) continue;
		std::string s = v;
		for (size_t start = 0; start <= s.size() && out.size() < 6;) { // LANGUAGE: "pt_BR:en"
			const size_t end = s.find(':', start);
			std::string l = s.substr(start, end == std::string::npos ? std::string::npos : end - start);
			if (const size_t dot = l.find_first_of(".@"); dot != std::string::npos) l.resize(dot);
			for (char& c : l)
				if (c == '_') c = '-';
			if (!l.empty() && l != "C" && l != "POSIX") out.push_back(l);
			if (end == std::string::npos) break;
			start = end + 1;
		}
		if (!out.empty()) break;
	}
#endif
	return out;
}

std::string default_browser_name() {
#if defined(__APPLE__)
	std::string name;
	CFURLRef probe = CFURLCreateWithString(nullptr, CFSTR("https://example.com"), nullptr);
	if (!probe) return {};
	if (CFURLRef app = LSCopyDefaultApplicationURLForURL(probe, kLSRolesViewer, nullptr)) {
		if (CFStringRef file = CFURLCopyLastPathComponent(app)) {
			name = to_string(file);
			CFRelease(file);
		}
		CFRelease(app);
	}
	CFRelease(probe);
	if (name.ends_with(".app")) name.resize(name.size() - 4);
	return name;
#elif defined(_WIN32)
	wchar_t buffer[256];
	DWORD size = sizeof(buffer);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\https\\UserChoice", L"ProgId",
			RRF_RT_REG_SZ, nullptr, buffer, &size) != ERROR_SUCCESS)
		return {};
	const std::string id = from_wide(buffer);
	const std::pair<const char*, const char*> known[] = { { "ChromeHTML", "Google Chrome" }, { "MSEdgeHTM", "Microsoft Edge" }, { "FirefoxURL", "Firefox" },
		{ "BraveHTML", "Brave" }, { "Opera", "Opera" }, { "VivaldiHTM", "Vivaldi" }, { "ChromiumHTM", "Chromium" }, { "IE.HTTP", "Internet Explorer" } };
	for (const auto& [prefix, name] : known)
		if (id.rfind(prefix, 0) == 0) return name;
	return {};
#else
	return {};
#endif
}

} // namespace ed::browser
