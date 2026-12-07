set_project("drakoforge")
set_languages("cxx26")
add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", { outputdir = "build", lsp = "clangd" })
set_policy("package.requires_lock", true)
set_policy("run.autobuild", true)

if is_host("macosx") then
	-- Autoconf cannot use the older m4 shipped with macOS.
	add_requireconfs("**.m4", { version = ">=1.4.16", override = true })
end

option("postgresql")
set_default(false)
set_showmenu(true)
set_description("Enable the experimental PostgreSQL adapter")
option_end()

-- The upstream Xmake recipe does not include v1.9.14 yet.
package("drogon")
add_urls("https://github.com/drogonframework/drogon/archive/refs/tags/$(version).tar.gz")
add_versions("v1.9.14", "3831bfae74eb6b47965a424e5c9d593d5efa31e9f7e6a5e02d4754039facff5e")
add_configs("cpp20", {default = true, type = "boolean"})
add_configs("sqlite3", {default = true, type = "boolean"})
add_configs("libpq", {default = false, type = "boolean"})
add_deps("cmake", "trantor", "jsoncpp", "brotli", "zlib", "openssl", "sqlite3")
if not is_plat("windows", "mingw", "msys") then
	add_deps("libuuid")
end
if is_plat("windows", "mingw") then
	add_syslinks("ws2_32", "rpcrt4", "crypt32", "advapi32", "iphlpapi")
elseif is_plat("linux", "bsd") then
	add_syslinks("pthread", "dl")
end
on_load(function(pkg)
	if pkg:config("libpq") then
		pkg:add("deps", "libpq 18.4", {system = false, configs = {shared = true}})
	end
end)
on_install(function(pkg)
	local shared = pkg:config("shared") and "ON" or "OFF"
	local configs = {
		"-DUSE_SUBMODULE=OFF",
		"-DBUILD_CTL=" .. (pkg:is_cross() and "OFF" or "ON"),
		"-DBUILD_EXAMPLES=OFF",
		"-DBUILD_TESTING=OFF",
		"-DBUILD_SHARED_LIBS=" .. shared,
		"-DBUILD_DROGON_SHARED=" .. shared,
		"-DBUILD_MYSQL=OFF",
		"-DBUILD_REDIS=OFF",
		"-DBUILD_YAML_CONFIG=OFF",
		"-DBUILD_SQLITE=" .. (pkg:config("sqlite3") and "ON" or "OFF"),
		"-DBUILD_POSTGRESQL=" .. (pkg:config("libpq") and "ON" or "OFF"),
		-- The locked JsonCpp exports JsonCpp::JsonCpp. Use Drogon's module
		-- discovery because its config path expects different target names.
		"-DCMAKE_DISABLE_FIND_PACKAGE_jsoncpp=ON",
		"-DCMAKE_CXX_STANDARD=" .. (pkg:config("cpp20") and "20" or "17")
	}
	if pkg:config("libpq") then
		import("lib.detect.find_library")
		import("lib.detect.find_path")

		local pg = assert(pkg:dep("libpq"):fetch(), "Xmake libpq package is unavailable")
		local include_dir = assert(find_path("libpq-fe.h", table.join(pg.includedirs or {}, pg.sysincludedirs or {})),
			"Xmake libpq package is missing libpq-fe.h")
		local library = assert(find_library(pg.links, pg.linkdirs, {
			plat = pkg:plat(),
			kind = pkg:is_plat("windows") and "static" or "shared"
		}), "Xmake libpq package is missing its link library")
		table.insert(configs, "-DPostgreSQL_INCLUDE_DIR=" .. include_dir)
		table.insert(configs, "-DPostgreSQL_LIBRARY=" .. path.join(library.linkdir, library.filename))
	end
	local openssl = pkg:dep("openssl")
	if not openssl:is_system() then
		table.insert(configs, "-DOPENSSL_ROOT_DIR=" .. openssl:installdir())
	end
	import("package.tools.cmake").install(pkg, configs, {cxflags = "-DMICRO_SECONDS_PRE_SEC=1000000"})
end)
on_test(function(pkg)
	assert(pkg:has_cxxfuncs("drogon::getVersion()", {
		configs = {languages = "c++17"}, includes = "drogon/drogon.h"
	}))
end)
package_end()

