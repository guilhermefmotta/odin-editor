#include "core/appearance.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#elif defined(_WIN32)
#include <windows.h>
#endif

namespace ed::appearance {

bool system_prefers_dark() {
	// tests and screenshots: EDITOR_APPEARANCE=light|dark
	if (const char* forced = std::getenv("EDITOR_APPEARANCE"); forced && *forced) return std::strcmp(forced, "light") != 0;
#if defined(__APPLE__)
	// "AppleInterfaceStyle" = "Dark" in the global domain (absent when light; "Auto" resolves into it)
	CFPreferencesAppSynchronize(kCFPreferencesAnyApplication);
	CFPropertyListRef value = CFPreferencesCopyAppValue(CFSTR("AppleInterfaceStyle"), kCFPreferencesAnyApplication);
	bool dark = false;
	if (value) {
		if (CFGetTypeID(value) == CFStringGetTypeID())
			dark = CFStringCompare(static_cast<CFStringRef>(value), CFSTR("Dark"), kCFCompareCaseInsensitive) == kCFCompareEqualTo;
		CFRelease(value);
	}
	return dark;
#elif defined(_WIN32)
	DWORD light = 1, size = sizeof(light);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
			L"AppsUseLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size) != ERROR_SUCCESS)
		return true; // no setting (older Windows): dark, as the editor always was
	return light == 0;
#else
	// GNOME: color-scheme 'prefer-dark' (a process: read at most every 30 s)
	static bool cached = true;
	static auto last = std::chrono::steady_clock::time_point{};
	const auto now = std::chrono::steady_clock::now();
	if (last != std::chrono::steady_clock::time_point{} && now - last < std::chrono::seconds(30)) return cached;
	last = now;
	if (FILE* pipe = popen("gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null", "r")) {
		char line[128] = {};
		if (std::fgets(line, sizeof(line), pipe)) cached = std::strstr(line, "dark") != nullptr;
		pclose(pipe);
	}
	return cached;
#endif
}

bool reduce_transparency() {
#if defined(__APPLE__)
	const CFStringRef domain = CFSTR("com.apple.universalaccess");
	CFPreferencesAppSynchronize(domain);
	return CFPreferencesGetAppBooleanValue(CFSTR("reduceTransparency"), domain, nullptr) != 0;
#elif defined(_WIN32)
	// Settings > Personalization > Colors > Transparency effects off
	DWORD enabled = 1, size = sizeof(enabled);
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
			L"EnableTransparency", RRF_RT_REG_DWORD, nullptr, &enabled, &size) != ERROR_SUCCESS)
		return false;
	return enabled == 0;
#else
	return false;
#endif
}

std::string resolve_theme(const std::string& configured, const std::string& light, const std::string& dark) {
	if (configured.empty() || configured == "System" || configured == "system" || configured == "Auto")
		return system_prefers_dark() ? (dark.empty() ? "MidnightCupertino" : dark) : (light.empty() ? "CupertinoLight" : light);
	return configured;
}

Rid system_ui_font() {
	static bool tried = false;
	static Rid font = R_INVALID_ID;
	if (tried) return font;
	tried = true;
	// tests: EDITOR_UI_FONT=bundled leaves the system's font (the bundled Inter is used)
	if (const char* forced = std::getenv("EDITOR_UI_FONT"); forced && std::strcmp(forced, "bundled") == 0) return font;
	// tests: EDITOR_UI_FONT=<path>, another font as the interface's (one with Segoe UI's taller
	// metrics, e.g. Arial Unicode, shows on macOS what Windows draws)
	if (const char* forced = std::getenv("EDITOR_UI_FONT"); forced && *forced && std::filesystem::exists(forced)) {
		font = Rfont_create_from_file(forced);
		if (font != R_INVALID_ID) return font;
	}
	std::error_code error;
	const char* const files[] = {
#if defined(__APPLE__)
		"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/SFNSText.ttf", "/System/Library/Fonts/HelveticaNeue.ttc",
#elif defined(_WIN32)
		nullptr, nullptr,
#else
		"/usr/share/fonts/adwaita-sans-fonts/AdwaitaSans-Regular.ttf", "/usr/share/fonts/truetype/adwaita-sans/AdwaitaSans-Regular.ttf",
		"/usr/share/fonts/opentype/cantarell/Cantarell-VF.otf", "/usr/share/fonts/cantarell/Cantarell-VF.otf",
		"/usr/share/fonts/truetype/ubuntu/Ubuntu-R.ttf", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
#endif
	};
#if defined(_WIN32)
	char folder[MAX_PATH] = {};
	const UINT length = GetWindowsDirectoryA(folder, MAX_PATH);
	if (length > 0 && length < MAX_PATH - 32) {
		// Segoe UI Variable (Windows 11) reads best at the sizes of the interface; Segoe UI before it
		for (const char* name : { "SegUIVar.ttf", "segoeui.ttf" }) {
			const std::string path = std::string(folder) + "\\Fonts\\" + name;
			if (!std::filesystem::exists(path, error)) continue;
			font = Rfont_create_from_file(path.c_str());
			if (font != R_INVALID_ID) return font;
		}
	}
#endif
	for (const char* path : files) {
		if (!path || !std::filesystem::exists(path, error)) continue;
		font = Rfont_create_from_file(path);
		if (font != R_INVALID_ID) break;
	}
	return font;
}

Rgba mix(Rgba a, Rgba b, float t) {
	return Rgba{ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}

Rgba with_alpha(Rgba c, float alpha) {
	c.a = alpha;
	return c;
}

Palette palette(Rid widget) {
	Palette p;
	auto get = [&](RColorRole role) {
		Rgba c;
		if (widget != R_INVALID_ID) Rwidget_get_color(widget, role, &c.r, &c.g, &c.b, &c.a);
		else Rtheme_get_color(role, &c.r, &c.g, &c.b, &c.a);
		return c;
	};
	p.dark = Rtheme_is_dark() != 0;
	p.text = get(R_COLOR_TEXT);
	p.muted = mix(p.text, get(R_COLOR_TEXT_PLACEHOLDER), 0.55f);
	p.dim = get(R_COLOR_TEXT_PLACEHOLDER);
	p.accent = get(R_COLOR_ACCENT);
	p.panel = get(R_COLOR_PANEL);
	p.window = get(R_COLOR_WINDOW);
	p.input = get(R_COLOR_INPUT);
	p.selection = get(R_COLOR_SELECTION);
	p.border = get(R_COLOR_BORDER);
	p.green = get(R_COLOR_SUCCESS);
	p.red = get(R_COLOR_DANGER);
	p.amber = get(R_COLOR_WARNING);
	p.cyan = get(R_COLOR_LINK);
	p.violet = p.dark ? Rgba{ 0.749f, 0.353f, 0.949f, 1.0f } : Rgba{ 0.537f, 0.267f, 0.671f, 1.0f };
	p.strong = p.dark ? mix(p.text, Rgba{ 1, 1, 1, 1 }, 0.6f) : mix(p.text, Rgba{ 0, 0, 0, 1 }, 0.6f);
	p.card = p.dark ? mix(p.panel, Rgba{ 1, 1, 1, 1 }, 0.035f) : Rgba{ 1, 1, 1, 1 };
	p.code_bg = p.dark ? with_alpha(mix(p.window, Rgba{ 0, 0, 0, 1 }, 0.2f), 0.9f) : Rgba{ 0.961f, 0.961f, 0.969f, 1.0f };
	return p;
}

} // namespace ed::appearance
