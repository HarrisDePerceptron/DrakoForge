#pragma once

#include "app_namespace.h"
#include "framework/db/database_setup.h"
#include "framework/storage/uploads.h"
#include "framework/support/workers.h"

#include <drogon/utils/coroutine.h>

#include <cstddef>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace drogon {
class HttpAppFramework;
}

namespace APP_NAMESPACE {

class ServerRuntime;

struct SqliteConfig {
    std::string filename = "users.sqlite3";
};

struct PostgresConfig {
    std::string host = "127.0.0.1";
    int port = 5432;
    std::string database;
    std::string user;
    std::string connection_string;
};

struct DatabaseConfig {
    std::string backend = "sqlite";
    SqliteConfig sqlite;
    PostgresConfig postgres;
    std::optional<bool> migrate_on_startup;
};

struct ApiDocsConfig {
#ifdef DRAKOFORGE_DEBUG
    bool enabled = true;
    bool live_test = true;
#else
    bool enabled = false;
    bool live_test = false;
#endif
};

struct ServerConfig {
    std::string bind_address = "127.0.0.1";
    int port = 8080;
    std::size_t max_connections = 64;
    std::string log_level = "info";
    int jwt_lifetime_seconds = 1800;
    std::string state_directory = ".local";
    DatabaseConfig database;
    std::string public_directory = "public";
    std::string public_url_prefix = "/public/";
    std::string uploads_subdirectory = "uploads";
    std::string request_cache_subdirectory = "request-cache";
    std::size_t max_upload_bytes = APP_NAMESPACE::max_upload_bytes;
    std::size_t worker_threads = Workers::default_thread_count;
    std::size_t worker_queue_capacity = Workers::default_queue_capacity;
    ApiDocsConfig api_docs{};

    void validate() const;
};

struct ResolvedServerConfig {
    DatabaseTarget database;
    MigrationMode database_startup_mode = MigrationMode::apply;
    std::filesystem::path state_directory;
    std::filesystem::path document_root;
    std::filesystem::path request_cache_directory;
    std::filesystem::path public_directory;
    std::filesystem::path uploads_directory;
    std::string public_url_prefix;
    std::size_t max_upload_bytes{};
    std::size_t max_request_bytes{};
    std::size_t worker_threads = Workers::default_thread_count;
    std::size_t worker_queue_capacity = Workers::default_queue_capacity;
    ApiDocsConfig api_docs{};
};

ResolvedServerConfig resolve_server_config(const std::filesystem::path& root,
                                           const ServerConfig& config);

using ServerSetup = std::function<drogon::Task<>(ServerRuntime&)>;

int run_http_server(drogon::HttpAppFramework& server,
                    const std::filesystem::path& root,
                    const ServerConfig& config, const ServerSetup& setup);

}
