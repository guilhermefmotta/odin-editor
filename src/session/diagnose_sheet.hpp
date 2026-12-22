// "Diagnose…": a sheet of what Odin knows of one session (its engine and process, the state it is
// in, what it waits for, the last protocol lines), already scrubbed (core/scrub: no home folder, no
// token, no e-mail), with Copy and Save for Support (a text file under <config>/logs/support). For
// a session that says it works while its engine does nothing, and for bug reports.
#pragma once

#include <Raven.h>

#include <functional>
#include <memory>
#include <string>

namespace ed {

class EditorApp;
class ModalPanel;

namespace session {

class ChatView;
class Conversation;

class DiagnoseSheet {
public:
	explicit DiagnoseSheet(EditorApp& app);
	~DiagnoseSheet();
	DiagnoseSheet(const DiagnoseSheet&) = delete;
	DiagnoseSheet& operator=(const DiagnoseSheet&) = delete;

	// opens it with `markdown` (already scrubbed); `file_stem` names the saved file ("diagnose-1a2b3c4d")
	void show(const std::string& title, const std::string& markdown, const std::string& file_stem);
	bool is_open() const;
	void close();
	const std::string& text() const { return markdown_; }
	// Save for Support: the file written ("" failed)
	std::string save();

private:
	bool build();
	static void on_button(Rid button, void* user_data);
	EditorApp& app_;
	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<Conversation> conv_;
	std::unique_ptr<ChatView> view_;
	Rid copy_ = R_INVALID_ID, save_ = R_INVALID_ID, close_ = R_INVALID_ID;
	std::string markdown_, stem_;
	uint32_t revision_ = 0;
};

} // namespace session
} // namespace ed
