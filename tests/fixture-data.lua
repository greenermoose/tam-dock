local here = debug.getinfo(1, "S").source:match("^@(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local ffi = require("ffi")
ffi.cdef[[unsigned int umask(unsigned int mask);]]

local M = { D = D }

function M.private()
    ffi.C.umask(63) -- 077
end

function M.series(count, fn)
    local values = {}
    for i = 0, count - 1 do values[i + 1] = tostring(fn(i)) end
    return "[" .. table.concat(values, ",") .. "]"
end

function M.dates(start, count, step, format)
    return M.series(count, function(i) return ("%q"):format(os.date("!" .. format, start + i * step)) end)
end

return M
