local function raw_string(contents)
    -- Byte escapes preserve CRLF and arbitrary source bytes across compilers.
    local bytes = contents:gsub(".", function(c)
        return string.format("\\x%02x", string.byte(c))
    end)
    return 'std::string_view{"' .. bytes .. '", ' .. #contents .. '}'
end

function main(directory, output)
	local files = os.files(path.join(directory, "*.sql"))
	table.join2(files, os.files(path.join(directory, "*.schema")))
	table.sort(files)

	local lines = {
		'#include "framework/db/sql_migrations.h"',
		"#include <array>",
		"",
		"namespace APP_NAMESPACE {",
		"",
		"std::span<const MigrationFile> app_migration_files() {",
		"    static constexpr std::array<MigrationFile, " .. #files .. "> files{{",
	}
	for _, file in ipairs(files) do
		local contents = io.readfile(file, {encoding = "binary"})
		table.insert(lines, "        {" .. raw_string(path.filename(file)) ..
			", " .. raw_string(contents) .. "},")
	end
	table.join2(lines, {"    }};", "    return files;", "}", "", "}", ""})

	local contents = table.concat(lines, "\n")
	if os.isfile(output) and io.readfile(output, {encoding = "binary"}) == contents then
		return
	end
	os.mkdir(path.directory(output))
	io.writefile(output, contents, {encoding = "binary"})
end
