// "New Branch Worktree…": a sheet that makes a worktree on a named branch (a new one, one that exists, or a pull /
// merge request) beside the checkout and hands its folder back: New Workspace and New Session start there. It also
// holds what every new worktree of the repository gets (flow/worktrees: the setup command, the shared folders).
#pragma once

#include "app/module.hpp"

#include <Raven.h>

#include <filesystem>
#include <functional>
#include <memory>
#include <string>

namespace ed {

class ModalPanel;

class BranchSheet : public Module {
public:
	explicit BranchSheet(EditorApp& app);
	~BranchSheet() override;
	void init() override;
	void shutdown() override;
	// `folder`: in the repository; `created` gets the new worktree's folder
	void open(const std::filesystem::path& folder, std::function<void(const std::filesystem::path&)> created);
	// tests: "issue:<number>", "name:<text>", "from:<text>", "setup:<text>", "links:<text>", "create", "save"
	void test(const std::string& what);

private:
	bool build();
	void go(bool create);
	void set_busy(bool busy, const std::string& status);
	std::string text_of(Rid input) const;
	static void on_button(Rid button, void* user_data);

	std::unique_ptr<ModalPanel> modal_;
	Rid root_ = R_INVALID_ID, repo_ = R_INVALID_ID, issue_ = R_INVALID_ID, name_ = R_INVALID_ID, from_ = R_INVALID_ID, setup_ = R_INVALID_ID, links_ = R_INVALID_ID;
	Rid status_ = R_INVALID_ID, save_ = R_INVALID_ID, cancel_ = R_INVALID_ID, create_ = R_INVALID_ID;
	std::filesystem::path folder_;
	std::function<void(const std::filesystem::path&)> created_;
	bool busy_ = false;
	int generation_ = 0; // the sheet opened again: an older answer is not for it
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
