local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local mode, bin, prefix = arg[1], arg[2], arg[3]
assert(mode == "session" or mode == "rollback", "expected session or rollback")
local binary = D.command({ "realpath", bin })
local S = T.suite(mode .. " rehearsal")

local function isfile(path) return P.run({ "test", "-f", path }).code == 0 end
local function executable(path) return path and path ~= "" and P.run({ "test", "-x", path }).code == 0 end

local function sources()
    if prefix and prefix ~= "" then
        return prefix .. "/share/tamlinux/shell", prefix .. "/bin/tam-shell", prefix .. "/bin/tam-menu",
            prefix .. "/share/tamlinux/menu/default.jsonc"
    end
    local sibling = "../tam-stem"
    if mode == "rollback" and not isfile(sibling .. "/src/desktop/shell/host/dock_start.py") then sibling = "../tamlinux" end
    local root = D.command({ "realpath", sibling })
    local default = mode == "rollback" and root .. "/src/desktop/menu/default.jsonc"
    return root .. "/src/desktop/shell", root .. "/src/commands/tam-shell/tam-shell",
        root .. "/src/desktop/menu/tam-menu", default and isfile(default) and default
            or D.command({ "realpath", "tests/menu.jsonc" })
end

S.test("start, switch controls and restore the session", function()
    D.pane()
    local rollback = mode == "rollback"
    local qs, ipc
    if rollback then
        qs = os.getenv("TAMLINUX_QUICKSHELL") or P.run({ "which", "quickshell" }).stdout:gsub("\n+$", "")
        ipc = os.getenv("TAMLINUX_QUICKSHELL_IPC") or P.run({ "which", "qs" }).stdout:gsub("\n+$", "")
        if not executable(qs) or not executable(ipc) then T.skip("quickshell/qs unavailable") end
    end
    local shell, shell_bin, menu_bin, default = sources()
    local host = shell .. "/host"
    if rollback and not isfile(shell .. "/bar/default-layout.json") then
        T.skip("Quickshell assets unavailable, pass a legacy prefix")
    end
    local have_host = isfile(host .. "/dock_start.py") and executable(shell_bin) and executable(menu_bin)
    if rollback and (not have_host or not isfile(host .. "/session_start.py")) then T.skip("host scripts unavailable") end
    T.ok(have_host, "tam-stem host scripts unavailable")
    T.with_tempdir(function(dir)
        local env = D.env()
        local private_bin, config = dir .. "/bin", dir .. "/config/tamlinux/shell"
        env.HOME, env.XDG_CONFIG_HOME = dir .. "/home", dir .. "/config"
        env.PYTHONDONTWRITEBYTECODE = "1"
        env.TAMLINUX_SURFACE_OWNER = nil
        env.TAMLINUX_DOCK, env.TAMLINUX_MENU_DEFAULT = binary, default
        D.checked({ "mkdir", "-p", private_bin, config, env.HOME })
        if rollback then
            env.XDG_CACHE_HOME, env.XDG_STATE_HOME = dir .. "/cache", env.HOME .. "/.local/state"
            D.checked({ "mkdir", "-p", env.XDG_CACHE_HOME })
            env.TAMLINUX_QUICKSHELL, env.TAMLINUX_QUICKSHELL_IPC, env.TAMLINUX_SHELL_DIR = qs, ipc, shell
            env.TAMLINUX_BAR_EXCLUSIVE, env.TAMLINUX_OUTPUT, env.QT_QPA_PLATFORM = "1", "all", "wayland"
            env.TAMLINUX_BAR = nil
        end
        for name, path in pairs({ ["tam-dock"] = binary, ["tam-shell"] = shell_bin, ["tam-menu"] = menu_bin }) do
            D.checked({ "ln", "-s", path, private_bin .. "/" .. name })
        end
        env.PATH = private_bin .. ":" .. env.PATH
        D.headless(dir, "", 1, function(_, spawn, pane)
            local opts = { env = env, clear_env = true, timeout = 5 }
            local layout, settings, owner = config .. "/layout.json", config .. "/settings.json", config .. "/owner"
            local flag = env.HOME .. "/.local/state/tamlinux/toggles/bar-off"
            local start = { "/usr/bin/python3", "-IB", host .. "/dock_start.py" }
            local function shell_call(namespace, ...)
                return D.command({ "tam-shell", namespace, ... }, opts)
            end
            local function menu(...)
                return D.command({ "tam-menu", ... }, opts)
            end
            local function panel(owner_name, widget)
                T.eq(shell_call(owner_name, "toggle", widget), "ok")
                T.eq(shell_call(owner_name, "hide", widget), "ok")
            end
            local function ping()
                local argv = rollback and { "tam-menu", "ping" } or { binary, "menu", "ping" }
                local r = P.run(argv, opts)
                return r.code == 0 and (not rollback or r.stdout:gsub("\n+$", "") == "ok")
            end
            local function ready(proc)
                T.ok(D.wait_until(ping, rollback and 10 or 5), P.read(proc.err_path) .. P.read(proc.out_path))
            end
            local function area(wanted)
                local last
                local bar_size = not rollback and 34 or nil
                T.ok(D.wait_until(function()
                    last = D.checked({ pane, "msg", "-S", env.TAM_PANE_SOCKET, "monitors" }, opts)
                    return D.work_area(last, "HEADLESS-1", bar_size) == wanted
                end, rollback and 8 or 5), ("expected %s work area\n%s"):format(wanted, last or ""))
            end
            local function position(edge)
                T.eq(shell_call("tamlinux-shell", "setBarPosition", edge), edge)
                area(edge)
            end
            local function visible(reservation)
                T.eq(shell_call("tamlinux-shell", "setBar", "off"), "hidden")
                T.ok(isfile(flag))
                area("full")
                T.eq(shell_call("tamlinux-shell", "toggleBar"), "shown")
                T.ok(not isfile(flag))
                if reservation then area(reservation) end
            end
            local function no_dock()
                T.ok(P.run({ binary, "menu", "ping" }, opts).code ~= 0, "dock still responded")
            end

            if rollback then P.write(owner, "tam-dock\n") end
            local dock = spawn(start)
            ready(dock)
            T.ok(isfile(layout) and isfile(settings), "dock did not seed shared settings")
            area("top")
            if rollback then
                T.contains(menu("status"), "owner=tam-dock")
                T.eq(menu("summon", "root"), "ok")
                T.eq(menu("close"), "ok")
            else
                T.eq(shell_call("menu", "ping"), "ok")
                T.contains(shell_call("menu", "status"), "owner=tam-dock")
            end
            panel("tamlinux.panels", "fred.clock")
            position("bottom")
            if not rollback then
                position("top")
                local controls = ('"fred.keyboard",'):rep(31) .. '"fred.keyboard"'
                P.write(layout .. ".tmp", ([[{"layout":{"left":[%s],"center":[%s],"right":[%s]},
                  "centerAnchor":"fred.keyboard","position":"top"}]]):format(controls, controls, controls))
                assert(os.rename(layout .. ".tmp", layout))
                for _, edge in ipairs({ "bottom", "top", "bottom", "top" }) do position(edge) end
                local expected_layout, expected_settings = P.read(layout), P.read(settings)
                local socket = D.command({ "find", env.XDG_RUNTIME_DIR .. "/tam-dock", "-name", "*.sock", "-type", "s", "-print", "-quit" })
                T.ok(socket ~= "", "dock had no control socket before SIGTERM")
                D.stop(dock, 0)
                T.eq(P.run({ "test", "-e", socket }).code, 1)
                no_dock()
                area("full")
                dock = spawn(start)
                ready(dock)
                T.eq(P.read(layout), expected_layout)
                T.eq(P.read(settings), expected_settings)
                area("top")
                T.eq(shell_call("menu", "ping"), "ok")
                panel("tamlinux.panels", "fred.clock")
                D.stop(dock, 0)
                return
            end

            T.contains(P.read(layout), '"position": "bottom"')
            T.eq(shell_call("tamlinux-shell", "toggleBarTransparency"), "transparent")
            T.contains(P.read(layout), '"transparent": true')
            visible("bottom")
            D.stop(dock, 0)
            no_dock()
            area("full")
            P.write(owner, "quickshell\n")
            local standby = P.run(start, opts)
            T.eq(standby.code, 0, standby.stderr)
            T.contains(standby.stdout .. standby.stderr, "standing by")
            no_dock()

            env.TAMLINUX_SERVICES, env.TAMLINUX_PANELS = "menu,panels", "audio,bluetooth,network,power"
            local legacy = spawn({ "/usr/bin/python3", "-IB", host .. "/session_start.py" })
            env.TAMLINUX_SERVICES, env.TAMLINUX_PANELS = nil, nil
            ready(legacy)
            area("bottom")
            local function log() return P.read(legacy.err_path) .. P.read(legacy.out_path) end
            T.not_contains(log(), "bar-layout-unreadable")
            T.not_contains(log(), "settings-unreadable")
            T.contains(log(), "position=bottom transparent=true")
            local status = menu("status")
            T.ok(status ~= "")
            T.not_contains(status, "owner=tam-dock")
            T.eq(menu("summon", "root"), "ok")
            T.eq(menu("close"), "ok")
            panel("tamlinux-shell", "tamlinux.audio")
            position("top")
            T.contains(P.read(layout), '"position": "top"')
            T.eq(shell_call("tamlinux-shell", "toggleBarTransparency"), "opaque")
            T.contains(P.read(layout), '"transparent": false')
            visible()
            T.contains(log(), "bar-hidden false")
            D.stop(legacy)
            area("full")

            P.write(owner, "tam-dock\n")
            dock = spawn(start)
            ready(dock)
            area("top")
            T.eq(menu("ping"), "ok")
            panel("tamlinux.panels", "fred.clock")
            D.stop(dock, 0)
            area("full")
        end, { env = env })
    end)
end)

local ok = S.run()
os.exit(ok and 0 or 1)
