for _, name in ipairs({"clang_tidy", "cppcheck", "warnings_as_errors", "hardening"}) do
    option(name)
        set_default(true)
        set_showmenu(true)
        set_description("Enable " .. name)
    option_end()
end

for _, name in ipairs({"sanitizers", "lto"}) do
    option(name)
        set_default("mode")
        set_values("mode", "y", "n")
        set_showmenu(true)
        set_description("Enable " .. name .. " (mode follows build mode)")
    option_end()
end

rule("app.hardening")
on_load(function (target)
    local function enabled(name, mode)
        local value = get_config(name)
        return value == true or value == "y" or ((value == nil or value == "mode") and is_mode(mode))
    end
    target:set("optimize", is_mode("release") and "fastest" or "none")
    if enabled("lto", "release") then
        target:set("policy", "build.optimization.lto", true)
    end
    if enabled("sanitizers", "debug") then
        target:set("policy", "build.sanitizer.address", true)
        target:set("policy", "build.sanitizer.undefined", true)
        if target:is_binary() and not os.getenv("ASAN_OPTIONS") then
            target:set("runenvs", "ASAN_OPTIONS", "detect_stack_use_after_return=1")
        end
        target:add("cxxflags", "-fno-omit-frame-pointer", "-fno-sanitize-recover=undefined", "-fsanitize-address-use-after-scope")
    end
    if has_config("hardening") then
        target:add("cxxflags", "-fstack-protector-strong")
        if is_mode("debug") then
            target:add("defines", "_GLIBCXX_ASSERTIONS")
        end
        if target:is_plat("linux") then
            target:add("cxxflags", "-fstack-clash-protection", "-fPIE")
            if is_mode("release") then
                target:add("defines", "_FORTIFY_SOURCE=3")
            end
            if target:is_binary() then
                target:add("ldflags", "-pie", "-Wl,-z,relro", "-Wl,-z,now", "-Wl,-z,noexecstack")
            end
        end
    end
end)
on_config(function (target)
    local warnings = {"-Wall", "-Wextra", "-Wpedantic", "-Wshadow", "-Wnon-virtual-dtor",
        "-Wold-style-cast", "-Wcast-align", "-Wcast-qual", "-Wunused", "-Woverloaded-virtual",
        "-Wconversion", "-Wsign-conversion", "-Wnull-dereference", "-Wdouble-promotion",
        "-Wformat=2", "-Wimplicit-fallthrough", "-Wmisleading-indentation", "-Wundef",
        "-Wvla", "-Wmissing-declarations", "-Wredundant-decls", "-Wswitch-enum"}
    if target:has_tool("cxx", "gcc", "gxx") then
        table.join2(warnings, {"-Wduplicated-cond", "-Wduplicated-branches", "-Wlogical-op",
            "-Wuseless-cast", "-Wsuggest-override", "-Walloc-zero"})
    elseif target:has_tool("cxx", "clang", "clangxx") then
        table.join2(warnings, {"-Wextra-semi", "-Wimplicit-int-conversion", "-Wshorten-64-to-32",
            "-Wrange-loop-analysis", "-Wunreachable-code", "-Winconsistent-missing-override"})
    end
    if has_config("warnings_as_errors") then
        table.insert(warnings, "-Werror")
    end
    for _, file in ipairs(target:sourcefiles()) do
        if file:endswith(".cpp") then
            target:fileconfig_add(file, {cxxflags = warnings})
        end
    end
end)

before_build(function (target)
    import("lib.detect.find_tool")
    import("core.tool.compiler")
    import("core.base.json")
    import("core.project.depend")
    local request = os.getenv("DRAKOFORGE_ANALYSIS")
    local function required(name, option)
        if request == name or ((not request or request == "all") and has_config(option)) then
            local tool = find_tool(name, {paths = {"$(env PATH)", "/opt/homebrew/opt/llvm/bin",
                "/usr/local/opt/llvm/bin"}, force = true})
            assert(tool, "Install " .. name .. " or configure xmake f --" .. option .. "=n")
            return tool.program
        end
    end
    local tidy = required("clang-tidy", "clang_tidy")
    local check = required("cppcheck", "cppcheck")
    if not tidy and not check then return end
    if not request and not is_mode("debug") and not target:name():endswith("_tests") then return end

    local inputs = {"xmake.lua", "xmake-hardening.lua", ".clang-tidy", ".cppcheck-suppressions"}
    local versions = {}
    for _, tool in pairs({tidy = tidy, check = check}) do
        table.insert(versions, tool .. os.iorunv(tool, {"--version"}))
    end
    local function analyze(unit)
        local dir = path.join(unit:autogendir(), "analysis")
        local db = path.join(dir, "compile_commands.json")
        local entries = {}
        local files = table.join(inputs, os.files("src/**.h"), os.files("tests/**.h"))
        for _, dep in ipairs(table.join(unit:orderdeps(), {unit})) do
            table.join2(files, os.files(path.join(dep:autogendir(), "**.h")),
                os.files(path.join(dep:autogendir(), "**.inc")))
        end
        for _, file in ipairs(unit:sourcefiles()) do
            if file:endswith(".cpp") then
                local args = table.join(compiler.compargv(file, unit:objectfile(file),
                    {target = unit, sourcekind = "cxx", rawargs = true}))
                -- GCC-only diagnostics are unknown to clang-tidy's frontend.
                for i = #args, 1, -1 do
                    if table.contains({"-Wduplicated-cond", "-Wduplicated-branches", "-Wlogical-op",
                        "-Wuseless-cast", "-Walloc-zero"}, args[i]) then table.remove(args, i) end
                end
                table.insert(entries, {directory = os.projectdir(), file = file, arguments = args})
                table.insert(files, file)
            end
        end
        if #entries == 0 then return end
        local data = json.encode(entries)
        depend.on_changed(function ()
            os.mkdir(dir)
            io.writefile(db, data)
            if tidy then
                local args = {"-p", dir}
                for _, entry in ipairs(entries) do table.insert(args, entry.file) end
                os.vrunv(tidy, args)
            end
            if check then
                local args = {"--project=" .. db, "--enable=warning,style,performance,portability",
                    "--inline-suppr", "--error-exitcode=1", "--suppressions-list=.cppcheck-suppressions"}
                if unit:name():endswith("_tests") then
                    -- Model Catch2 registration as functions while checking test bodies.
                    table.insert(args, "-DTEST_CASE(...)=void test_case_ ## __LINE__ ()")
                end
                os.vrunv(check, args)
            end
        end, {files = files, values = table.join(versions, {data}), dependfile = db .. ".d",
            changed = request ~= nil or not os.isfile(db)})
    end
    if is_mode("release") and not request then
        for _, dep in ipairs(target:orderdeps()) do
            if dep:is_static() then analyze(dep) end
        end
    end
    analyze(target)
end)
rule_end()

for _, name in ipairs({"analyze", "tidy", "cppcheck"}) do
    task(name)
        set_menu {usage = "xmake " .. name, description = "Build all targets with " .. name, options = {}}
        on_run(function ()
            local modes = {analyze = "all", tidy = "clang-tidy", cppcheck = "cppcheck"}
            os.execv(os.programfile(), {"build", "-a"}, {setenvs = {DRAKOFORGE_ANALYSIS = modes[name]}})
        end)
    task_end()
end
