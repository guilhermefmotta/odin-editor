// Settings › Appearance › "Browse VS Code Themes…": a sheet that searches the theme extensions of
// Open VSX (open-vsx.org, the open registry: its public search API, most downloaded first), reads
// each one's .vsix (extension/package.json's contributes.themes, the theme JSONs inside; downloaded
// on a worker, cached in <config>/cache/vscode-themes) and converts its themes (core/vscode_theme)
// into the editor's palette: a card per theme previews it (its surfaces, accent, status colors and a
// C++ sample in its syntax colors) with Install / Use; "Install All", "Use Light + Dark for System"
// (theme_light / theme_dark, theme = "System"). An installed theme is a file in <config>/themes
// (core/theme_library) with a sidecar keeping its name, publisher, license and source; Settings
// lists it like the bundled ones. "Import Theme File…" does the same with a local .json / .tmTheme /
// .vsix. Nothing is sent but the search and the downloads (no telemetry, no account).
#pragma once

#include "app/module.hpp"
#include "core/raven.hpp"
#include "core/theme_xml.hpp"

#include <Raven.h>

#include <deque>
#include <memory>
#include <string>
#include <vector>

namespace ed {

class ModalPanel;
class RichList;

class ThemeGallery : public Module {
public:
	explicit ThemeGallery(EditorApp& app);
	~ThemeGallery() override;
	void init() override;
	void shutdown() override;

	// `from_settings`: Settings › Appearance opens again when the sheet closes
	void open(const std::string& query = {}, bool from_settings = false);
	// a file dialog (empty `path`), then the file's themes in the sheet
	void import_file(const std::string& path = {}, bool from_settings = false);
	// a theme in use and remembered in editor.toml ("System" for the light / dark pair)
	void use(const std::string& name);
	void use_for_system(const std::string& light, const std::string& dark);
	// tests / screenshots: "open[:query]", "search:<q>", "select:<n>", "install:<ns.name>[/<label>]",
	// "installsel:<n>", "system", "import:<path>", "dump"
	void test(const std::string& what);

private:
	struct Variant {
		std::string label, ui_theme;
		theme_xml::Palette palette;
		std::string error; // could not convert
	};
	struct Result {
		std::string ns, name, display, description, version, download, url;
		long long downloads = 0;
		enum class State { None, Loading, Ready, Failed } state = State::None;
		std::string error, license, publisher;
		std::vector<Variant> variants;
		bool local = false; // Import Theme File…
		std::string local_path;
	};

	bool build();
	void search(const std::string& query);
	void fill_list();
	void select(int index);
	void show_selected();
	void fetch(size_t index, bool front);
	void pump();
	void install(size_t result, size_t variant, bool and_use);
	void install_all();
	void system_pair();
	std::string installed_name(const Result& r, const Variant& v) const; // "" not installed
	std::string id_of(const Result& r) const { return r.ns + "." + r.name; }
	int find_result(const std::string& id) const;
	void set_status(const std::string& text);

	static void paint_previews(Rid widget, RPainter* painter, float width, float height, void* user_data);
	static int preview_event(Rid widget, const REvent* event, void* user_data);

	std::unique_ptr<ModalPanel> modal_;
	std::unique_ptr<RichList> list_;
	Rid root_ = R_INVALID_ID, search_ = R_INVALID_ID, status_ = R_INVALID_ID, title_ = R_INVALID_ID, meta_ = R_INVALID_ID;
	Rid previews_ = R_INVALID_ID, system_ = R_INVALID_ID, install_all_ = R_INVALID_ID, note_ = R_INVALID_ID;
	std::vector<Result> results_;
	int selected_ = -1;
	int generation_ = 0;
	std::string query_;
	bool from_settings_ = false;
	Timer search_timer_;
	// the .vsix downloads, one at a time (the selected one first)
	std::deque<std::string> queue_;
	bool fetching_ = false;
	// the preview cards: their buttons where they were painted
	struct Hit {
		float x0, y0, x1, y1;
		size_t variant;
		bool use;
	};
	std::vector<Hit> hits_;
	float scroll_ = 0.0f, content_h_ = 0.0f, view_h_ = 0.0f;
	int hover_ = -1;
	// pending test actions once a result is ready ("install:<id>/<label>")
	std::string pending_install_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
