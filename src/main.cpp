// Custom Editor - a code editor on the Raven GUI library.
#include "app/editor_app.hpp"
#include "mcp/mcp_server.hpp"

#include <cstring>

int main(int argc, char** argv) {
	// `custom_editor --mcp`: the MCP server Claude Code starts (no window, no Raven)
	for (int i = 1; i < argc; ++i) {
		if (std::strcmp(argv[i], "--mcp") == 0) return ed::mcp::run_stdio();
	}
	ed::EditorApp app;
	return app.run(argc, argv);
}
