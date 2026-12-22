// Settings › Browser: the embedded browser's settings (<config>/browser.json, browser/browser.hpp:
// BrowserSettings): where links open, the sites that always open in the user's own browser
// (claude.ai and claude.site to start with), reload on save, the agents' control, the browser
// program. Applied at once.
#pragma once

#include <Raven.h>

#include <memory>
#include <string>
#include <vector>

namespace ed {
class EditorApp;
}

namespace ed::browser {

struct BrowserSettings;

class BrowserPage {
public:
	// `scope`: the settings' widgets (the page's are named set.browser.*)
	BrowserPage(EditorApp& app, Rid scope);
	BrowserPage(const BrowserPage&) = delete;
	BrowserPage& operator=(const BrowserPage&) = delete;

	void fill();

private:
	void add_site();
	void save();
	Rid find(const char* name) const;

	struct Bind { // a switch and the setting it turns
		BrowserPage* self;
		bool BrowserSettings::* field;
	};
	std::vector<std::unique_ptr<Bind>> binds_;
	EditorApp& app_;
	Rid scope_ = R_INVALID_ID;
	bool filling_ = false;
};

} // namespace ed::browser
