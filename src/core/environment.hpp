// The process environment the editor needs before it starts, per platform.
//
// PATH: the editor runs git, claude, language servers and debug adapters by
// name. Started from a terminal it inherits that shell's PATH; started from the
// Finder, the Dock, a desktop launcher or the Start menu it gets a minimal one
// (macOS: /usr/bin:/bin:/usr/sbin:/sbin), where Homebrew, npm, nvm, cargo and
// ~/.local/bin are missing. So on macOS and Linux the PATH of the user's login
// shell is read once ($SHELL -l), and on every platform the usual install
// folders that exist are appended:
//   macOS / Linux: ~/.local/bin ~/.claude/local ~/.npm-global/bin ~/.bun/bin
//                  ~/.cargo/bin ~/go/bin ~/.volta/bin the newest ~/.nvm node,
//                  /opt/homebrew/bin /usr/local/bin
//   Windows:       %USERPROFILE%\.local\bin (Claude's installer) %APPDATA%\npm
//                  Git for Windows (cmd), %LOCALAPPDATA%\Programs\...
//
// Vulkan on macOS: MoltenVK from Homebrew is keg-only, outside the folders the
// loader searches; RAVEN_VULKAN_LIBRARY points Raven at it when no copy is
// bundled (an .app carries its own in Contents/Frameworks).
#pragma once

#include <string>

namespace ed::environment {

// call first thing in main, before any thread starts
void prepare();

// tells the user why the editor cannot start: a message box on Windows (a GUI
// program has no console), an alert on macOS, zenity / stderr on Linux
void fatal(const std::string& message);

} // namespace ed::environment
