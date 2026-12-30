-- Save Watch: an on-save event handler. Every file_saved event reads the file, counts the saves,
-- reports lines with trailing whitespace and TODOs (a toast, the Plugin Log) and keeps a status item.
local saves, total = {}, 0

odin.events.on("file_saved", function(data)
	local path = data.path
	if not path then return end
	total = total + 1
	saves[path] = (saves[path] or 0) + 1
	local ok, text = pcall(odin.workspace.read, path) -- a file outside the workspace is not ours: skip it
	if not ok then
		odin.log.debug("not read:", text)
		return
	end
	local trailing, todos, n = 0, 0, 0
	for line in (text .. "\n"):gmatch("(.-)\r?\n") do
		n = n + 1
		if line:find("[ \t]+$") then trailing = trailing + 1 end
		if line:find("TODO") then todos = todos + 1 end
	end
	odin.log.info(string.format("saved %s (%d lines, save #%d): %d trailing, %d TODO", data["file.rel"] or path, n, saves[path], trailing, todos))
	if todos > 0 and odin.config.get("warn_todo") then
		odin.ui.toast(string.format("%s still has %d TODO%s", data["file.name"] or path, todos, todos == 1 and "" or "s"))
	end
	odin.ui.status.set({ id = "saves", text = "💾 " .. total, tooltip = "Saves this session (Save Watch)", command = "odin-samples.save-watch.stats" })
end)

odin.commands.register("odin-samples.save-watch.stats", function()
	local lines = {}
	for path, n in pairs(saves) do lines[#lines + 1] = string.format("%3d  %s", n, path) end
	table.sort(lines)
	odin.ui.modal.open({ title = "Saves this session", body = #lines > 0 and table.concat(lines, "\n") or "Nothing saved yet." })
	return { total = total, files = saves }
end)
