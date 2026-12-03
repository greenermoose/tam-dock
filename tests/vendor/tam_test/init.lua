local process = require("tam_test.process")

local M = {}

local function deep_eq(a, b, seen)
    if a == b then return true end
    if type(a) ~= type(b) then return false end
    if type(a) ~= "table" then return false end
    seen = seen or {}
    if seen[a] == b then return true end
    seen[a] = b
    for k, v in pairs(a) do
        if not deep_eq(v, b[k], seen) then return false end
    end
    for k in pairs(b) do
        if a[k] == nil then return false end
    end
    return true
end

local function fmt_val(v, depth)
    depth = depth or 0
    local tv = type(v)
    if tv == "string" then return string.format("%q", v) end
    if tv ~= "table" or depth > 3 then return tostring(v) end
    local parts = {}
    local is_arr = true
    local n = #v
    for k in pairs(v) do
        if type(k) ~= "number" or k < 1 or k > n or math.floor(k) ~= k then
            is_arr = false; break
        end
    end
    if is_arr and n > 0 then
        for i = 1, n do parts[i] = fmt_val(v[i], depth + 1) end
        return "[" .. table.concat(parts, ", ") .. "]"
    else
        local keys = {}
        for k in pairs(v) do keys[#keys + 1] = k end
        table.sort(keys, function(x, y) return tostring(x) < tostring(y) end)
        for i = 1, #keys do
            local k = keys[i]
            parts[i] = tostring(k) .. "=" .. fmt_val(v[k], depth + 1)
        end
        return "{" .. table.concat(parts, ", ") .. "}"
    end
end

function M.eq(actual, expected, msg)
    if not deep_eq(actual, expected) then
        error((msg and (msg .. ": ") or "") ..
            "expected " .. fmt_val(expected) .. ", got " .. fmt_val(actual), 2)
    end
end

function M.neq(actual, unexpected, msg)
    if deep_eq(actual, unexpected) then
        error((msg and (msg .. ": ") or "") ..
            "expected value different from " .. fmt_val(unexpected), 2)
    end
end

function M.ok(cond, msg)
    if not cond then
        error(msg or "assertion failed (expected truthy)", 2)
    end
end

function M.is_false(cond, msg)
    if cond then
        error(msg or ("assertion failed (expected falsy, got " .. fmt_val(cond) .. ")"), 2)
    end
end

function M.contains(haystack, needle, msg)
    if type(haystack) == "string" then
        if not haystack:find(needle, 1, true) then
            error((msg and (msg .. ": ") or "") ..
                string.format("expected %q to contain %q", haystack, needle), 2)
        end
    elseif type(haystack) == "table" then
        for _, v in pairs(haystack) do
            if deep_eq(v, needle) then return end
        end
        error((msg and (msg .. ": ") or "") ..
            "expected table " .. fmt_val(haystack) .. " to contain " .. fmt_val(needle), 2)
    else
        error("contains: unsupported haystack type " .. type(haystack), 2)
    end
end

function M.not_contains(haystack, needle, msg)
    if type(haystack) == "string" then
        if haystack:find(needle, 1, true) then
            error((msg and (msg .. ": ") or "") ..
                string.format("expected %q NOT to contain %q", haystack, needle), 2)
        end
    elseif type(haystack) == "table" then
        for _, v in pairs(haystack) do
            if deep_eq(v, needle) then
                error((msg and (msg .. ": ") or "") ..
                    "expected table NOT to contain " .. fmt_val(needle), 2)
            end
        end
    end
end

function M.match(str, pattern, msg)
    if type(str) ~= "string" or not str:match(pattern) then
        error((msg and (msg .. ": ") or "") ..
            string.format("expected %q to match %q", tostring(str), pattern), 2)
    end
end

function M.raises(fn, pattern, msg)
    local ok, err = pcall(fn)
    if ok then
        error((msg and (msg .. ": ") or "") .. "expected error, but call succeeded", 2)
    end
    local es = tostring(err)
    if pattern and not es:find(pattern, 1, true) and not es:match(pattern) then
        error((msg and (msg .. ": ") or "") ..
            string.format("error %q did not match %q", es, pattern), 2)
    end
    return err
end

function M.with_tempdir(fn, prefix)
    local dir = process.tmpdir(prefix)
    local ok, res = pcall(fn, dir)
    local cleaned, err = pcall(process.remove_tree, dir)
    if not ok then error(res, 0) end
    if not cleaned then error(err, 0) end
    return res
end

function M.with_patch(tbl, key, new_val, fn)
    local old = tbl[key]
    tbl[key] = new_val
    local ok, res = pcall(fn)
    tbl[key] = old
    if not ok then error(res, 0) end
    return res
end

local skip_tag = {}

function M.skip(reason)
    error({ tag = skip_tag, reason = reason or "unspecified" }, 0)
end

local function evaluate(fn)
    return xpcall(fn, function(err)
        if type(err) == "table" and err.tag == skip_tag then return err end
        return debug.traceback(tostring(err), 2)
    end)
end

function M.suite(name)
    local S = { name = name, cases = {} }
    function S.test(case_name, fn)
        S.cases[#S.cases + 1] = { name = case_name, fn = fn }
    end
    function S.run(opts)
        opts = opts or {}
        local passed, failed, skipped = 0, 0, 0
        for _, case in ipairs(S.cases) do
            if not opts.filter or case.name:find(opts.filter, 1, true) then
                local label = name .. "." .. case.name
                local ok, result = evaluate(case.fn)
                if ok then
                    passed = passed + 1
                    if not opts.quiet then print(label .. " ... ok") end
                elseif type(result) == "table" then
                    skipped = skipped + 1
                    print(label .. " ... skipped '" .. result.reason:gsub("\n", " ") .. "'")
                else
                    failed = failed + 1
                    io.stderr:write(label .. " ... FAIL\n", result, "\n")
                end
            end
        end
        return failed == 0, passed, failed, skipped
    end
    return S
end

function M.main(argv, load_suites, after_file)
    local files, opts = {}, {}
    for _, a in ipairs(argv) do
        if a == "-q" or a == "--quiet" then opts.quiet = true
        elseif a == "-v" or a == "--verbose" then opts.quiet = false
        else files[#files + 1] = a end
    end
    if #files == 0 then
        io.stderr:write("usage: luajit run.lua [-q|-v] TEST.lua [...]\n")
        return 2
    end
    local passed, failed, skipped = 0, 0, 0
    for _, file in ipairs(files) do
        local ok, suites = evaluate(function()
            if load_suites then return load_suites(file) end
            return { assert(loadfile(file))() }
        end)
        local count = 0
        if ok then
            for _, suite in ipairs(suites) do
                local _, p, f, s = suite.run(opts)
                count = count + p + f + s
                passed, failed, skipped = passed + p, failed + f, skipped + s
            end
            if count == 0 then ok, suites = false, "no test cases" end
        end
        if not ok then
            if type(suites) == "table" then
                skipped = skipped + 1
                print(file .. " ... skipped '" .. suites.reason:gsub("\n", " ") .. "'")
            else
                failed = failed + 1
                io.stderr:write(file, " ... FAIL: ", tostring(suites), "\n")
            end
        end
        if after_file then after_file() end
    end
    if failed > 0 then
        print(("FAILED (failures=%d, skipped=%d)"):format(failed, skipped))
        print(("Ran %d tests"):format(passed + failed))
        return 1
    end
    print(skipped > 0 and ("OK (skipped=%d)"):format(skipped) or "OK")
    return 0
end

return M
