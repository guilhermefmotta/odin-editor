// The marketplace's install / update / kill-switch steps (docs/plans/plugins.md G2), without UI so
// the tests drive them: download a version's package (cached in <config>/cache/plugins/), check it
// (SHA-256, Ed25519 signature, the pinned publisher key, the manifest matches the index entry), work
// out the permissions to approve (all of them on install, only the new ones on an update), then
// install it through the store and pin the publisher's key. The kill switch disables the installed
// versions the index revoked. Blocking (downloads): worker threads only.
//
// Publisher keys are pinned under the id's first part ("acme" of "acme.docker-tools"), which the
// index's and the manifest's `publisher` must both say: a plugin cannot escape its publisher's pinned
// key by naming another publisher.
//
// In the editor the plugin manager installs (PluginManager::install_staged: it asks for the permissions
// and applies what the plugin adds): the steps here are stage_prepared (a worker), pin_publisher (after
// the user said yes, before the files are in place) and installed_from_index. commit() is the three
// with the store's own, for the tests. Every operation reads state.json afresh (a Store of its own).
#pragma once

#include "plugins/plugin_index.hpp"
#include "plugins/plugin_verify.hpp"
#include "plugins/plugin_store.hpp"

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace ed::plugins {

struct MarketPaths {
	fs::path store = default_store_dir();     // <config>/plugins
	fs::path keys = KeyStore::default_path(); // <config>/plugins/keys.json
	fs::path packages = files_cache_dir();    // <config>/cache/plugins
	// what the kill switch disabled: <store>/revoked.json { "<id>": { "version", "reason", "was_enabled" } }
	fs::path revoked() const { return store / "revoked.json"; }
	static fs::path default_store_dir();
	static fs::path files_cache_dir();
};

// an installed plugin, as the marketplace sees it
struct MarketInstalled {
	std::string version, source;
	bool enabled = true;
	std::vector<std::string> granted;
	std::string revoked; // the kill switch's reason when it disabled this version ("" none)
};
std::map<std::string, MarketInstalled> installed_plugins(const MarketPaths& paths);

struct Prepared {
	bool ok = false;
	std::string error;
	bool key_changed = false; // refused only because the publisher's key changed (the user may accept it)
	std::string id, version, publisher, publisher_key;
	IndexVersion source;      // the index entry it was checked against
	std::string package;      // the verified bytes
	Manifest manifest;
	std::string readme;       // README.md, "" when none
	Verdict verdict;
	std::vector<std::string> permissions;     // everything the version asks for
	std::vector<std::string> new_permissions; // what is not granted yet (all of it on a first install)
};

// downloads (or reads the cached copy of) a version and checks it; `accept_key`: the user accepted the
// publisher's new key
Prepared prepare(const IndexPlugin& plugin, const IndexVersion& version, const Fetcher& fetch, const MarketPaths& paths,
	bool accept_key = false);

// must the user be asked before this install? `ask`: what the caller wants (false: the tests' installs).
// A marketplace install ("index") is always asked, and its update when it wants permissions it was not
// given. The editor's bypass-permissions switch is about the engines' tool prompts and is not asked here
bool must_ask(std::string_view source, bool ask, bool installed, const std::vector<std::string>& new_permissions);

// the prepared package verified again (against the keys pinned now) and unpacked, ready for the store's
// commit; nullopt and `error` otherwise
std::optional<Staged> stage_prepared(const Prepared& prepared, const MarketPaths& paths, std::string& error);
// its publisher's key pinned, checked against the one pinned now; false (nothing to install then) when
// another key was pinned meanwhile, or it cannot be written
bool pin_publisher(const Prepared& prepared, const MarketPaths& paths, std::string& error);
// after the store has it: what the kill switch kept of the version it replaced goes, and the plugin is
// enabled again as the user had it
void installed_from_index(const std::string& id, const MarketPaths& paths);

// installs a prepared package granting `granted`, pins the publisher key; false and `error` otherwise.
// The package is verified again against the keys pinned now: another plugin of the publisher may have
// been installed since prepare()
bool commit(const Prepared& prepared, const std::vector<std::string>& granted, const MarketPaths& paths, std::string* error = nullptr);

// (a plugin that is gone: forget_revoked)
bool uninstall(const std::string& id, const MarketPaths& paths, std::string* error = nullptr);
void forget_revoked(const std::string& id, const MarketPaths& paths);
// why the installed version is off for good: the kill switch's reason ("" it is not)
std::string revoked_reason(const std::string& id, const MarketPaths& paths);
// false for a version the kill switch disabled (only an update brings it back)
bool set_enabled(const std::string& id, bool enabled, const MarketPaths& paths);

// the installed plugins: id -> version (`index_only`: those installed from the index, the ones it updates)
std::map<std::string, std::string> installed_versions(const MarketPaths& paths, bool index_only);

// disables the installed versions the index revoked, whatever their source; what it disabled now. A
// version the index no longer revokes gets back the state it had
std::vector<Revoked> apply_kill_switch(const Index& index, const MarketPaths& paths);

} // namespace ed::plugins
