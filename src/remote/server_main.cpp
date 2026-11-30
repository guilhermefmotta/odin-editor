// custom_editor_server: the remote server alone (docs/remote.md), built from the editor's sources
// without the interface (no Raven, no X11 / Vulkan): what dist/remote/<os>-<arch>/custom_editor is
// on a headless machine. Started as `custom_editor --remote-server`, like the editor itself.
#include "remote/server.hpp"
#include "remote/protocol.hpp"

#include <cstdio>
#include <cstring>

int main(int argc, char** argv) {
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--remote-server") == 0) return ed::remote::run_server();
		if (std::strcmp(argv[i], "--version") == 0) {
			std::printf("custom_editor remote server %s (protocol %d)\n", ed::remote::version(), ed::remote::kProtocolVersion);
			return 0;
		}
	}
	std::fprintf(stderr, "usage: %s --remote-server | --version\n", argv[0]);
	return 2;
}
