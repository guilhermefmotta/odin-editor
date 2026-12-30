-- GitHub Status: a sample plugin (tests/fixtures/plugins-index). Shows the open pull requests in the status bar.
local odin = require("odin")

local function refresh()
	local token = odin.secrets.get("github-token")
	local reply = odin.http.request({ url = "https://api.github.com/search/issues?q=is:pr+is:open+author:@me", token = token })
	local count = reply and reply.json and reply.json.total_count or 0
	odin.ui.status.set({ id = "prs", text = "PRs " .. count, tooltip = "Your open pull requests", command = "odin.gh-status.refresh" })
end

odin.commands.register("odin.gh-status.refresh", refresh)
refresh()
