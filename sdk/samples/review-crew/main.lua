-- The plugin's code (docs/plans/plugins.md, G3): run by Odin's plugin host (odin-plugin-host).
-- Its command shows the release checklist in a toast; everything else the plugin adds is data.
odin.commands.register("odin-samples.review-crew.checklist", function()
	local file = odin.config.get("changelog.file") or "CHANGELOG.md"
	odin.ui.toast("Release checklist: tests green, " .. file .. " updated, docs reviewed, tag pushed.")
end)
