local generator = path.join(os.scriptdir(), "generate_sql_migrations.lua")

rule("drakoforge.embed_migrations")
	on_load(function(target)
		local directory = target:extraconf("rules", "drakoforge.embed_migrations", "directory")
		assert(type(directory) == "string" and #directory > 0,
			"drakoforge.embed_migrations requires a migration directory")
		local output = path.absolute(path.join(target:autogendir(), "migrations", "app_migration_files.cpp"))
		target:data_set("drakoforge.migration_directory", path.absolute(directory, os.projectdir()))
		target:data_set("drakoforge.migration_source", output)
		target:add("files", output, {always_added = true})
	end)
	-- A target's on_prepare replaces rule-level on_prepare hooks.
	before_prepare(function(target)
		os.vrunv(os.programfile(), {"lua", generator, target:data("drakoforge.migration_directory"),
			target:data("drakoforge.migration_source")})
	end)
rule_end()

task("export_cmake")
	set_category("plugin")
	set_menu {
		usage = "xmake export_cmake [outputdir]",
		description = "Export CMake with SQL migration embedding.",
		options = {{nil, "outputdir", "v", "build/cmake-export", "Directory for the CMake project."}}
	}
	on_run(function()
		import("core.base.option")
		import("core.project.project")
		import("core.project.task")

		local outputdir = path.absolute(option.get("outputdir"))
		os.mkdir(outputdir)
		task.run("project", {kind = "cmake", outputdir = outputdir})
		local targets = {}
		for name, target in pairs(project.targets()) do
			if target:data("drakoforge.migration_source") then
				table.insert(targets, name)
			end
		end
		table.sort(targets)

		local function cmake_arg(value)
			local delimiter = ""
			while value:find("]" .. delimiter .. "]", 1, true) do
				delimiter = delimiter .. "="
			end
			return "[" .. delimiter .. "[" .. value .. "]" .. delimiter .. "]"
		end

		local lines = {"", "# SQL migration embedding"}
		for _, name in ipairs(targets) do
			local target = project.target(name)
			local source = cmake_arg(target:data("drakoforge.migration_source"))
			local app = target:name()
			local steps = app .. "_embed_sql_migrations"
			table.join2(lines, {
				"add_custom_target(" .. steps,
				"    COMMAND " .. cmake_arg(os.programfile()) .. " lua " .. cmake_arg(generator),
				"            " .. cmake_arg(target:data("drakoforge.migration_directory")) .. " " .. source,
				"    BYPRODUCTS " .. source,
				"    VERBATIM)",
				"set_source_files_properties(" .. source .. " PROPERTIES GENERATED TRUE)",
				"add_dependencies(" .. app .. " " .. steps .. ")",
			})
		end
		table.insert(lines, "")
		local project_file = io.open(path.join(outputdir, "CMakeLists.txt"), "a")
		assert(project_file, "could not open the exported CMakeLists.txt")
		project_file:write(table.concat(lines, "\n"))
		project_file:close()
	end)
task_end()
