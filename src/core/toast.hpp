// A short message at the bottom right of the editor area that goes away by
// itself (an action's result), with an optional button ("View output").
// One at a time: a new one replaces it.
#pragma once

#include "core/raven.hpp"

#include <Raven.h>

#include <functional>
#include <string>

namespace ed {

class EditorApp;

class Toast {
public:
	enum class Kind { Info, Error };
	explicit Toast(EditorApp& app);
	void show(Kind kind, const std::string& text, const std::string& button = {}, std::function<void()> on_button = {}, double seconds = 5.0);
	// with a teammate's mascot (a texture) in place of the dot
	void show_as(Rid avatar, Kind kind, const std::string& text, const std::string& button = {}, std::function<void()> on_button = {}, double seconds = 5.0);
	void hide();

private:
	bool build();
	static void on_clicked(Rid button, void* user_data);

	EditorApp& app_;
	Rid box_ = R_INVALID_ID, label_ = R_INVALID_ID, button_ = R_INVALID_ID, dot_ = R_INVALID_ID, avatar_ = R_INVALID_ID;
	std::function<void()> on_button_;
	Timer timer_;
};

} // namespace ed
