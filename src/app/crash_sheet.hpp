// After a crash: at the next launch a small sheet "Odin closed unexpectedly last time" (once per
// report) with View Report, Copy, Open Folder and Send Report (Sentry when the build has it, else
// the zip of "Help: Report a Problem…" to send by hand). Also the palette's "Help: Report a
// Problem…" (core/crash make_bundle into Downloads), the first-run question about sending crash
// reports (builds with Sentry only) and the hidden "debug:crash" commands (tests).
#pragma once

#include "app/module.hpp"
#include "core/crash.hpp"

#include <Raven.h>

#include <memory>
#include <string>

namespace ed {

class ModalPanel;

class CrashSheet : public Module {
public:
	explicit CrashSheet(EditorApp& app);
	~CrashSheet() override;
	void init() override;
	// once the window is up: the sheet for an unseen crash, the first-run question
	void after_start();
	// the sheet for a report
	void show(const crash::Report& report);
	// Help: Report a Problem… — the zip in Downloads, a toast with what it holds
	void report_problem();

private:
	bool build();
	static void on_button(Rid button, void* user_data);
	void send();

	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID;
	crash::Report report_;
	std::string text_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
