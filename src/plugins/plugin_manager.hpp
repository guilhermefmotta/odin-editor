// Plugins in the running editor (docs/plans/plugins.md, G1): the editor module `app.plugins()`.
//
// It reads the installed plugins (plugin_store) and applies each enabled one's [contributes] to the
// editor's own loaders, every item tagged with the plugin's id so disabling or uninstalling it takes
// it out at once, without a restart:
//   themes        the theme library (Odin XML as is, VS Code JSON converted by the theme importer)
//   snippets      palette commands "Snippet: …" for the files of their language (plugin_snippets)
//   keybindings   default keys of a command (the user's keybindings.json still wins)
//   commands      palette entries; running one starts the plugin in the plugin host (host_client)
//   engines       ACP engines in the engine registry
//   bots          the team (as the editor's own bots: every engine gets them)
//   skills        <config>/skills (Odin's own skills, which every engine gets), marked as the plugin's
//   lsp, dap, run, flows, routines, mcp   the live registry the loaders read (plugin_contrib)
//   settings      a group of Settings › Plugins (core/config_plugins)
// Activation events (onStartup, onCommand, onLanguage, onEvent, workspaceContains) start a plugin with code in
// the plugin host. One that failed stays off until the user starts it again (restart). A plugin the marketplace's
// kill switch disabled is never applied nor enabled. --plugin-dev folders are applied the same way, over an
// installed plugin of the same id.
// Every install, whatever it comes from, goes through install_staged: the consent sheet (plugin_consent)
// with the permissions, unless nothing new is asked. The bypass-permissions switch has no say in it.
// A project's .odin/plugins.toml recommendations are offered (a toast, the modal), never installed.
//
// The Plugins modal (ui/panels/plugins.xml, plugin_manager_modal.cpp): the installed list, a
// plugin's details (contributions, permissions, settings), Enable / Disable / Uninstall / Restart, Install
// from File… / URL…, and the Browse tab (plugin_browse).
#pragma once

#include "app/module.hpp"
#include "core/command_registry.hpp"
#include "core/json.hpp"
#include "core/raven.hpp"
#include "plugins/manifest.hpp"
#include "plugins/plugin_store.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ed {

namespace fs = std::filesystem;

class Document;
class PluginsModal;
namespace plugins {
class ConsentSheet;
class HostClient;
} // namespace plugins

class PluginManager : public Module {
public:
	explicit PluginManager(EditorApp& app);
	~PluginManager() override;
	void init() override;
	void shutdown() override;

	plugins::Store& store() { return *store_; }
	// the installed plugins and the --plugin-dev ones (these over an installed one of the same id)
	std::vector<plugins::Installed> list() const;
	std::optional<plugins::Installed> installed(const std::string& id) const;

	// --- installing (the modal's buttons) ---
	// a .odinplugin, a plugin folder or its odin-plugin.toml ("" asks with a file dialog); asks to approve its permissions
	void install_from_file(const std::string& path = {});
	// a .odinplugin's URL ("" asks for it); downloaded on a worker, then as from a file
	void install_from_url(const std::string& url = {}, bool ask = true);
	struct InstallOptions {
		std::string source = "file"; // state.json's: file, folder, url, index
		std::string origin;
		bool ask = true;             // false: the tests' (a marketplace install asks all the same, plugins::must_ask)
		std::string note;            // small print of the consent sheet
		std::function<bool(std::string& error)> before_commit; // after the user's yes, before its files are in place
		std::function<void(bool ok, const std::string& error)> done; // once, on the UI thread; "cancelled": the user said no
	};
	// asks for the permissions, then installs the staged package and applies it. Returns at once
	void install_staged(plugins::Staged staged, InstallOptions options);
	void install(const fs::path& path, InstallOptions options); // (stages it first)

	// --- the installed ones ---
	// false (and it says why) for one the kill switch disabled, a broken one, a --plugin-dev one
	bool set_enabled(const std::string& id, bool enabled);
	// its code loaded again in the plugin host (after it failed)
	void restart(const std::string& id);
	// it changed on disk (the kill switch): taken out, applied again when it may be
	void sync(const std::string& id);
	// the marketplace's kill switch disabled the installed version: why ("" not revoked)
	std::string revoked(const std::string& id) const;
	bool uninstall(const std::string& id, bool ask);

