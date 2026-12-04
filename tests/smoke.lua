local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local binary = D.command({ "realpath", (assert(arg[1], "expected tam-dock binary")) })
local S = T.suite("dock smoke")

S.test("version and invalid position", function()
    T.eq(D.command({ binary, "--version" }), "tam-dock " .. P.read("VERSION"):gsub("\n+$", ""))
    T.ok(P.run({ binary, "--position", "left" }).code ~= 0, "invalid position was accepted")
end)

S.test("headless Go input proof", function()
    local pane = D.pane()
    local test = os.getenv("TAM_PANE_INPUT_TEST") or "../tam-pane/build/tests/test_input_headless"
    local runner = os.getenv("TAM_PANE_INPUT_RUNNER") or "../tam-pane/tests/run-input-headless.sh"
    if P.run({ "test", "-x", test }).code ~= 0 or P.run({ "test", "-f", runner }).code ~= 0 then
        T.skip("tam-pane input test unavailable")
    end
    T.with_tempdir(function(dir)
        local env = D.env()
        env.HOME, env.XDG_CONFIG_HOME = dir .. "/home", dir .. "/config"
        local helpers = dir .. "/helpers"
        D.checked({ "mkdir", "-p", env.HOME, env.XDG_CONFIG_HOME, helpers })
        local function path(file) return D.command({ "realpath", file }) end
        for _, name in ipairs({ "tam-shell", "tam-pane" }) do
            D.checked({ "ln", "-s", path(here .. "/widget-helper"), helpers .. "/" .. name })
        end
        D.checked({ "ln", "-s", path(here .. "/weather-notice"), helpers .. "/tam-notification-send" })
        env.TAM_DOCK_WEATHER_FIXTURE = path(here .. "/weather-fixture")
        env.TAM_DOCK_TIDES_FIXTURE = path(here .. "/tides-fixture")
        env.TAM_DOCK_TEST_TIMEZONE = path(here .. "/clock-timezone")
        env.TAM_DOCK_WEATHER_BIN, env.TAM_DOCK_TEST_PANE = helpers, path(pane)
        env.PATH = helpers .. ":" .. env.PATH
        env.TAM_DOCK_PROMPT_PROOF, env.TAM_DOCK_WIDGET_PROOF, env.TAM_DOCK_VERSION_PROOF = "1", "1", "1"
        env.TAM_DOCK_START_HEIGHT_PROOF = "1"
        local result = P.run({ "sh", runner, test, "--dock", binary, path("tests/menu.jsonc"),
            path("preview/tam-pane.lua") }, { env = env, clear_env = true, timeout = 120 })
        io.stdout:write(result.stdout)
        T.eq(result.code, 0, result.stderr)
        for _, proof in ipairs({
            "Start menu fits tall and short outputs",
            "dock select and input return results and cancel on both edges",
            "workspaces and indicator hover on both edges",
            "dock version hover, notes and Overflow on both edges",
            "dock clock gestures and Overflow on both edges",
            "dock weather hover, gestures and Overflow on both edges",
            "dock tides hover, gestures, curve keys and Overflow on both edges"
        }) do T.contains(result.stdout, "headless: " .. proof) end
    end)
end)

