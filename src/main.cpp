// Custom Editor - a code editor on the Raven GUI library.
#include "app/editor_app.hpp"
#include "core/profile.hpp"
#include "daemon/daemon.hpp"
#include "daemon/daemon_client.hpp"
#include "daemon/daemon_model.hpp"
#include "mcp/mcp_server.hpp"
#include "remote/protocol.hpp"
#include "remote/host_routines.hpp"
#include "remote/server.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

int main(int argc, char** argv) {
	ed::profile::process_start(); // the clock of EDITOR_PROFILE's startup marks
	// `custom_editor --mcp`: the MCP server Claude Code starts (no window, no Raven)
	// `custom_editor --daemon`: the routines' background service (no window); --daemon-status /
	// --daemon-stop / --daemon-install / --daemon-uninstall control it
	// `custom_editor --remote-server`: the server of remote development, next to the files of a
	// remote machine (docs/remote.md); frames on stdin / stdout, no window, no Raven
	std::string open_inbox;
	std::vector<char*> rest = { argv[0] };
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--mcp") == 0) return ed::mcp::run_stdio();
		if (std::strcmp(argv[i], "--remote-server") == 0) {
			ed::remote::install_host_routines(); // daemon/*: the routines service of this host
			return ed::remote::run_server_args(argc, argv);
		}
		if (std::strcmp(argv[i], "--version") == 0) {
			std::printf("custom_editor %s (remote protocol %d)\n", ed::remote::version(), ed::remote::kProtocolVersion);
			return 0;
		}
		if (std::strcmp(argv[i], "--daemon") == 0) return ed::daemon::run();
		if (std::strcmp(argv[i], "--daemon-status") == 0) return ed::daemon::print_status();
		if (std::strcmp(argv[i], "--daemon-stop") == 0) return ed::daemon::stop();
		if (std::strcmp(argv[i], "--daemon-install") == 0) return ed::daemon::install();
		if (std::strcmp(argv[i], "--daemon-uninstall") == 0) return ed::daemon::uninstall();
		// a notification of the service was clicked: the editor on that inbox item
		if (std::strcmp(argv[i], "--open-inbox") == 0 && i + 1 < argc) {
			open_inbox = argv[++i];
			continue;
		}
		if (const std::string id = ed::daemon::inbox_id_of_url(argv[i]); !id.empty()) {
			open_inbox = id;
			continue;
		}
		rest.push_back(argv[i]);
	}
	if (!open_inbox.empty()) {
		std::string error;
		if (ed::daemon::editor_call("open_inbox", ed::Json::object({ { "id", open_inbox } }), error)) return 0;
		// no editor runs: this one opens on it (inbox/inbox.cpp reads it once started)
#ifdef _WIN32
		_putenv_s("CUSTOM_EDITOR_OPEN_INBOX", open_inbox.c_str());
#else
		::setenv("CUSTOM_EDITOR_OPEN_INBOX", open_inbox.c_str(), 1);
#endif
	}
	rest.push_back(nullptr);
	ed::EditorApp app;
	return app.run(static_cast<int>(rest.size()) - 1, rest.data());
}
