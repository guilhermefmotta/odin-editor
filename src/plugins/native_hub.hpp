// What plugins bring that is not Lua (docs/plans/plugins.md G1, G3, G3b): their languages (grammar
// files, registered with the text editor and removed again, open documents recolored) and their native
// programs (plugins/native_plugin), started on the machine the workspace is on: this one, or the remote of
// an ssh / wsl / container workspace, where the plugin's folder is staged first.
//
// The plugin manager owns the lifecycle and calls in here; what a program asks of the editor goes to
// plugins/host_client, as the Lua plugins' requests do: one check of the permissions, one set of handlers.
#pragma once

#include "plugins/host_client.hpp"
#include "plugins/manifest.hpp"
#include "plugins/native_plugin.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace ed {
class EditorApp;
}

namespace ed::plugins {

namespace fs = std::filesystem;
class ConsentSheet;

class NativeHub {
public:
	explicit NativeHub(EditorApp& app);

	// `[contributes] languages` of the plugin in `dir`; how many are in
	int load_languages(const std::string& id, const fs::path& dir, const std::vector<LanguageDecl>& languages, std::vector<std::string>& errors);
	void unload_languages(const std::string& id);


	// the program of `native` for the workspace's machine, started when `spec.granted` has "native" (else false
	// with the reason). True: on its way (HostClient::state says how it goes, the failure once).
	bool start_native(LoadSpec spec, const NativeMap& native, const std::vector<std::string>& declared, std::string& error);
	// `wait`: until the program ended, 1 s at most (its files are about to be replaced)
	void stop_native(const std::string& id, bool wait = false);
	std::shared_ptr<NativePlugin> native(const std::string& id) const;
	void shutdown();

	// "Runs native code": asked whatever the editor's bypass-permissions switch says (that one is about the
	// engines' tool prompts). For a plugin whose install did not ask it (--plugin-dev).
	void ask_native_approval(ConsentSheet& sheet, const Manifest& manifest, const fs::path& dir, std::function<void(bool allowed)> done);

	// EDITOR_RUN "plugins:<what>": langdump, nativedump; false: not one of these
	bool test(const std::string& what);

private:
	struct Running;
	void refresh_documents();
	void launch(const std::string& id, const std::shared_ptr<Running>& running, NativeSpec spec, Spawner spawner);

	EditorApp& app_;
	std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);
	std::map<std::string, std::shared_ptr<Running>> running_;
};

// the app's hub (made on first use, on the UI thread)
NativeHub& native_hub(EditorApp& app);

} // namespace ed::plugins
