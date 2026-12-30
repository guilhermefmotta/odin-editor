// The sheet that asks the user before a plugin gets something (docs/plans/plugins.md G1): what it adds
// and the permissions it wants, at an install and at an update that asks for more; and running its own
// native program. Every install goes through it, whatever it comes from (a file, a URL, the marketplace).
//
// It is about the plugin, not about a bot's tool call: the editor's bypass-permissions switch (engines'
// tool prompts) has no say here.
//
// Not blocking: ask() returns, the answer comes later on the UI thread. One sheet at a time, the next
// ones wait. Esc, the close button and a click outside answer no.
#pragma once

#include <Raven.h>

#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class EditorApp;
class ModalPanel;
class RichList;

namespace plugins {

struct ConsentRequest {
	std::string title;    // "Install Docker Tools?"
	std::string subtitle; // "Version 1.2.0 · by acme · MIT"
	std::string badge;    // "Runs native code" ("" none)
	struct Section {
		std::string header; // "IT ASKS TO"
		std::vector<std::string> lines;
		bool warning = false;
	};
	std::vector<Section> sections;
	std::string note;             // small print
	std::string allow = "Install"; // the button that says yes
	std::string deny = "Cancel";
};

class ConsentSheet {
public:
	explicit ConsentSheet(EditorApp& app);
	~ConsentSheet();
	void ask(ConsentRequest request, std::function<void(bool allowed)> done);
	bool open() const { return current_ != nullptr; }
	// tests: approve, cancel, consent (the open one on stderr)
	bool test(const std::string& what);

private:
	struct Sheet;
	void show_next();
	void answer(bool allowed);

	EditorApp& app_;
	std::deque<std::pair<ConsentRequest, std::function<void(bool)>>> queue_;
	std::unique_ptr<Sheet> current_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace plugins
} // namespace ed
