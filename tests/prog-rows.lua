local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local binary = assert(arg[1], "expected tam-dock binary")
local S = T.suite("progressive rows")

S.test("wide, middle and narrow outputs choose the matching row", function()
    D.pane()
    T.with_tempdir(function(runtime)
        local env = D.env()
        env.HOME, env.XDG_CONFIG_HOME = runtime .. "/home", runtime
        env.XDG_CACHE_HOME, env.XDG_STATE_HOME, env.XDG_DATA_HOME = runtime, runtime, runtime
        env.TAMLINUX_BIN = runtime .. "/bin"
        local helpers = runtime .. "/helpers"
        D.checked({ "mkdir", "-p", env.HOME, env.TAMLINUX_BIN, helpers })
        local function link(src, dst)
            D.checked({ "ln", "-s", D.command({ "realpath", here .. "/" .. src }), dst })
        end
        link("widget-helper", helpers .. "/tam-shell")
        link("widget-helper", helpers .. "/tam-pane")
        link("weather-notice", helpers .. "/tam-notification-send")
        link("clock-recorder", env.TAMLINUX_BIN .. "/tam-agent")
        link("weather-location", env.TAMLINUX_BIN .. "/tam-weather-location")
        for _, widget in ipairs({ "weather", "tides", "agents", "sysinfo", "network", "bluetooth",
            "audio", "display", "tray", "power" }) do
            D.checked({ here .. "/" .. widget .. "-fixture", runtime })
            if widget ~= "weather" and widget ~= "tides" and widget ~= "agents" then
                env["TAMLINUX_" .. widget:upper() .. "_FIXTURE"] = runtime .. "/" .. widget .. "-fixture.json"
            end
        end
        env.TAMLINUX_DOCK_ROW_LOG = runtime .. "/rows.log"
        env.TAMLINUX_BAR_LAYOUT = runtime .. "/layout.json"
        env.TAMLINUX_MENU_DEFAULT = D.command({ "realpath", "tests/menu.jsonc" })
        env.PATH = helpers .. ":" .. env.PATH
        P.write(env.TAMLINUX_BAR_LAYOUT, [[{
          "position":"top","centerAnchor":"fred.clock",
          "layout":{"left":["fred.workspaces"],
          "center":["fred.tamversion","fred.clock","tamlinux.keyboard-layout","fred.weather","fred.tides"],
          "right":["fred.sysinfo","tamlinux.network","tamlinux.bluetooth","tamlinux.audio","tamlinux.display",
                   "tamlinux.tray","tamlinux.power","fred.agents","fred.keyboard"]}}
]])
        D.headless(runtime, [[
tp.monitor{ output = "HEADLESS-1", mode = "3000x720" }
tp.monitor{ output = "HEADLESS-2", mode = "600x480" }
tp.monitor{ output = "HEADLESS-3", mode = "200x480" }
]], 3, function(_, spawn)
            spawn({ binary })
            local log = D.wait_until(function()
                local file = io.open(env.TAMLINUX_DOCK_ROW_LOG)
                if not file then return end
                local text = file:read("*a")
                file:close()
                local _, count = text:gsub("\n", "")
                if count >= 3 then return text end
            end, 10)
            T.ok(log, "dock did not write three row choices")
            local wide, middle, narrow = false, false, false
            for line in log:gmatch("[^\n]+") do
                if line:match(" 3000 full$") then wide = true end
                if line:match(" 600 prog%d*$") then middle = true end
                if line:match(" 200 compact$") or line:match(" 200 only$") then narrow = true end
            end
            T.ok(wide and middle and narrow, log)
            for _, rejected in ipairs({ " 3000 prog", " 3000 compact", " 3000 only", " 600 full",
                " 200 full", " 200 prog" }) do
                T.not_contains(log, rejected)
            end
        end, { env = env })
    end)
end)
local ok = S.run()
os.exit(ok and 0 or 1)
