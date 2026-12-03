local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local S = D.T.suite("dock native")
local function run(argv)
    local r = D.P.run(argv, { timeout = 120 })
    io.stdout:write(r.stdout)
    io.stderr:write(r.stderr)
    D.T.eq(r.code, 0)
end
for _, bin in ipairs(arg) do
    if bin == "--bus" then
        S.test("private D-Bus", function()
            run({ "dbus-run-session", "--", "build/test-native-device-bus" })
        end)
    else
        S.test(bin, function() run({ bin }) end)
    end
end
local ok = S.run()
os.exit(ok and 0 or 1)
