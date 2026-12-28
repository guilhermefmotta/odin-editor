// Instant return to place (docs/plans/multitasking.md B2c, B2d, M6): where the user is (a workspace and the
// session tab in front of it) is followed as it changes, so that
//
//   - the switcher (Ctrl+R, a HUD over the window: nav/switcher) lists the places most recently used across
//     every workspace, sessions and workspaces, newest first (the place before this one selected): hold Ctrl
//     and press R again to step, release to go, or type to filter (fzf's ranking, core/fuzzy);
//   - Back / Forward (⌃- / ⌃⇧- on macOS, Alt+Left / Alt+Right elsewhere: VS Code's and the browsers'
//     keys; Mod+[ / Mod+] stay the code jumps of features/outline) go over the places left, a session's chat
//     back where it was then (its scroll anchor, cards, selection: session/view_state's ViewPlace).
//
// A place counts once it has been in front for a moment (kSettle): a workspace switch that passes through
// other tabs on its way records only where it ends. The MRU list is kept in <config>/places-mru.json.
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "nav/place_model.hpp"

#include <memory>
#include <string>

namespace ed {

class Switcher;

class Places : public Module {
public:
	explicit Places(EditorApp& app);
	~Places() override;
	void init() override;
	void shutdown() override;

	// the place in front may have changed (EditorApp::refresh_chrome: a tab, a workspace switch); cheap
	void observe();
	// where the user is now (not waiting for it to settle)
	nav::Place here() const;
	const nav::Mru& mru() const { return mru_; }
	const nav::History& history() const { return history_; }
	// still there (a workspace not closed, a session not removed from Odin)
	bool valid(const nav::Place& place) const;
	// goes there (its workspace, its session's tab: opened or resumed when needed); its chat back where it
	// was when `stop` has it. Not a new step of the history (Back / Forward, the switcher's own move is one)
	bool go(const nav::Stop& stop, bool from_history);
	void back();
	void forward();
	// the switcher; `quick`: opened by its keys with Ctrl held (releasing Ctrl goes to the selected place)
	void open_switcher(bool quick);

	// from the window's event hook, before the widget with the keyboard: Back / Forward's keys (a text field
	// would take Alt+Left as Left, a code editor Ctrl+- as zoom), except in a terminal (its own keys); Ctrl's
	// release while the switcher is up in quick mode. R_TRUE when taken
	static bool on_window_event(Rid window, const REvent& event);

	// tests (EDITOR_RUN places:<what>): dump, switcher[:quick], step, step-back, release, filter:<text>,
	// select:<n>, enter, close, rows, back, forward, settle, chat (the front chat's place), chat:fold:<n>
	// (the n-th tool / thinking card opened by hand), chat:select (a selection in the front chat),
	// bench:<n> (n switches between the last two places, timed)
	void test(const std::string& what);

private:
	void settle();
	nav::Stop stop_of(const nav::Place& place) const;
	void load();
	void save();
	void save_soon();

	nav::Mru mru_;
	nav::History history_;
	nav::Place committed_; // the place in front that settled
	nav::Place observed_;  // the place seen last (settling)
	bool navigating_ = false; // Back / Forward on its way: where it lands is not a new step
	Timer settle_timer_, save_timer_;
	std::unique_ptr<Switcher> switcher_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	static Places* instance_;
};

} // namespace ed
