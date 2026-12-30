---@meta odin
-- Odin plugin API v1 (docs/plugins.md): LuaLS annotations only, for completion and checks in any
-- editor with lua-language-server. Add this folder to your workspace's `Lua.workspace.library`
-- (the templates' .luarc.json does). At run time `odin` is a global made by odin-plugin-host.
--
-- Every function that talks to the editor is async through coroutines: the call waits (the task
-- yields) until the editor answers, then returns the result or raises the error. Call them from
-- a handler: the main chunk, a command, an event handler, a timer or a tool handler, not from a
-- coroutine you create yourself. Calls marked "does not wait" return at once.
--
-- An error that leaves a handler stops (unloads) the plugin: catch the ones you expect with pcall.
-- A handler that computes for more than 2 s without waiting, or a plugin heap over 64 MB, stops it too.
--
-- Not in the sandbox: io, os, package, debug, dofile, loadfile, string.dump, bytecode, __gc metamethods.

---@class odin
odin = {}

---The host's version ("1.0.0").
---@type string
odin.version = ""

---@class odin.Plugin
---@field id string the manifest's id ("acme.word-count")
---@field dir string the plugin's folder
---@field api integer the plugin API version (1)
---@field settings table<string, any> the settings when the plugin was loaded (odin.config.get has the current ones)
---@field permissions string[] what the user granted

---Who this plugin is.
---@type odin.Plugin
odin.plugin = {}

---Waits `ms` milliseconds (the editor and the other plugins go on).
---@param ms integer
function odin.sleep(ms) end

---The time now: Unix seconds, with milliseconds (there is no `os` library in the sandbox).
---@return number
function odin.time() end

---A local date / time as text, strftime-style ("%Y-%m-%d %H:%M"; %a %A %b %B %c %d %H %I %j %m %M %p
---%S %U %w %W %x %X %y %Y %Z %%).
---@param format? string "%Y-%m-%d %H:%M:%S"
---@param time? number Unix seconds (now)
---@return string
function odin.date(format, time) end

-- ---------------------------------------------------------------- commands

---@class odin.commands
odin.commands = {}

---@class odin.CommandOptions
---@field title? string shown in the command palette (else the manifest's [contributes] commands title)

---Registers a command. Its id must start with the plugin's id and a dot. It shows in the command
---palette (with the manifest's title and keybinding) and can be run with odin.commands.execute.
---What `fn` returns (a JSON-like value) is the command's result. Does not wait.
---@param id string "acme.word-count.show"
---@param fn fun(args: table): any
---@param opts? odin.CommandOptions|string
function odin.commands.register(id, fn, opts) end

---Runs a command and returns its result: one of this plugin's, or, with the permission `commands`, one of
---the editor or of another plugin (not those only the user may run: managing plugins, answering a bot's
---question, losing work).
---@param id string
---@param args? table
---@return any result
function odin.commands.execute(id, args) end

-- ---------------------------------------------------------------- workspace (permission fs:workspace / fs:any)

---@class odin.workspace
odin.workspace = {}

---The workspace's folders (absolute paths). No permission needed.
---@return string[]
function odin.workspace.folders() end

---A file's text. A relative path is in the workspace ("src/main.go"; "api/src/x.go" in a multi-root
---one). Needs fs:workspace (fs:any outside the workspace's folders); the plugin's own folder is always readable.
---@param path string
---@return string text
function odin.workspace.read(path) end

---Writes a file (its folders made). Needs fs:workspace (fs:any outside the workspace).
---@param path string
---@param text string
---@return boolean
function odin.workspace.write(path, text) end

---@class odin.FindOptions
---@field limit? integer at most this many (500; up to 5000)

---The workspace's files whose path matches `glob` ("**/*.lua", "*.md", "src/**"; "" every file),
---as shown in the workspace (relative). Build folders (node_modules, target, .git…) are skipped.
---@param glob string
---@param opts? odin.FindOptions
---@return string[]
function odin.workspace.find(glob, opts) end

---@class odin.SearchOptions
---@field regex? boolean
---@field case? boolean match case
---@field word? boolean whole words
---@field glob? string only the files matching it ("*.go, !vendor/**")
---@field limit? integer at most this many hits (200)

---@class odin.SearchHit
---@field path string relative to the workspace
---@field line integer 1-based
---@field column integer 1-based, in bytes
---@field text string the line (trimmed)

---Searches the workspace's files for `query`.
---@param query string
---@param opts? odin.SearchOptions
---@return odin.SearchHit[]
function odin.workspace.search(query, opts) end

---Not available yet in v1: use odin.events.on("file_saved", fn).
---@param glob string
function odin.workspace.watch(glob) end

-- ---------------------------------------------------------------- editor

---@class odin.editor
odin.editor = {}

---@class odin.Document
---@field path string "" for an untitled one
---@field name string
---@field language string
---@field modified boolean
---@field untitled boolean
---@field line integer the caret, 1-based
---@field column integer 1-based
---@field lines integer
---@field text? string with { text = true }; nil without the permission to read it (fs:workspace, fs:any outside the workspace)

---The document in front, nil when none.
---@param opts? { text?: boolean }
---@return odin.Document|nil
function odin.editor.active(opts) end

---@class odin.Position
---@field line integer 1-based
---@field column integer 1-based, in bytes

---@class odin.Selection
---@field start odin.Position
---@field end odin.Position
---@field text? string nil without the permission to read the document (fs:workspace / fs:any)

---The selections of the document in front ({} when none is open).
---@return odin.Selection[]
function odin.editor.selections() end

---@class odin.Edit
---@field text string
---@field range? { start: odin.Position, end: odin.Position } else the selection, else at the caret

---Edits the document in front (one undo step). Needs fs:workspace for a file of the workspace.
---@param edit odin.Edit
---@return boolean
function odin.editor.edit(edit) end

---Not available yet in v1.
---@param spec table
function odin.editor.decorate(spec) end

---Not available yet in v1.
---@param spec table
function odin.editor.diagnostics(spec) end

-- ---------------------------------------------------------------- ui

---@class odin.ui
odin.ui = {}

---@class odin.StatusItem
---@field id? string several items per plugin ("main")
---@field text string "" hides it
---@field tooltip? string
---@field command? string run when clicked

---@class odin.ui.status
odin.ui.status = {}
---Shows (or updates) an item in the status bar. Does not wait.
---@param item odin.StatusItem
function odin.ui.status.set(item) end
---Removes an item. Does not wait.
---@param id? string
function odin.ui.status.clear(id) end

---@class odin.ui.title
odin.ui.title = {}
---Shows (or updates) an item in the title bar. Does not wait.
---@param item odin.StatusItem
function odin.ui.title.set(item) end
---@param id? string
function odin.ui.title.clear(id) end

---@class odin.ui.sidebar
odin.ui.sidebar = {}
---Shows (or updates) a section of the sidebar: its items as in a panel (docs/reference.md, "External
---panels"), each may run a `command`. Does not wait.
---@param section table { id, title, items }
function odin.ui.sidebar.set(section) end
---@param id? string
function odin.ui.sidebar.clear(id) end

---@class odin.PickItem
---@field label string
---@field detail? string a second line
---@field description? string at the right
---@field value? any yours, returned with the item

---@class odin.PickOptions
---@field title? string
---@field placeholder? string

---A quick pick (a modal list with a filter): the item chosen (the string, or the item table), nil when cancelled.
---@param items (string|odin.PickItem)[]
---@param opts? odin.PickOptions
---@return string|odin.PickItem|nil
function odin.ui.quickpick(items, opts) end

---@class odin.InputOptions
---@field value? string
---@field placeholder? string
---@field title? string
---@field password? boolean

---An input box: the text typed, nil when cancelled.
---@param prompt string
---@param opts? odin.InputOptions
---@return string|nil
function odin.ui.input(prompt, opts) end

---A toast at the bottom right. Does not wait.
---@param text string
---@param kind? "info"|"error"
function odin.ui.toast(text, kind) end

---@class odin.ui.modal
odin.ui.modal = {}

---@class odin.ModalSpec
---@field title? string
---@field body string plain text
---@field buttons? string[] up to 4 ({ "OK" }); the last one is the default

---A modal with a text and buttons: the button clicked, nil when dismissed (Esc).
---@param spec odin.ModalSpec
---@return string|nil
function odin.ui.modal.open(spec) end

---Closes this plugin's open modal (answered nil). Does not wait.
function odin.ui.modal.close() end

---@class odin.ui.inbox
odin.ui.inbox = {}
---An item in the Inbox. Does not wait.
---@param item { title: string, body?: string, id?: string }
function odin.ui.inbox.add(item) end

-- ---------------------------------------------------------------- events

---@class odin.events
odin.events = {}

---@alias odin.EventKind
---| "file_saved"         # data: path, dir, file.path, file.name, file.rel
---| "file_opened"
---| "workspace_switched"
---| "session_started"    # with ai:sessions
---| "session_ended"      # with ai:sessions
---| "activity_changed"   # with ai:sessions; data: counts
---| "pipeline_failed"
---| "pipeline_passed"
---| "build_failed"
---| "container_unhealthy"
---| "container_exited"
---| "config_changed"     # data: key, value (this plugin's setting)
---| string

---Calls `fn(data)` on every event of that kind (each call a task of its own).
---@param kind odin.EventKind
---@param fn fun(data: table)
---@return integer handle for odin.events.off
function odin.events.on(kind, fn) end

---@param handle integer
---@return boolean removed
function odin.events.off(handle) end

-- ---------------------------------------------------------------- timers

---@class odin.timer
odin.timer = {}

---Calls `fn` once after `ms`.
---@param ms integer
---@param fn fun()
---@return integer id
function odin.timer.after(ms, fn) end

---Calls `fn` every `ms` (at least 50).
---@param ms integer
---@param fn fun()
---@return integer id
function odin.timer.every(ms, fn) end

---@param id integer
---@return boolean cancelled
function odin.timer.cancel(id) end

-- ---------------------------------------------------------------- config (the manifest's [settings])

---@class odin.config
odin.config = {}

---A setting (Settings › Plugins, [plugins."<id>"] in editor.toml, else the manifest's default);
---all of them without a key.
---@param key? string
---@return any
function odin.config.get(key) end

---Changes a setting (the plugin gets a config_changed event).
---@param key string
---@param value any
---@return boolean
function odin.config.set(key, value) end

-- ---------------------------------------------------------------- secrets (permission secrets)

---@class odin.secrets
odin.secrets = {}
---In the system's keychain, for this plugin only.
---@param key string
---@return string|nil
function odin.secrets.get(key) end
---@param key string
---@param value string
---@return boolean
function odin.secrets.set(key, value) end
---@param key string
---@return boolean
function odin.secrets.delete(key) end

-- ---------------------------------------------------------------- process (permission process:spawn)

---@class odin.process
odin.process = {}

---@class odin.ProcessResult
---@field code integer
---@field stdout string
---@field stderr string

---Runs a program to its end (the workspace's folder by default).
---@param spec { command: string[], cwd?: string, input?: string }
---@return odin.ProcessResult
function odin.process.spawn(spec) end

---Not available yet in v1.
---@param pid integer
function odin.process.kill(pid) end

-- ---------------------------------------------------------------- http (permission network:<host>)

---@class odin.http
odin.http = {}

---@class odin.HttpRequest
---@field url string https://<a granted host>/...
---@field method? string "GET"
---@field headers? table<string, string>
---@field body? string
---@field timeout? integer seconds (30)

---@param request odin.HttpRequest
---@return { status: integer, body: string }
function odin.http.request(request) end

-- ---------------------------------------------------------------- ai (bots; ai:sessions for send / activity / delegate)

---@class odin.ai
odin.ai = {}

---@class odin.ai.tools
odin.ai.tools = {}

---@class odin.ToolSpec
---@field name string "lookup": bots call it as <plugin>_<tool> ("acme_jira-lite_lookup"; 64 characters at most)
---@field title? string
---@field description string
---@field input_schema? table a JSON schema
---@field read_only? boolean it changes nothing
---@field handler fun(args: table): any what the bot gets back (text, or { text = ..., isError = true })

---A tool bots can call on every engine (through Odin's MCP server). Everything in odin.ai needs ai:sessions.
---@param spec odin.ToolSpec
---@return boolean
function odin.ai.tools.register(spec) end

---@param name string
function odin.ai.tools.unregister(name) end

---Sends a message to a bot (`to`) or a session (`session`, an id of odin.ai.activity).
---@param spec { to?: string, session?: string, text: string, files?: string[] }
function odin.ai.send(spec) end

---What the bots are doing: { items, counts, ... }.
---@param spec? { workspace?: string, session?: string }
---@return table
function odin.ai.activity(spec) end

---Gives a bot a task, in the background.
---@param spec { bot: string, task: string, context?: string, files?: string[], isolate?: boolean, engine?: string, model?: string }
function odin.ai.delegate(spec) end

-- ---------------------------------------------------------------- log (the Plugin Log)

---@class odin.log
odin.log = {}
---@param ... any
function odin.log.debug(...) end
---@param ... any
function odin.log.info(...) end
---@param ... any
function odin.log.warn(...) end
---@param ... any
function odin.log.error(...) end

return odin
