#pragma once
#include "database_setup.h"
#include <map>

namespace APP_NAMESPACE::detail {
using Artifacts = std::map<std::string, std::string>;
struct RecoveryOptions {
    enum class Action { status, diff, restore, trust };
    Action action = Action::status;
    std::string selector, output;
    bool force = false, dry = false, yes = false;
};
std::string sql_checksum(const Artifacts& files);
drogon::Task<> check_files(const DaoTransaction& tx,
                           const SqlMigrationPolicy& policy, bool write,
                           std::size_t applied,
                           std::span<const Migration> migrations);
int recover_files(const DatabaseTarget& target,
                  const std::filesystem::path& root,
                  const RecoveryOptions& options);
}
