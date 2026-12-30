-- Jira Lite: a sample AI plugin for Odin (docs/plans/plugins.md P4, the host protocol G3).
--
-- It registers one MCP tool, `acme_jira-lite_lookup`, that every bot can call on every engine (Claude Code,
-- Codex / ACP, Antigravity, Kiro, OpenCode): Odin lists it in its own MCP server and forwards each call
-- here (`ai.tool.call`). It answers from canned data, so it runs anywhere without a network.
-- It also reacts to the activity events: when a bot's turn fails it posts a note to that session.
-- Every odin.ai.* call needs the permission "ai:sessions" (the manifest asks for it; the user approves).

local issues = {
  ["ODN-1"] = { summary = "Login button does nothing on Safari", status = "In Progress", assignee = "ana", kind = "bug" },
  ["ODN-2"] = { summary = "Export the activity as CSV", status = "To Do", assignee = "rui", kind = "feature" },
  ["ODN-3"] = { summary = "Upgrade the CI runners", status = "Done", assignee = "lia", kind = "chore" },
}

local function describe(key, issue)
  return string.format("%s: %s (%s, %s, assignee %s)", key, issue.summary, issue.kind, issue.status, issue.assignee)
end

-- the tool: its definition goes to Odin, its handler stays in the plugin
odin.ai.tools.register({
  name = "lookup", -- bots call it as acme_jira-lite_lookup (<plugin>_<tool>)
  title = "Look up an issue",
  description = "An issue of the team's tracker by its key (ODN-1): summary, kind, status and assignee. "
    .. "Without a key: the open issues.",
  input_schema = {
    type = "object",
    properties = { key = { type = "string", description = "The issue key, e.g. ODN-1" } },
  },
  read_only = true,
  handler = function(args)
    local key = args.key and string.upper(args.key) or nil
    if key == nil or key == "" then
      local lines = {}
      for k, issue in pairs(issues) do
        if issue.status ~= "Done" then table.insert(lines, describe(k, issue)) end
      end
      table.sort(lines)
      return { text = table.concat(lines, "\n") }
    end
    local issue = issues[key]
    if issue == nil then return { text = "No issue " .. key, isError = true } end
    return { text = describe(key, issue) }
  end,
})

-- the activity events: the counts come with the event, the items through odin.ai.activity()
local noted = {}
odin.events.on("activity_changed", function(data)
  if (data.counts.error or 0) == 0 then return end
  local activity = odin.ai.activity({}) -- yields until Odin answers
  for _, item in ipairs(activity.items) do
    if item.state == "error" and item.session ~= "" and not noted[item.session] then
      noted[item.session] = true
      odin.log.info("a bot's turn failed in " .. item.workspace_name .. ": " .. item.title)
      -- a message to the session (sent once it is idle); "@triager ..." would go straight to that bot instead
      -- (refused while the session is busy or closed: tried again on the next event)
      local ok, why = pcall(odin.ai.send, {
        session = item.session,
        text = "That failed. If an issue key is involved, look it up with the tool acme_jira-lite_lookup first.",
      })
      if not ok then
        noted[item.session] = nil
        odin.log.warn("not sent: " .. tostring(why))
      end
    end
  end
end)
