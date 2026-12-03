local ffi = require("ffi")
local process = require("tam_test.process")
local M = {}
ffi.cdef[[
struct tam_test_winsize { unsigned short rows, columns, x, y; };
int tam_test_openpty(int *master, int *slave, char *name, const void *term,
                     const struct tam_test_winsize *size) __asm__("openpty");
long tam_test_pty_read(int fd, void *data, unsigned long size) __asm__("read");
int tam_test_pty_fcntl(int fd, int command, ...) __asm__("fcntl");
]]
local C = ffi.C

-- Capture a bounded transcript from a child with all three descriptors on a PTY.
function M.capture(argv, opts)
    opts = opts or {}
    local master, slave = ffi.new("int[1]"), ffi.new("int[1]")
    local size = ffi.new("struct tam_test_winsize", { opts.rows or 24, opts.cols or 80 })
    assert(C.tam_test_openpty(master, slave, nil, nil, size) == 0, "openpty failed")
    local fd = master[0]
    local function start()
        assert(C.tam_test_pty_fcntl(fd, 4, ffi.cast("int", 2048)) == 0, "cannot enable nonblocking PTY reads")
        return process.spawn(argv, { terminal = { master = fd, slave = slave[0] },
            env = opts.env, clear_env = opts.clear_env, cwd = opts.cwd })
    end
    local ok, handle = pcall(start)
    C.close(slave[0])
    if not ok then C.close(fd); error(handle, 0) end
    local chunks, bytes = {}, 0
    local limit = opts.limit or 4000000
    local deadline = process.now() + (opts.timeout or 10)
    local buffer = ffi.new("char[65536]")
    local truncated = false
    while process.now() < deadline do
        local n = tonumber(C.tam_test_pty_read(fd, buffer, math.min(65536, limit - bytes + 1)))
        if n > 0 then
            if bytes + n > limit then
                chunks[#chunks + 1] = ffi.string(buffer, limit - bytes)
                truncated = true
                break
            end
            chunks[#chunks + 1] = ffi.string(buffer, n)
            bytes = bytes + n
        elseif n == 0 or ffi.errno() == 5 then
            break
        elseif ffi.errno() == 11 then
            if handle:poll() ~= nil then break end
            process.sleep(0.005)
        elseif ffi.errno() ~= 4 then
            C.close(fd)
            handle:finish()
            error("cannot read PTY", 2)
        end
    end
    C.close(fd)
    -- EOF can precede waitpid visibility by a scheduler tick.
    while not truncated and handle:poll() == nil and process.now() < deadline do
        process.sleep(0.005)
    end
    local result = handle:finish()
    return { code = result.code, output = table.concat(chunks), truncated = truncated,
        timed_out = not truncated and process.now() >= deadline }
end

return M