local drogon_configs = {cpp20 = true, sqlite3 = true}
if has_config("postgresql") then
	drogon_configs.libpq = true
end
add_requires("drogon v1.9.14", { configs = drogon_configs, system = false })
add_requires("glaze v7.0.2", "jwt-cpp 0.7.2")
add_requires("magic_enum v0.9.8")
add_requires("libsodium", "catch2 3.x", "cli11 v2.7.2")

option("app_namespace")
set_default("App")
set_showmenu(true)
set_description("C++ namespace for the application")
option_end()

option("sanitizers")
set_default(false)
set_showmenu(true)
set_description("Enable AddressSanitizer and UndefinedBehaviorSanitizer for project targets")
option_end()

option("docs")
set_default(true)
set_showmenu(true)
set_description("Compile the built-in documentation site")
option_end()

rule("app.sanitizers")
on_load(function(target)
	if has_config("sanitizers") then
		target:set("policy", "build.sanitizer.address", true)
		target:set("policy", "build.sanitizer.undefined", true)
	end
end)
rule_end()

add_rules("app.sanitizers")

target("format_cpp")
set_kind("phony")
set_default(false)
set_policy("build.fence", true)
on_build(function()
	import("lib.detect.find_tool")

	local tool = find_tool("clang-format")
	local formatter = tool and tool.program
	if not formatter and is_host("macosx") then
		formatter = try {
			function()
				local output = os.iorunv("xcrun", {"--find", "clang-format"})
				return output:trim()
			end
		}
	end
	assert(formatter, "Install clang-format and add it to PATH, or select an Xcode toolchain that includes it.")

	local root = os.projectdir()
	local args = {"-i", "--style=file"}
	for _, directory in ipairs({"src", "tests"}) do
		table.join2(args, os.files(path.join(root, directory, "**.h")))
		table.join2(args, os.files(path.join(root, directory, "**.cpp")))
	end
	cprint("${color.build.target}Formatting C++ files")
	os.vrunv(formatter, args)
end)
target_end()

target("drakoforge_core")
on_config(function(target)
	local name = get_config("app_namespace")
	assert(
		type(name) == "string" and name:match("^[A-Za-z_][A-Za-z0-9_]*$"),
		"app_namespace must be a single C++ identifier"
	)
	assert(
		target:check_cxxsnippets({ namespace_name = "namespace " .. name .. " {}" }),
		"app_namespace must be a valid C++ namespace identifier"
	)
end)
set_kind("static")
add_deps("format_cpp")
add_options("app_namespace")
add_defines("APP_NAMESPACE=$(app_namespace)", { public = true })
add_files("src/framework/**.cpp")
if has_config("postgresql") then
	add_defines("DRAKOFORGE_POSTGRESQL", {public = true})
end
add_includedirs("src", { public = true })
add_packages("drogon", "glaze", "jwt-cpp", "libsodium", "magic_enum", { public = true })

