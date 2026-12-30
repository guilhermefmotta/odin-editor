-- the words of a text: runs of letters, digits, apostrophes and hyphens (UTF-8 letters count)
local M = {}

function M.count(text)
	local n = 0
	for _ in text:gmatch("[%w\128-\255][%w\128-\255'%-]*") do n = n + 1 end
	return n
end

return M
