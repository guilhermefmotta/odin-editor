// The bottom panel's tabs (app/bottom_panel): a kept page is hidden by its ✕ and comes
// back with its title, a close handler may refuse, other pages are destroyed, the panel
// folds with its last tab, Close Others / Close All; and the Raven side (patch 0023):
// the tab under a point, a close through the tab view's callback never deleting a kept
// page. Raven's headless backend, no GPU.
#include "app/bottom_panel.hpp"

#include <Raven.h>

#include <cstdio>
#include <cstring>

namespace {

int failures = 0;

#define CHECK(condition)                                                                \
	do {                                                                                \
		if (!(condition)) {                                                             \
			std::fprintf(stderr, "%s:%d: CHECK(%s)\n", __FILE__, __LINE__, #condition); \
			++failures;                                                                 \
		}                                                                               \
	} while (0)

struct Fixture {
	Rid window = R_INVALID_ID;
	Rid tabs = R_INVALID_ID;
	bool visible = false;
	int hides = 0;
	ed::BottomPanel panel;

	Fixture() {
		window = Rwindow_create("bottom", 900, 400, 0);
		tabs = Rwidget_create(R_WIDGET_TAB_VIEW);
		Rtab_view_set_documents(tabs, R_TRUE);
		Rwindow_set_content(window, tabs);
		panel.attach(tabs, [this](bool v) {
			visible = v;
			if (!v) ++hides;
		});
	}
	~Fixture() { Rwindow_destroy(window); }
	Rid page() const { return Rwidget_create(R_WIDGET_VBOX); }
};

void test_kept_page_hides_and_comes_back() {
	Fixture f;
	const Rid console = f.page();
	f.panel.keep(console, "Debug Console");
	CHECK(!f.panel.shown(console)); // kept, not in the bar until shown
	CHECK(f.panel.count() == 0);
	f.panel.show(console);
	CHECK(f.panel.shown(console));
	CHECK(f.visible);
	CHECK(std::strcmp(Rtab_view_get_tab_title(f.tabs, console), "Debug Console") == 0);
	f.panel.set_title(console, "Debug Console (2)");
	CHECK(f.panel.close(console));
	CHECK(!f.panel.shown(console));
	CHECK(Rwidget_is_valid(console)); // hidden, not destroyed: the owner's Rid stays good
	CHECK(f.panel.count() == 0);
	CHECK(!f.visible); // the last tab: the panel folds
	// a title set while hidden is the one it comes back with
	f.panel.set_title(console, "Debug Console (3)");
	f.panel.show(console);
	CHECK(f.panel.shown(console));
	CHECK(f.visible);
	CHECK(std::strcmp(Rtab_view_get_tab_title(f.tabs, console), "Debug Console (3)") == 0);
	CHECK(f.panel.active() == console);
}

void test_handler_decides() {
	Fixture f;
	const Rid terminal = f.page();
	bool allow = false;
	int asked = 0;
	f.panel.on_close(terminal, [&](Rid) {
		++asked;
		return allow;
	});
	f.panel.add(terminal, "zsh");
	f.panel.show(terminal);
	CHECK(!f.panel.close(terminal)); // the user said no
	CHECK(asked == 1);
	CHECK(f.panel.shown(terminal));
	CHECK(f.visible);
	allow = true;
	CHECK(f.panel.close(terminal));
	CHECK(asked == 2);
	CHECK(!Rwidget_is_valid(terminal)); // ended: destroyed
	CHECK(!f.visible);
}

void test_close_others_and_all() {
	Fixture f;
	const Rid log = f.page(), refs = f.page(), plain = f.page();
	Rid term = f.page();
	f.panel.keep(log, "LSP Log");
	f.panel.keep(refs, "References");
	f.panel.on_close(term, [](Rid) { return true; });
	f.panel.show(log);
	f.panel.show(refs);
	f.panel.add(term, "bash");
	f.panel.add(plain, "Other");
	CHECK(f.panel.count() == 4);
	f.panel.close_others(refs);
	CHECK(f.panel.count() == 1);
	CHECK(f.panel.shown(refs));
	CHECK(Rwidget_is_valid(log) && !f.panel.shown(log)); // kept: hidden
	CHECK(!Rwidget_is_valid(term));                      // terminal: ended
	CHECK(!Rwidget_is_valid(plain));                     // nobody's: destroyed
	CHECK(f.visible);
	f.panel.show(log);
	CHECK(f.panel.count() == 2);
	f.panel.close_all();
	CHECK(f.panel.count() == 0);
	CHECK(!f.visible);
	CHECK(Rwidget_is_valid(log) && Rwidget_is_valid(refs));
	// both come back
	f.panel.show(refs);
	f.panel.show(log);
	CHECK(f.panel.count() == 2);
	CHECK(f.panel.active() == log);
}

// the tab view's own close (✕, middle click) goes through the panel: a kept page is never deleted
void test_raven_close_goes_through_panel() {
	Fixture f;
	const Rid kept = f.page();
	f.panel.keep(kept, "Problems");
	f.panel.show(kept);
	Rdraw_frame(); // laid out
	// the tab under a point (patch 0023): the first tab starts at the left of the bar
	CHECK(Rtab_view_tab_at(f.tabs, 30.0f, 20.0f) == 0);
	CHECK(Rtab_view_tab_at(f.tabs, 800.0f, 20.0f) == -1); // past the last tab
	CHECK(Rtab_view_tab_at(f.tabs, 30.0f, 300.0f) == -1); // in the page
	// a middle click on the tab
	Rwindow_inject_mouse_move(f.window, 30.0f, 20.0f);
	Rwindow_inject_mouse_button(f.window, R_MOUSE_MIDDLE, R_TRUE);
	Rwindow_inject_mouse_button(f.window, R_MOUSE_MIDDLE, R_FALSE);
	Rdraw_frame();
	CHECK(!f.panel.shown(kept));
	CHECK(Rwidget_is_valid(kept));
	CHECK(!f.visible);
}

} // namespace

int main() {
	RInitDesc desc{};
	desc.backend = R_BACKEND_NULL;
	desc.headless = R_TRUE;
	if (!Rinit_ex(&desc)) {
		std::fprintf(stderr, "Raven did not start\n");
		return 1;
	}
	test_kept_page_hides_and_comes_back();
	test_handler_decides();
	test_close_others_and_all();
	test_raven_close_goes_through_panel();
	Rshutdown();
	if (failures) {
		std::fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	std::puts("bottom panel: ok");
	return 0;
}
