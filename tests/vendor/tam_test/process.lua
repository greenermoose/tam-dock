local ffi = require("ffi")
local bit = require("bit")
local M = {}
ffi.cdef[[
struct tam_test_clock { long sec, nsec; };
int tam_test_clock_gettime(int clock, struct tam_test_clock *time) __asm__("clock_gettime");
int tam_test_nanosleep(const struct tam_test_clock *time, struct tam_test_clock *remaining) __asm__("nanosleep");
char *mkdtemp(char *path);
int fork(void);
int setpgid(int pid, int group);
int waitpid(int pid, int *status, int options);
int kill(int pid, int sig);
int chdir(const char *path);
int open(const char *path, int flags, ...);
int dup2(int fd, int target);
int close(int fd);
int execvp(const char *path, char *const argv[]);
void _exit(int status);
]]
local C = ffi.C

function M.now()
    local time = ffi.new("struct tam_test_clock[1]")
    assert(C.tam_test_clock_gettime(1, time) == 0)
    return tonumber(time[0].sec) + tonumber(time[0].nsec) / 1e9
end

function M.sleep(seconds)
    local whole = math.floor(seconds)
    C.tam_test_nanosleep(ffi.new("struct tam_test_clock", { whole, (seconds - whole) * 1e9 }), nil)
end

function M.tmpdir(prefix)
    local root = os.getenv("TAMLINUX_TEST_SCRATCH") or os.getenv("TMPDIR") or "/tmp"
    local pattern = root .. "/" .. (prefix or "tam-test") .. ".XXXXXX"
    local buffer = ffi.new("char[?]", #pattern + 1, pattern)
    assert(C.mkdtemp(buffer) ~= nil, "cannot create test directory: " .. pattern)
    return ffi.string(buffer)
end

function M.read(path)
    local f = assert(io.open(path, "rb"))
    local data = assert(f:read("*a"))
    assert(f:close())
    return data
end

function M.write(path, data)
    local f = assert(io.open(path, "wb"))
    assert(f:write(data))
    assert(f:close())
end

local function wait(pid, options)
    local status = ffi.new("int[1]")
    local result
    repeat result = C.waitpid(pid, status, options)
    until result >= 0 or ffi.errno() ~= 4
    if result <= 0 then return nil end
    local signal = bit.band(status[0], 127)
    return signal == 0 and bit.rshift(status[0], 8) or -signal
end

function M.remove_tree(path)
    -- Only called on scratch directories created by mkdtemp.
    local quoted = "'" .. path:gsub("'", "'\\''") .. "'"
    local status = os.execute("/bin/rm -rf -- " .. quoted)
    assert(status == 0 or status == true, "cannot remove " .. path)
end

function M.spawn(argv, opts)
    opts = opts or {}
    assert(#argv > 0, "empty subprocess argv")
    local command = {}
    if opts.env then
        command = { "/usr/bin/env" }
        if opts.clear_env then command[#command + 1] = "-i" end
        command[#command + 1] = "--"
        for key, value in pairs(opts.env) do
            assert(key ~= "" and not key:find("=", 1, true), "invalid environment name")
            command[#command + 1] = key .. "=" .. value
        end
    end
    for _, value in ipairs(argv) do command[#command + 1] = value end
    local cargv = ffi.new("char *[?]", #command + 1)
    for i, value in ipairs(command) do
        assert(type(value) == "string" and not value:find("\0", 1, true), "invalid subprocess argument")
        cargv[i - 1] = ffi.cast("char *", value)
    end
    local dir = M.tmpdir("tam-proc")
    local input, output = dir .. "/stdin", dir .. "/stdout"
    local stderr = opts.merge_stderr and output or dir .. "/stderr"
    local prepared, err = pcall(function()
        if opts.stdin ~= nil then M.write(input, opts.stdin) end
        M.write(output, "")
        M.write(stderr, "")
    end)
    if not prepared then M.remove_tree(dir); error(err, 0) end
    local pid = C.fork()
    if pid == 0 then
        if C.setpgid(0, 0) ~= 0 then C._exit(127) end
        if opts.terminal then
            local terminal = opts.terminal
            C.close(terminal.master)
            for fd = 0, 2 do
                if C.dup2(terminal.slave, fd) < 0 then C._exit(127) end
            end
            if terminal.slave > 2 then C.close(terminal.slave) end
        else
            local paths = { opts.stdin ~= nil and input or "/dev/null", output, stderr }
            for i, path in ipairs(paths) do
                -- O_APPEND for outputs that can share the same file.
                local fd = C.open(path, i == 1 and 0 or 1025)
                if fd < 0 or C.dup2(fd, i - 1) < 0 then C._exit(127) end
                if fd ~= i - 1 then C.close(fd) end
            end
        end
        if opts.cwd and C.chdir(opts.cwd) ~= 0 then C._exit(127) end
        C.execvp(command[1], cargv)
        C._exit(127)
    end
    if pid < 0 then M.remove_tree(dir); error("fork failed", 2) end
    C.setpgid(pid, pid)
    local handle = { pid = pid, out_path = output, err_path = stderr }
    function handle:poll()
        if self.code == nil then self.code = wait(pid, 1) end
        return self.code
    end
    function handle:signal(sig)
        C.kill(-pid, sig)
    end
    function handle:finish()
        if self.result then return self.result end
        self:signal(9)
        if self.code == nil then self.code = wait(pid, 0) end
        local ok, out, errout = pcall(function() return M.read(output), M.read(stderr) end)
        M.remove_tree(dir)
        if not ok then error(out, 0) end
        self.result = { code = self.code, stdout = out, stderr = opts.merge_stderr and "" or errout }
        return self.result
    end
    return handle
end

function M.run(argv, opts)
    opts = opts or {}
    local handle = M.spawn(argv, opts)
    local deadline = M.now() + (opts.timeout or 60)
    local timed_out = false
    while handle:poll() == nil do
        if M.now() >= deadline then timed_out = true; break end
        M.sleep(0.005)
    end
    local result = handle:finish()
    result.timed_out = timed_out
    return result
end

return M
