local here = arg[0]:match("^(.*)/[^/]+$") or "."
local D = dofile(here .. "/dock-test.lua")
local T, P = D.T, D.P
local S = T.suite("clipboard")

S.test("text, primary, binary, sensitive and clear", function()
    T.with_tempdir(function(runtime)
        D.headless(runtime, 'tp.monitor{ output = "HEADLESS-1", scale = 1 }\n', 1, function(env, spawn)
            local function run(argv, stdin)
                return D.checked(argv, { env = env, clear_env = true, stdin = stdin, timeout = 5 })
            end
            run({ "build/tam-copy", "ordinary text" })
            T.eq(run({ "build/tam-paste", "-n", "-t", "text" }), "ordinary text")
            run({ "build/wl-copy", "-p", "--trim-newline" }, "primary\n")
            T.eq(run({ "build/wl-paste", "-p", "-n" }), "primary")
            T.eq(run({ "build/tam-paste", "-n" }), "ordinary text")
            local image = "\137PNG\r\n\026\n" .. ("\0"):rep(4096 * 128)
            run({ "build/tam-copy", "--type", "image/png" }, image)
            T.eq(run({ "build/tam-paste", "--list-types" }):gsub("\n$", ""), "image/png")
            -- Report a byte mismatch without printing the entire image.
            T.ok(run({ "build/tam-paste" }) == image, "clipboard changed the PNG bytes")
            run({ "build/tam-copy", "--sensitive", "private clipboard" })
            T.eq(run({ "build/tam-paste", "-n" }), "private clipboard")
            local event = runtime .. "/event"
            spawn({ "build/tam-paste", "--watch", arg[-1] or "luajit", here .. "/clipboard-event.lua", event })
            T.ok(D.wait_until(function() return P.run({ "test", "-f", event }).code == 0 end, 5),
                "clipboard watcher did not write the event")
            T.eq(P.read(event), "sensitive:")
            run({ "build/tam-copy", "--clear" })
            local empty = P.run({ "build/tam-paste" }, { env = env, clear_env = true, timeout = 5 })
            T.ok(empty.code ~= 0 and not empty.timed_out, "expected empty clipboard after clear")
            T.eq(empty.stdout, "")
            T.eq(run({ "build/tam-paste", "-p", "-n" }), "primary")
        end, { wayland = true })
    end)
end)
local ok = S.run()
os.exit(ok and 0 or 1)
