// custom_editor_server: the remote server alone (docs/remote.md), built from the editor's sources
// without the interface (no Raven, no X11 / Vulkan): what dist/remote/<os>-<arch>/custom_editor is
// on a headless machine. Started as `custom_editor --remote-server`, like the editor itself.
#include "daemon/daemon.hpp"
#include "mcp/mcp_server.hpp"
#include "remote/host_routines.hpp"
#include "remote/server.hpp"
#include "remote/protocol.hpp"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--remote-server") == 0) {
			ed::remote::install_host_routines(); // daemon/*: the routines service of this host
			return ed::remote::run_server_args(argc, argv);
		}
		// the MCP server a Claude on the remote starts: its calls reach the editor through the
		// server's bridge (CUSTOM_EDITOR_IPC, docs/remote.md "Editor bridge")
		if (std::strcmp(argv[i], "--mcp") == 0) return ed::mcp::run_stdio();
		// the routines' background service on this host (docs/remote.md, "Routines on the host")
		if (std::strcmp(argv[i], "--daemon") == 0) return ed::daemon::run();
		if (std::strcmp(argv[i], "--daemon-status") == 0) return ed::daemon::print_status();
		if (std::strcmp(argv[i], "--daemon-stop") == 0) return ed::daemon::stop();
		if (std::strcmp(argv[i], "--version") == 0) {
			std::printf("custom_editor remote server %s (protocol %d)\n", ed::remote::version(), ed::remote::kProtocolVersion);
			return 0;
		}
	}
	std::fprintf(stderr, "usage: %s --remote-server | --mcp | --daemon | --daemon-status | --daemon-stop | --version\n", argv[0]);
	return 2;
}
