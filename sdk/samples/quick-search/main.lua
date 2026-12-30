-- Quick Search: a command that asks for a query (or takes args.query), searches the workspace and
-- shows the hits in a quick pick; the command's result is the hit chosen ({ path, line, column }).

local function pick(hits, title)
	if #hits == 0 then
		odin.ui.toast("Nothing found")
		return nil
	end
	local items = {}
	for i, h in ipairs(hits) do
		items[i] = { label = h.text, detail = h.path .. ":" .. h.line, description = tostring(h.column), value = h }
	end
	local chosen = odin.ui.quickpick(items, { title = title, placeholder = #hits .. " hits: type to filter…" })
	if not chosen then return nil end
	odin.log.info("chosen", chosen.value.path, chosen.value.line)
	return chosen.value
end

odin.commands.register("odin-samples.quick-search.find", function(args)
	local query = args.query or odin.ui.input("Search the workspace for", { placeholder = "text or a /regex/" })
	if not query or query == "" then return nil end
	local regex = query:match("^/(.+)/$")
	local hits = odin.workspace.search(regex or query, { regex = regex ~= nil, limit = 200, glob = args.glob })
	odin.log.info(string.format("%q: %d hits", query, #hits))
	if args.first then return hits[1] end -- scripted callers: no quick pick
	return pick(hits, "Search: " .. query)
end)

odin.commands.register("odin-samples.quick-search.todos", function()
	return pick(odin.workspace.search("TODO|FIXME", { regex = true, case = true, limit = 500 }), "TODOs")
end)