S.test("live reload, selection, visibility and output return", function()
    T.with_tempdir(function(dir)
        D.headless(dir, 'tp.monitor{ output = "HEADLESS-2", scale = 1.25 }\n', 2, function(env, spawn, pane, server)
            local opts = { env = env, clear_env = true, timeout = 5 }
            local function pane_msg(...)
                return D.checked({ pane, "msg", "-S", env.TAM_PANE_SOCKET, ... }, opts)
            end
            local function work_area(target)
                return D.work_area(pane_msg("monitors"), target, 34)
            end
            local function expect(target, area)
                T.ok(D.wait_until(function() return work_area(target) == area end, 5),
                    ("expected %s on %s\n%s"):format(area, target, pane_msg("monitors")))
            end
            local function stable()
                for _ = 1, 12 do
                    T.eq(work_area("HEADLESS-2"), "bottom", "invalid layout changed work area")
                    P.sleep(0.1)
                end
            end
            local config = dir .. "/layout.json"
            env.TAMLINUX_BAR_LAYOUT = config
            local function start(output, exclusive)
                env.TAMLINUX_OUTPUT, env.TAMLINUX_BAR_EXCLUSIVE = output, exclusive
                return spawn({ binary, "--menu", "tests/menu.jsonc" })
            end
            P.write(config, '{"position":"top","layout":{"center":["fred.clock"]}}\n')
            local dock = start("HEADLESS-2", "1")
            expect("HEADLESS-2", "top")
            expect("HEADLESS-1", "full")
            P.write(config .. ".next", '{"position":"bottom","layout":{"center":[{"id":"fred.clock"}]}}\n')
            assert(os.rename(config .. ".next", config))
            expect("HEADLESS-2", "bottom")
            P.write(config, '{"position":"top"} trailing garbage\n')
            stable()
            P.write(config, '{"position":"top","layout":[]}\n')
            stable()
            assert(os.remove(config))
            stable()
            P.write(config, '{"position":"top"}\n')
            expect("HEADLESS-2", "top")
            local state = env.HOME .. "/.local/state/tamlinux/toggles"
            D.checked({ "mkdir", "-p", state })
            P.write(state .. "/bar-off", "")
            expect("HEADLESS-2", "full")
            assert(os.remove(state .. "/bar-off"))
            expect("HEADLESS-2", "top")
            pane_msg("dispatch", "monitor", "disable", "HEADLESS-2")
            expect("HEADLESS-2", "disabled")
            P.sleep(1.1)
            T.eq(dock:poll(), nil, "dock exited when its output was disabled")
            pane_msg("dispatch", "monitor", "enable", "HEADLESS-2")
            expect("HEADLESS-2", "top")
            dock:signal(15)
            expect("HEADLESS-2", "full")
            local overlay = start("first", "0")
            local line = "layer surface mapped: org.tamlinux.dock (layer 2, excl 0, kb 0)"
            local function count()
                local log = P.read(server.out_path) .. P.read(server.err_path)
                local _, instances = log:gsub(line:gsub("%p", "%%%0"), "")
                return instances
            end
            T.ok(D.wait_until(function() return count() > 0 end, 5), "overlay surface failed to map")
            T.eq(count(), 1)
            expect("HEADLESS-1", "full")
            expect("HEADLESS-2", "full")
            overlay:signal(15)
        end)
    end)
end)

S.test("preview opens Quick Launch by alias", function()
    T.with_tempdir(function(dir)
        local env = D.env()
        env.HOME, env.XDG_CONFIG_HOME = dir .. "/home", dir .. "/config"
        env.PATH = binary:match("^(.*)/[^/]+$") .. ":" .. env.PATH
        env.TAMLINUX_MENU_DEFAULT = D.command({ "realpath", "tests/menu.jsonc" })
        D.checked({ "mkdir", "-p", env.HOME, env.XDG_CONFIG_HOME })
        D.headless(dir, "", 1, function(_, _, _, server)
            local opts = { env = env, clear_env = true, timeout = 5 }
            T.ok(D.wait_until(function()
                return P.run({ binary, "menu", "toggle", "quick" }, opts).code == 0
            end, 5), "preview did not respond to Quick Launch")
            local detail = "layer surface mapped: org.tamlinux.dock.menu (layer 3, excl -1, kb 1)"
            T.ok(D.wait_until(function()
                local log = P.read(server.out_path) .. P.read(server.err_path)
                return log:find(detail, 1, true)
            end, 5), "Quick Launch surface did not map")
        end, { env = env, config_path = D.command({ "realpath", "preview/tam-pane.lua" }) })
    end)
end)

local ok = S.run()
os.exit(ok and 0 or 1)
