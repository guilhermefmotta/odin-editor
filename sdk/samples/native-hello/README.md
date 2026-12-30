# Native Hello

A native-executable Odin plugin in plain C (no toolchain beyond a C compiler). It shows the escape
hatch of `docs/plans/plugins.md` (B2): the manifest's `native` table names a program per platform,
Odin starts it and speaks the same line-delimited JSON-RPC 2.0 as `odin-plugin-host` (G3).

- `odin.native-hello.greet`: answers with a message (and a toast).
- `odin.native-hello.count`: asks the editor for `README.md` (`workspace.read`): in a remote
  workspace the file is read on the remote.
- `odin.native-hello.write`: writes `native-hello.txt` in the workspace (`workspace.write`).
- `crash` / `hang`: exercise the crash policy (3 restarts in 5 minutes, then disabled) and the time
  budget.

Native code is trusted code: the plugin declares the `native` permission, and Odin asks before it
runs ("Runs native code"). Build with `./build.sh`.
