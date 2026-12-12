set_project("drakoforge")
set_languages("cxx26")
add_rules("mode.debug", "mode.release")
add_rules("plugin.compile_commands.autoupdate", { outputdir = "build", lsp = "clangd" })
set_policy("package.requires_lock", true)
set_policy("run.autobuild", true)

includes("src/framework/xmake/sql_migrations.lua")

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
		-- The libpq package also ships ECPG libraries.
		local names = pkg:is_plat("windows") and {"pq", "libpq"} or "pq"
		local library = assert(find_library(names, pg.linkdirs, {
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
add_requires("glaze v7.9.0", "jwt-cpp 0.7.2")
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

option("apidocs")
set_default(true)
set_showmenu(true)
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
if is_mode("debug") then
	add_defines("DRAKOFORGE_DEBUG", { public = true })
end
add_files("src/framework/**.cpp")
on_load(function(target)
	target:add("includedirs", path.join(target:autogendir(), "scalar"))
end)
before_prepare(function(target)
	import("core.project.depend")

	local input = path.join(os.projectdir(), "src/framework/http/vendor/scalar/standalone.js")
	local output = path.join(target:autogendir(), "scalar", "scalar_bundle.inc")
	depend.on_changed(function()
		local source = io.readfile(input, {encoding = "binary"})
		local literals = {}
		for offset = 1, #source, 2048 do
			local chunk = source:sub(offset, offset + 2047)
			local escaped = chunk:gsub('.', function(byte)
				if byte == '"' or byte == '\\' then
					return '\\' .. byte
				elseif byte == "?" or byte:byte() < 32 or byte:byte() > 126 then
					return ("\\%03o"):format(byte:byte())
				end
				return byte
			end)
			literals[#literals + 1] = '"' .. escaped .. '"'
		end
		os.mkdir(path.directory(output))
		io.writefile(output, table.concat(literals, "\n"), {encoding = "binary"})
	end, {
		files = {input, path.join(os.projectdir(), "xmake.lua")},
		dependfile = output .. ".d",
		changed = not os.isfile(output),
	})
end)
if has_config("postgresql") then
	add_defines("DRAKOFORGE_POSTGRESQL", {public = true})
end
add_includedirs("src", { public = true })
add_packages("drogon", "glaze", "jwt-cpp", "libsodium", "magic_enum", { public = true })

add_packages("cli11")

add_installfiles("src/framework/xmake/sql_migrations.lua",
	"src/framework/xmake/generate_sql_migrations.lua",
	{prefixdir = "share/drakoforge/xmake"})

target("app_core")
set_kind("static")
add_files("src/app/**.cpp")
add_deps("drakoforge_core", { public = true })
add_deps("format_cpp")
add_rules("drakoforge.embed_migrations", {directory = "src/app/migrations"})
if has_config("apidocs") then
	add_defines("APP_INCLUDE_APIDOCS", { public = true })
end
if has_config("docs") then
	add_defines("APP_INCLUDE_DOCS", { public = true })
	on_load(function(target)
		target:add("includedirs", path.join(target:autogendir(), "docs"), { public = true })
	end)
	before_prepare(function(target)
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
end

rule("drogon.view")
on_load(function(target)
	local views = {}
	local include_docs = target:extraconf("rules", "drogon.view", "docs")
	local output = path.absolute(path.join(target:autogendir(), "views"))
	for _, view in ipairs(os.files(path.join(os.projectdir(), "views", "*.csp"))) do
		if include_docs or path.filename(view) ~= "docs.csp" then
			views[view] = path.join(output, "AppViews_" .. path.basename(view) .. ".cc")
			target:add("files", views[view], {always_added = true})
		end
	end
	target:data_set("drogon.views", views)
end)
before_prepare(function(target)
	import("core.project.depend")
	local ctl = path.join(target:pkg("drogon"):installdir(), "bin", "drogon_ctl")
	local pkgenvs = target:pkgenvs()
	for view, generated in pairs(target:data("drogon.views")) do
		depend.on_changed(function()
			local output = path.directory(generated)
			os.mkdir(output)
			os.vrunv(ctl, {"create", "view", view, "-o", output, "-n", "AppViews"},
				{addenvs = pkgenvs})
		end, {files = {view, ctl}, dependfile = generated .. ".d",
			changed = not os.isfile(generated)})
	end
end)
rule_end()

target("app_server")
set_kind("binary")
add_files("src/main.cpp")
add_rules("drogon.view", {docs = has_config("docs")})
add_packages("drogon")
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
