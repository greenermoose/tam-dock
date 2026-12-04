local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local S = T.suite("clipboard-panel")

S.test("watch captures text and skips sensitive, toggle opens and closes, clear empties", function()
    T.with_tempdir(function(runtime)
        D.headless(runtime, 'tp.monitor{ output = "HEADLESS-1", scale = 1 }\n', 1, function(env, spawn)
            local state_dir = runtime .. "/state"
            env.XDG_STATE_HOME = state_dir
            env.TAMLINUX_CLOCK_OFFLINE = "1"
            env.TAMLINUX_WEATHER_OFFLINE = "1"
            env.TAMLINUX_TIDES_OFFLINE = "1"
            env.TAMLINUX_BAR_LAYOUT = here .. "/../data/dock-layout.json"

            local dock = spawn({ "build/tam-dock", "--menu", "tests/menu.jsonc", "--menu-control" })
            local function dock_cmd(args)
                return P.run(args, { env = env, clear_env = true, timeout = 5 })
            end

            T.ok(D.wait_until(function()
                local r = dock_cmd({ "build/tam-dock", "menu", "ping" })
                return r.code == 0 and r.stdout:find("ok", 1, true) ~= nil
            end, 5), "tam-dock control socket did not become ready")

            -- Initially empty and closed
            local st0 = D.checked({ "build/tam-dock", "clipboard", "status" }, { env = env, clear_env = true, timeout = 5 })
            T.eq(st0:gsub("%s+$", ""), "closed 0")

            -- Copy ordinary text; watcher should record it
            D.checked({ "build/tam-copy", "hello from headless test" }, { env = env, clear_env = true, timeout = 5 })
            T.ok(D.wait_until(function()
                local r = dock_cmd({ "build/tam-dock", "clipboard", "status" })
                return r.code == 0 and r.stdout:gsub("%s+$", "") == "closed 1"
            end, 5), "clipboard watcher did not capture ordinary text")

            -- Copy sensitive text; watcher must skip it
            D.checked({ "build/tam-copy", "--sensitive", "super secret password" }, { env = env, clear_env = true, timeout = 5 })
            D.checked({ "build/tam-copy", "second ordinary item" }, { env = env, clear_env = true, timeout = 5 })
            T.ok(D.wait_until(function()
                local r = dock_cmd({ "build/tam-dock", "clipboard", "status" })
                return r.code == 0 and r.stdout:gsub("%s+$", "") == "closed 2"
            end, 5), "clipboard watcher did not record second item or leaked sensitive item")

            -- Toggle open, verify status, toggle closed
            D.checked({ "build/tam-dock", "clipboard", "toggle" }, { env = env, clear_env = true, timeout = 5 })
            local st_open = D.checked({ "build/tam-dock", "clipboard", "status" }, { env = env, clear_env = true, timeout = 5 })
            T.eq(st_open:gsub("%s+$", ""), "open 2")

            D.checked({ "build/tam-dock", "clipboard", "toggle" }, { env = env, clear_env = true, timeout = 5 })
            local st_closed = D.checked({ "build/tam-dock", "clipboard", "status" }, { env = env, clear_env = true, timeout = 5 })
            T.eq(st_closed:gsub("%s+$", ""), "closed 2")

            -- Clear empties history
            D.checked({ "build/tam-dock", "clipboard", "clear" }, { env = env, clear_env = true, timeout = 5 })
            local st_cleared = D.checked({ "build/tam-dock", "clipboard", "status" }, { env = env, clear_env = true, timeout = 5 })
            T.eq(st_cleared:gsub("%s+$", ""), "closed 0")

            local history = P.read(state_dir .. "/tamlinux/clipboard/history.json")
            T.eq(history:gsub("%s+$", ""), "[]")
            T.ok(dock ~= nil)
        end, { wayland = true })
    end)
end)

local ok = S.run()
os.exit(ok and 0 or 1)
