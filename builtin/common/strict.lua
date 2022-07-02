local getinfo, rawget, rawset = debug.getinfo, rawget, rawset

function core.global_exists(name)
	if type(name) ~= "string" then
		error("core.global_exists: " .. tostring(name) .. " is not a string")
	end
	return rawget(_G, name) ~= nil
end


local meta = {}
local declared = {}
-- Key is source file, line, and variable name; seperated by NULs
local warned = {}

function meta:__newindex(name, value)
	if declared[name] then
		return
	end
	local info = getinfo(2, "Sl")
	local desc = ("%s:%d"):format(info.short_src, info.currentline)
	local warn_key = ("%s\0%d\0%s"):format(info.source, info.currentline, name)
	if not warned[warn_key] and info.what ~= "main" and info.what ~= "C" then
		core.log("warning", ("Assignment to undeclared global %q inside a function at %s.")
				:format(name, desc))
		warned[warn_key] = true
	end
	rawset(self, name, value)
	declared[name] = true
end


function meta:__index(name)
	if declared[name] then
		return
	end
	local info = getinfo(2, "Sl")
	local warn_key = ("%s\0%d\0%s"):format(info.source, info.currentline, name)
	if not warned[warn_key] and info.what ~= "C" then
		core.log("warning", ("Undeclared global variable %q accessed at %s:%s")
				:format(name, info.short_src, info.currentline))
		warned[warn_key] = true
	end
end

setmetatable(_G, meta)


if string.buffer then
	local setmetatable = setmetatable
	local new_unsafe_buffer = string.buffer.new
	local unsafe_buffers = setmetatable({}, {__mode = "k"})

	-- Note: Mods can still get access to the Buffer metatable
	local Buffer = {__metatable = "buffer"}
	Buffer.__index = Buffer

	-- Functions that shouldn't return anything
	for _, name in ipairs({"reset", "free", "put", "putf", "set"}) do
		Buffer[name] = function(self, ...)
			-- Discard return values in case the functions start returning
			-- values in the future.
			local real_buf = unsafe_buffers[self]
			real_buf[name](real_buf, ...)
		end
	end

	-- Functions that return safe values
	for _, name in ipairs({"get", "tostring"}) do
		Buffer[name] = function(self, ...)
			local real_buf = unsafe_buffers[self]
			return real_buf[name](real_buf, ...)
		end
	end

	Buffer.__tostring = Buffer.tostring

	string.buffer = {}
	function string.buffer.new()
		local proxy = {}
		unsafe_buffers[proxy] = new_unsafe_buffer()
		setmetatable(proxy, Buffer)
		return proxy
	end
end
