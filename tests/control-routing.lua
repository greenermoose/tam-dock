local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local binary = assert(arg[1], "expected tam-dock binary")
local S = T.suite("control-routing")
S.test("menu, panel, bar and indicator routing", function()
    T.with_tempdir(function(runtime)
        D.headless(runtime, "", 1, function(env, spawn)
            local config = env.XDG_CONFIG_HOME .. "/tamlinux/shell"
            D.checked({ "mkdir", "-p", config })
            env.TAMLINUX_BAR_LAYOUT = config .. "/layout.json"
            P.write(env.TAMLINUX_BAR_LAYOUT, [[{
  "centerAnchor": "fred.clock",
  "position": "top",
  "transparent": false,
  "layout": {
    "left": ["tamlinux.menu", "fred.weather"],
    "center": ["fred.clock"],
    "right": ["tamlinux.network", "tamlinux.audio", "tamlinux.power"]
  }
}
]])
            spawn({ binary, "--menu", "tests/menu.jsonc", "--menu-control" })
            local opts = { env = env, clear_env = true, timeout = 5 }
            local function call(...)
                return D.command({ binary, ... }, opts)
            end
            T.ok(D.wait_until(function()
                return P.run({ binary, "menu", "ping" }, opts).code == 0
            end, 5), "dock menu server did not start")
            T.eq(call("menu", "ping"), "ok")
            T.eq(call("menu", "refresh"), "ok")
            T.contains(call("menu", "status"), "owner=tam-dock")

            T.eq(call("menu", "summon", "root"), "ok")
            T.eq(call("menu", "toggle", "root"), "ok")
            T.eq(call("menu", "close"), "ok")

            T.eq(call("shell", "refreshIndicators"), "1")
            T.eq(call("shell", "toggle", "fred.clock"), "ok")
            T.eq(call("shell", "hide", "fred.clock"), "ok")
            T.eq(call("shell", "toggle", "fred.monitor"), "ok")
            T.eq(call("shell", "hide", "tamlinux.display"), "ok")
            T.eq(call("shell", "summon", "tamlinux.disk-speedtest"), "ok")
            T.eq(call("shell", "hide", "tamlinux.disk-speedtest"), "ok")

            T.eq(call("shell", "togglePanelAt", "right", "1"), "tamlinux.network")
            T.eq(call("shell", "hide", "tamlinux.network"), "ok")
            T.eq(call("shell", "togglePanelAt", "right", "9"), "unknown")

            T.eq(call("shell", "call", "tamlinux.power", "togglePercentage"), "ok")
            T.eq(call("shell", "call", "tamlinux.network", "showQr"), "ok")
            T.eq(call("shell", "call", "tamlinux.network", "speedTest"), "ok")
            T.eq(call("shell", "hide", "tamlinux.network"), "ok")
            T.eq(call("shell", "call", "tamlinux.network", "bogus"), "unknown")

            T.eq(call("shell", "setBarPosition", "bottom"), "bottom")
            T.contains(P.read(env.TAMLINUX_BAR_LAYOUT), '"position": "bottom"')
            T.eq(call("shell", "setBarPosition", "top"), "top")
            T.eq(call("shell", "setBarPosition", "left"), "unknown")

            T.eq(call("shell", "toggleBarTransparency"), "transparent")
            T.contains(P.read(env.TAMLINUX_BAR_LAYOUT), '"transparent": true')
            T.eq(call("shell", "toggleBarTransparency"), "opaque")

            T.eq(call("shell", "setBar", "off"), "hidden")
            T.eq(P.run({ "test", "-f", env.HOME .. "/.local/state/tamlinux/toggles/bar-off" }).code, 0)
            T.eq(call("shell", "toggleBar"), "shown")
            T.eq(P.run({ "test", "-f", env.HOME .. "/.local/state/tamlinux/toggles/bar-off" }).code, 1)
        end)
    end)
end)
local ok = S.run()
os.exit(ok and 0 or 1)
