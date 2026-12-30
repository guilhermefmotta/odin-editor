-- Word Count: a status bar item with the time and the number of words of the document in front,
-- updated every few seconds and on every save; clicking it shows the counts in a modal.
local words = require("words")

local function refresh()
	local doc = odin.editor.active({ text = true })
	local text = "no document"
	if doc and doc.text then
		local n = words.count(doc.text)
		text = string.format("%d word%s", n, n == 1 and "" or "s")
	end
	if odin.config.get("clock") then text = odin.date("%H:%M") .. "  ·  " .. text end
	odin.ui.status.set({ id = "count", text = "✎ " .. text, tooltip = "Word Count: Count Words in the Document",
		command = "odin-samples.word-count.count" })
end

odin.commands.register("odin-samples.word-count.count", function()
	local doc = odin.editor.active({ text = true })
	if not doc or not doc.text then
		odin.ui.toast("No document is open")
		return nil
	end
	local result = { words = words.count(doc.text), lines = doc.lines, characters = utf8.len(doc.text) or #doc.text }
	odin.ui.modal.open({ title = "Word Count", body = string.format("%s\n\n%d words · %d lines · %d characters",
		doc.name, result.words, result.lines, result.characters), buttons = { "OK" } })
	return result
end)

odin.timer.every(5000, refresh)
odin.events.on("file_saved", refresh)
refresh()
