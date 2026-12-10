// Header breadcrumb, toolbar chips, the bottom status bar and the status line of each pane.
#pragma once

#include "app/module.hpp"

#include <Raven.h>

#include <string>

namespace ed {

class StatusBar : public Module {
public:
	using Module::Module;
	void init() override;

	void set_message(const std::string& text);
	// what follows the current document (file, language, mode, branch...)
	void refresh();
	// the cursor position: called once per drawn frame, cheap when nothing moved
	void refresh_position();
	void set_lsp(const std::string& text, bool ok);
	void set_claude(const std::string& text);
	const std::string& claude_text() const { return claude_text_; }

private:
	Rid header_crumbs_{}, header_file_{}, badge_lsp_{};
	Rid tb_folder_{}, tb_file_{}, tb_dirty_{}, tb_symbol_{};
	Rid branch_{}, position_{}, lsp_{}, message_{}, claude_{}, language_{}, indent_{};
	Rid last_editor_ = R_INVALID_ID;
	int last_line_ = -1, last_column_ = -1;
	std::string claude_text_;
};

} // namespace ed
