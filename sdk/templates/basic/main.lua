-- A first Odin plugin (docs/plugins.md). Run it from its folder:
--   odin-editor --plugin-dev .
-- Saving this file loads it again; its lines go to the Plugin Log (Plugins: Show Plugin Log).

local greeting = odin.config.get("greeting") or "Hello"

odin.commands.register("you.hello.greet", function(args)
	local name = args.name or odin.ui.input("Who should I greet?", { value = "world" })
	if not name then return nil end -- cancelled
	odin.ui.toast(greeting .. ", " .. name .. "!")
	return { greeted = name }
end)

odin.ui.status.set({ id = "hello", text = "👋 Hello", tooltip = "Hello: Greet", command = "you.hello.greet" })

odin.events.on("config_changed", function(data)
	if data.key == "greeting" then greeting = odin.config.get("greeting") end
end)

odin.log.info("ready")