rule("app.sql_migrations")
on_load(function(target)
	target:add("includedirs", path.join(target:autogendir(), "migrations"))
end)
before_build(function(target)
	import("core.project.depend")
	local source = path.join(os.projectdir(), "src", "app", "migrations")
	local files = os.files(path.join(source, "*.sql"))
	table.join2(files, os.files(path.join(source, "*.schema")))
	table.sort(files)
	local output = path.join(target:autogendir(), "migrations", "app_migration_files.h")
	depend.on_changed(function()
		local lines = {"#pragma once", "#include <array>", "namespace APP_NAMESPACE {",
			"inline constexpr std::array<MigrationFile, " .. #files .. "> embedded_migration_files{{"}
		for _, file in ipairs(files) do
			local contents = io.readfile(file, {encoding = "binary"})
			local delimiter = "DF_SQL"
			while contents:find(")" .. delimiter .. '\"', 1, true) do
				delimiter = delimiter .. "_"
				assert(#delimiter <= 16, "SQL migration contains reserved delimiters")
			end
			table.insert(lines, "{\"" .. path.filename(file) .. "\", R\"" .. delimiter ..
				"(" .. contents .. ")" .. delimiter .. '\"},')
		end
		table.insert(lines, "}};")
		table.insert(lines, "}")
		os.mkdir(path.directory(output))
		io.writefile(output, table.concat(lines, "\n"))
	end, {files = files, values = table.concat(files, "\n"),
		dependfile = output .. ".d", changed = not os.isfile(output)})
end)
rule_end()

target("app_core")
set_kind("static")
add_files("src/app/**.cpp")
add_deps("drakoforge_core", { public = true })
add_deps("format_cpp")
add_rules("app.sql_migrations")
if has_config("docs") then
	add_defines("APP_INCLUDE_DOCS")
	on_load(function(target)
		target:add("includedirs", path.join(target:autogendir(), "docs"))
	end)
	before_build(function(target)
		import("core.project.depend")
		import("lib.detect.find_tool")

		local root = os.projectdir()
		local source = path.join(root, "docs")
		local script = path.join(root, "scripts", "build_docs.mjs")
		local output = path.join(target:autogendir(), "docs", "docs_content.h")
		local files = os.files(path.join(source, "*.md"))
		table.sort(files)
		table.join2(files, {script, path.join(root, "package-lock.json")})
		depend.on_changed(function()
			local node = find_tool("node")
			assert(node, "Install Node.js and run npm ci, or configure with --docs=n.")
			assert(os.isfile(path.join(root, "node_modules", "markdown-it", "package.json")),
				"Run npm ci to build the documentation, or configure with --docs=n.")
			cprint("${color.build.target}Embedding documentation chapters")
			os.vrunv(node.program, {script, source, output})
		end, {
			files = files,
			dependfile = output .. ".d",
			changed = not os.isfile(output),
		})
	end)
else
	remove_files("src/app/server/routes/docs.cpp")
end

rule("drogon.view")
set_extensions(".csp")
before_buildcmd_file(function(target, batchcmds, sourcefile, opt)
	local ctl = path.join(target:pkg("drogon"):installdir(), "bin", "drogon_ctl")
	local output = path.join(target:autogendir(), "views")
	local generated = path.join(output, "AppViews_" .. path.basename(sourcefile) .. ".cc")
	local object = target:objectfile(generated)
	table.insert(target:objectfiles(), object)

	batchcmds:show_progress(opt.progress, "compiling view %s", sourcefile)
	batchcmds:mkdir(output)
	batchcmds:vrunv(ctl, { "create", "view", path(sourcefile), "-o", path(output), "-n", "AppViews" })
	batchcmds:compile(generated, object)
	batchcmds:add_depfiles(sourcefile, ctl)
	batchcmds:set_depmtime(os.mtime(object))
	batchcmds:set_depcache(target:dependfile(object))
end)
rule_end()

target("app_server")
set_kind("binary")
add_files("src/main.cpp")
add_rules("drogon.view")
add_packages("drogon", "cli11")
add_files("views/*.csp")
if not has_config("docs") then
	remove_files("views/docs.csp")
end
add_deps("app_core", "format_cpp")
set_rundir("$(projectdir)")

target("app_tests")
set_kind("binary")
set_default(false)
add_files("tests/app/*_tests.cpp", "tests/framework/*_tests.cpp", "tests/support/http_fixture.cpp")
add_includedirs("tests")
add_deps("app_core", "format_cpp")
add_packages("catch2", { components = { "main", "lib" } })
add_tests("suite", { run_timeout = 60000 })

target("app_e2e_tests")
set_kind("binary")
set_default(false)
add_files("tests/e2e/*.cpp", "tests/support/app_http.cpp")
add_includedirs("tests")
add_deps("app_core", "format_cpp")
add_packages("catch2", { components = { "main", "lib" } })
add_tests("suite", { run_timeout = 60000 })