	// what a plugin has in effect now
	struct Applied {
		std::string id, name;
		fs::path dir;
		std::vector<std::string> themes;   // theme names in the library
		std::vector<std::string> commands; // its declared commands' ids
		std::vector<std::string> snippets; // snippet command ids
		std::vector<std::string> keybound; // commands it gave keys to
		std::vector<std::string> engines;  // engine ids in the registry
		std::vector<std::string> bots;     // teammate ids
		std::vector<std::string> skills;   // skill folders in <config>/skills
		std::vector<std::string> lsp, dap, run, mcp, flows;
		std::string routines;
		std::vector<std::string> warnings; // what could not be applied
		bool activated = false;            // its code was started (plugin host: HostClient::state says how it is)
	};
	const Applied* applied(const std::string& id) const;

	plugins::HostClient& host() const;
	// an activation event: every enabled plugin with code that starts on it (and `wants` takes) is loaded in the host
	void activation_event(const std::string& event, const std::function<bool(const plugins::Installed&)>& wants = {});

	// the plugins this workspace's .odin/plugins.toml recommends that are not installed
	std::vector<std::string> recommended_missing() const;
	const std::vector<std::string>& recommended() const { return recommended_; }

	// the Plugins modal
	void open();
	// the consent sheet is up
	bool asking() const;

	// EDITOR_RUN "plugins:…": install:<path>, list, disable:<id>, enable:<id>, uninstall:<id>, open,
	// close, select:<n>, browse, installed, palette:<text>, snippet:<command id>, ask:<path> (an install that
	// asks), consent, approve, cancel, restart:<id>, event:on…; the rest is the plugin host's (HostClient::test)
	void test(const std::string& command);

	// (pure, tests) the files a plugin's [contributes] names exist in its folder: problems ("" none)
	static std::vector<std::string> check_files(const plugins::Manifest& m, const fs::path& dir);

private:
	friend class PluginsModal;
	void apply_all();
	void apply(const plugins::Installed& plugin);
	void remove(const std::string& id);
	void apply_themes(const plugins::Installed& p, Applied& a);
	void apply_snippets(const plugins::Installed& p, Applied& a);
	void apply_commands(const plugins::Installed& p, Applied& a);
	void apply_keybindings(const plugins::Installed& p, Applied& a);
	void apply_engines(const plugins::Installed& p, Applied& a);
	void apply_skills(const plugins::Installed& p, Applied& a);
	void apply_live(const plugins::Installed& p, Applied& a);
	void refresh_bots();
	void refresh_loaders(); // run targets, routines, debug adapters, language servers
	void start_events();    // onStartup, workspaceContains and the open files' languages
	void language_event(const Document& doc);
	void insert_snippet(const std::string& command_id);
	void apply_settings(const plugins::Installed& p);
	void run_command(const std::string& plugin, const std::string& command, const Json& args, CommandRegistry::Done done);
	void start_code(const plugins::Installed& p, const std::string& why);
	void follow_workspace(); // the code runs on the workspace's machine (this one, or its remote)
	void apply_dev(const plugins::Installed& p);
	bool workspace_contains(std::string_view glob) const;
	void read_recommendations();
	void changed(); // the modal shows it
	void finish_install(plugins::Staged staged, const InstallOptions& options);
	std::string cannot_install(const plugins::Manifest& m) const; // "" it can

	std::unique_ptr<plugins::Store> store_;
	std::unique_ptr<plugins::ConsentSheet> consent_;
	std::map<std::string, plugins::Installed> dev_; // --plugin-dev
	std::unique_ptr<PluginsModal> modal_;
	std::map<std::string, Applied> applied_;
	std::map<std::string, plugins::Installed> installed_; // the applied ones' manifests (not read again per event)
	std::vector<std::string> lsp_changed_; // server ids that came or went since refresh_loaders
	// the snippets behind each snippet command
	struct SnippetCommand {
		std::string plugin;
		std::vector<std::string> languages;
		std::string body;
	};
	std::map<std::string, SnippetCommand> snippet_commands_;
	// a command's default keys before a plugin's keybinding changed them (restored when it goes)
	std::map<std::string, std::string> keys_before_;
	// a command's keys a plugin gives it (the plugin, the keys)
	std::map<std::string, std::pair<std::string, std::string>> keys_from_;
	std::vector<std::string> recommended_;
	std::set<std::string> offered_roots_; // recommendations offered once per folder
	int signal_id_ = -1;
	Timer machine_timer_;           // a remote workspace: is its machine there (again)?
	bool machine_connected_ = true;
	std::set<std::string> native_allowed_; // --plugin-dev plugins whose native code the user allowed, this run
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
};

} // namespace ed
