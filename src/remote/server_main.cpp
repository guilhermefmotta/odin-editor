// odin-server: the remote server alone (docs/remote.md), built from the editor's sources
// without the interface (no Raven, no X11 / Vulkan): what dist/remote/<os>-<arch>/odin-server is
// on a headless machine. Started as `odin-editor --remote-server`, like the editor itself.
#include "core/crash.hpp"
#include "core/files.hpp"
#include "core/crash_upload.hpp"
#include "daemon/daemon.hpp"
#include "mcp/mcp_server.hpp"
#include "remote/host_routines.hpp"
#include "remote/server.hpp"
#include "remote/protocol.hpp"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
	ed::files::utf8_process(); // Windows: paths with accents (core/files)
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--remote-server") == 0) {
			// crash reports in this host's <config>/logs/crashes, its log odin-server.log; Sentry only
			// when this host's privacy.json says so
			ed::crash_upload::start_process("server", "odin-server");
			ed::remote::install_host_routines(); // daemon/*: the routines service of this host
			const int code = ed::remote::run_server_args(argc, argv);
			ed::crash_upload::end_process();
			return code;
		}
		// the MCP server a Claude on the remote starts: its calls reach the editor through the
		// server's bridge (ODIN_IPC, docs/remote.md "Editor bridge")
		if (std::strcmp(argv[i], "--mcp") == 0) return ed::mcp::run_stdio();
		// the routines' background service on this host (docs/remote.md, "Routines on the host")
		if (std::strcmp(argv[i], "--daemon") == 0) {
			ed::crash_upload::start_process("daemon", nullptr);
			const int code = ed::daemon::run();
			ed::crash_upload::end_process();
			return code;
		}
		// hidden: a deliberate crash (tests/crash_end_to_end.cmake, docs/crash-reporting.md)
		if (std::strncmp(argv[i], "--crash-test", 12) == 0 && ed::crash::crash_test_allowed()) {
			ed::crash_upload::start_process("server", "odin-server");
			ed::crash::crash_now(argv[i][12] == '=' ? argv[i] + 13 : "segv");
		}
		if (std::strcmp(argv[i], "--daemon-status") == 0) return ed::daemon::print_status();
		if (std::strcmp(argv[i], "--daemon-stop") == 0) return ed::daemon::stop();
		if (std::strcmp(argv[i], "--version") == 0) {
			std::printf("odin-server %s (protocol %d)\n", ed::remote::version(), ed::remote::kProtocolVersion);
			return 0;
		}
	}
	std::fprintf(stderr, "usage: %s --remote-server | --mcp | --daemon | --daemon-status | --daemon-stop | --version\n", argv[0]);
	return 2;
}
