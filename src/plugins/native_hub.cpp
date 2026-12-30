#include "plugins/native_hub.hpp"

#include "app/editor_app.hpp"
#include "app/status_bar.hpp"
#include "core/files.hpp"
#include "core/log.hpp"
#include "core/raven.hpp"
#include "editor/document.hpp"
#include "editor/document_manager.hpp"
#include "editor/language_files.hpp"
#include "plugins/plugin_consent.hpp"
#include "remote/host.hpp"
#include "remote/remote_plugins.hpp"
#include "remote/target.hpp"
#include "workspace/workspace.hpp"

#include <cstdio>
#include <format>
#include <utility>

namespace ed::plugins {

struct NativeHub::Running {
	std::shared_ptr<NativePlugin> plugin; // null while its folder is staged on a remote
};

namespace {

const char* token_name(int token) {
	switch (token) {
	case R_TOKEN_COMMENT: return "comment";
	case R_TOKEN_STRING: return "string";
	case R_TOKEN_NUMBER: return "number";
	case R_TOKEN_KEYWORD: return "keyword";
	case R_TOKEN_TYPE: return "type";
	case R_TOKEN_FUNCTION: return "function";
	case R_TOKEN_DIRECTIVE: return "directive";
	case R_TOKEN_PUNCTUATION: return "punctuation";
	default: return "text";
	}
}

Json strings_json(const std::vector<std::string>& list) {
	Json out = Json::array();
	for (const std::string& s : list) out.push(s);
	return out;
}

} // namespace

NativeHub::NativeHub(EditorApp& app) : app_(app) {}

NativeHub& native_hub(EditorApp& app) {
	// lives as long as the process (shutdown() stops the programs)
	static NativeHub* hub = new NativeHub(app);
	return *hub;
}

// ---- languages ----

int NativeHub::load_languages(const std::string& id, const fs::path& dir, const std::vector<LanguageDecl>& languages, std::vector<std::string>& errors) {
	if (languages.empty()) return 0;
	Json list = Json::array();
	for (const LanguageDecl& l : languages) {
		Json j = Json::object({ { "id", l.id }, { "extensions", strings_json(l.extensions) }, { "filenames", strings_json(l.filenames) } });
		if (!l.grammar.empty()) j.set("grammar", l.grammar);
		if (!l.configuration.empty()) j.set("configuration", l.configuration);
		list.push(std::move(j));
	}
	const int n = langfiles::register_plugin_languages(id, dir, list, errors);
	refresh_documents();
	return n;
}

void NativeHub::unload_languages(const std::string& id) {
	if (langfiles::registered(id).empty()) return;
	langfiles::unregister_owner(id);
	refresh_documents();
}

void NativeHub::refresh_documents() {
	for (const auto& doc : app_.docs().all())
		if (doc && !doc->path().empty()) doc->set_language(langfiles::language_for_path(doc->path()));
	app_.status_bar().refresh(); // its language name
}

// ---- native programs ----

std::shared_ptr<NativePlugin> NativeHub::native(const std::string& id) const {
	const auto it = running_.find(id);
	return it == running_.end() ? nullptr : it->second->plugin;
}

bool NativeHub::start_native(LoadSpec load, const NativeMap& map, const std::vector<std::string>& declared, std::string& error) {
	const std::string id = load.id;
	stop_native(id);
	if (!native_allowed(declared, load.granted, error)) return false;

	HostClient& host = HostClient::of(app_);
	NativeSpec spec;
	spec.id = id;
	spec.name = load.name;
	spec.version = load.version;
	spec.granted = load.granted;
	const fs::path dir = load.dir;

	auto running = std::make_shared<Running>();
	std::weak_ptr<Running> weak = running;
	HostClient::Program program;
	program.request = [weak](const std::string& method, Json params, std::function<void(bool, const Json&)> done) {
		const auto r = weak.lock();
		if (!r || !r->plugin) {
			if (done) done(false, Json("the plugin is not running"));
			return;
		}
		r->plugin->request(method, std::move(params), [done = std::move(done)](RpcResult result) {
			post_ui([done, result = std::move(result)] {
				if (done) done(result.ok(), result.ok() ? result.result : Json(result.error->message));
			});
		});
	};
	program.event = [weak](const std::string& kind, Json data) {
		if (const auto r = weak.lock(); r && r->plugin) r->plugin->send_event(kind, std::move(data));
	};
	host.attach(std::move(load), std::move(program));
	spec.settings = host.settings(id);
	running_[id] = running;

	const std::vector<WorkspaceRoot> roots = app_.workspace().roots().list();
	const fs::path root = roots.empty() ? fs::path() : roots.front().path;
	if (remote::is_remote_path(root)) {
		// the program of the remote's platform, staged and run there
		const remote::Located where = remote::host_for(root);
		if (!where.host || !where.host->connected()) {
			running_.erase(id);
			host.program_state(id, HostClient::ProgramState::Failed, "the workspace's remote is not connected");
			return true; // (it is said, and started when the remote is back: PluginManager)
		}
		std::weak_ptr<bool> alive = alive_;
		std::shared_ptr<remote::Host> there = where.host;
		remote::stage_native_plugin(there, dir, id, spec.version, map, [this, alive, id, weak, spec, there, root](remote::Result<std::string> staged) mutable {
			post_ui([this, alive, id, weak, spec, there, root, staged = std::move(staged)]() mutable {
				const auto a = alive.lock();
				const auto running = weak.lock();
				if (!a || !*a || !running) return; // stopped meanwhile
				if (!staged.ok()) {
					running_.erase(id);
					HostClient::of(app_).program_state(id, HostClient::ProgramState::Failed, staged.error->message);
					return;
				}
				spec.argv = { staged.value };
				spec.dir = remote::remote_plugin_dir(there->server_executable(), id, spec.version);
				spec.cwd = files::generic(root);
				HostClient::of(app_).program_dir(id, spec.dir);
				launch(id, running, std::move(spec), remote::remote_spawner(there));
			});
		});
		return true;
	}
	const NativeResolution r = resolve_native(map, native_platform(), dir);
	if (!r.ok()) {
		running_.erase(id);
		host.program_state(id, HostClient::ProgramState::Failed, r.error);
		return true;
	}
	spec.argv = { files::generic(r.exe) };
	spec.dir = files::generic(dir);
	spec.cwd = root.empty() ? spec.dir : files::generic(root);
	launch(id, running, std::move(spec), local_spawner());
	return true;
}

void NativeHub::launch(const std::string& id, const std::shared_ptr<Running>& running, NativeSpec spec, Spawner spawner) {
	std::weak_ptr<bool> alive = alive_;
	std::weak_ptr<Running> weak = running;
	// on the UI thread, while this start is the one that counts
	auto ui = [this, alive, id, weak](std::function<void(HostClient&)> what) {
		post_ui([this, alive, id, weak, what = std::move(what)] {
			const auto a = alive.lock();
			const auto it = running_.find(id);
			if (a && *a && it != running_.end() && it->second == weak.lock()) what(HostClient::of(app_));
		});
	};
	NativePlugin::Callbacks cb;
	cb.on_request = [ui, id](const std::string& method, const Json& params, RpcPeer::Reply reply) {
		ui([id, method, params, reply](HostClient& host) {
			host.program_request(id, method, params, [reply](bool ok, Json value) {
				reply(ok ? RpcResult::success(std::move(value)) : RpcResult::failure(kRpcInternal, value.is_string() ? value.as_string() : value.dump()));
			}, [reply](bool, Json why) { reply(RpcResult::failure(kRpcDenied, why.as_string())); });
		});
	};
	cb.on_notification = [ui, id](const std::string& method, const Json& params) {
		if (method == "host.ready") return; // a hello: plugin.load's answer is what counts
		ui([id, method, params](HostClient& host) {
			host.program_request(id, method, params, {}, {});
		});
	};
	cb.on_state = [ui, id](NativeState state, const std::string& message) {
		ui([id, state, message](HostClient& host) {
			using S = HostClient::ProgramState;
			switch (state) {
			case NativeState::Running: host.program_state(id, S::Running, {}); break;
			case NativeState::Restarting: host.program_state(id, S::Restarting, message); break;
			case NativeState::Disabled: host.program_state(id, S::GaveUp, message); break;
			case NativeState::Starting:
			case NativeState::Stopped: break;
			}
		});
	};
	cb.on_stderr = [ui, id](std::string_view text) {
		ui([id, text = std::string(text)](HostClient& host) { host.program_log(id, "warn", text); });
	};
	running->plugin = NativePlugin::create(std::move(spec), std::move(cb), std::move(spawner));
	std::string error;
	if (running->plugin->start(error)) return;
	running_.erase(id);
	HostClient::of(app_).program_state(id, HostClient::ProgramState::Failed, error);
}

void NativeHub::stop_native(const std::string& id, bool wait) {
	const auto it = running_.find(id);
	if (it == running_.end()) return;
	std::shared_ptr<NativePlugin> plugin = std::move(it->second->plugin);
	running_.erase(it);
	if (!plugin) return;
	if (wait) plugin->stop();
	else run_async_slow([plugin] { plugin->stop(); }); // it gets a second to end by itself
}

void NativeHub::shutdown() {
	*alive_ = false;
	auto all = std::exchange(running_, {});
	for (auto& [id, r] : all)
		if (r->plugin) r->plugin->stop();
}

void NativeHub::ask_native_approval(ConsentSheet& sheet, const Manifest& m, const fs::path& dir, std::function<void(bool)> done) {
	const NativeResolution r = resolve_native(m.native, native_platform(), dir, false);
	const std::string platform = r.platform.empty() ? native_platform() : r.platform;
	ConsentRequest q;
	q.title = std::format("Run the native code of {}?", m.name);
	q.subtitle = std::format("Version {} \xC2\xB7 by {}", m.version, m.publisher);
	q.badge = kNativeBadge;
	q.sections.push_back({ "IT RUNS", { r.relative.empty() ? "Nothing on this computer: it has no program for " + platform : std::format("{}  ({})", r.relative, platform) }, true });
	q.note = native_approval_text(m.name, m.publisher, platform, r.relative);
	q.allow = "Allow";
	q.deny = "Don't Allow";
	sheet.ask(std::move(q), std::move(done));
}

// ---- EDITOR_RUN ----

bool NativeHub::test(const std::string& what) {
	if (what == "langdump") {
		Document* doc = app_.docs().current();
		if (!doc) {
			std::fprintf(stderr, "[plugins] language: no document\n");
			return true;
		}
		const std::string language = Rtext_editor_get_language(doc->editor());
		std::fprintf(stderr, "[plugins] language %s: %s\n", doc->path().filename().string().c_str(), language.empty() ? "(none)" : language.c_str());
		// the first line's tokens, as the editor colors them
		const char* text = Rtext_editor_get_text(doc->editor());
		std::string first = text ? std::string(text) : std::string();
		first = first.substr(0, first.find('\n'));
		RTokenSpan spans[64];
		int count = 0;
		Rsyntax_tokenize_line(language.c_str(), first.c_str(), static_cast<int>(first.size()), 0, spans, 64, &count);
		std::string out;
		for (int i = 0; i < count; ++i)
			if (spans[i].token != R_TOKEN_TEXT)
				out += std::format(" {}={}", token_name(spans[i].token), first.substr(static_cast<size_t>(spans[i].start), static_cast<size_t>(spans[i].end - spans[i].start)));
		std::fprintf(stderr, "[plugins] tokens:%s\n", out.c_str());
		return true;
	}
	if (what == "nativedump") {
		for (const auto& [id, r] : running_)
			std::fprintf(stderr, "[plugins] native %s: %s pid=%lld restarts=%d\n", id.c_str(), r->plugin ? to_string(r->plugin->state()) : "staging",
				r->plugin ? r->plugin->pid() : 0LL, r->plugin ? r->plugin->restarts() : 0);
		if (running_.empty()) std::fprintf(stderr, "[plugins] native: none\n");
		return true;
	}
	return false;
}

} // namespace ed::plugins
