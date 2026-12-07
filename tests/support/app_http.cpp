#include "support/app_http.h"

#include "app/dao/user_dao.h"
#include "app/server/server.h"
#include "support/password_hasher.h"

#include <catch2/catch_test_macros.hpp>

#include <arpa/inet.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>
#include <variant>

namespace {

using namespace std::chrono_literals;
using namespace APP_NAMESPACE;
namespace fs = std::filesystem;

class TemporaryRoot {
  public:
    TemporaryRoot()
        : path_((fs::temp_directory_path() / "app-e2e-XXXXXX").string()) {
        if (!mkdtemp(path_.data()))
            throw std::runtime_error("Could not create E2E app directory");
    }

    ~TemporaryRoot() {
        std::error_code error;
        fs::remove_all(path_, error);
    }

    fs::path path() const { return path_; }

  private:
    std::string path_;
};

unsigned short loopback_port() {
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0)
        throw std::runtime_error("Could not open a port selection socket");

    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    socklen_t size = sizeof(address);
    const bool selected =
        bind(fd, reinterpret_cast<sockaddr*>(&address), size) == 0 &&
        getsockname(fd, reinterpret_cast<sockaddr*>(&address), &size) == 0;
    close(fd);
    if (!selected)
        throw std::runtime_error("Could not select a loopback port");
    return ntohs(address.sin_port);
}

class TestApp {
  public:
    ~TestApp() {
        if (!thread_.joinable())
            return;

        client_.reset();
        stopping_.store(true);
        if (loop_started_.load())
            this->queue_shutdown();
        thread_.join();
    }

    void start() {
        const auto port = loopback_port();
        auto config = std::ofstream(root_.path() / "config.json");
        config << R"({"server":{"bind_address":"127.0.0.1","port":)" << port
               << R"(,"log_level":"warn"}})";
        config.close();
        if (!config)
            throw std::runtime_error("Could not write the E2E app config");

        // This executable owns its configuration and temporary filesystem.
        for (const auto* name :
             {"APP_SERVER", "APP_TEST_USER", "APP_TEST_PASSWORD",
              "APP_SERVER_BIND_ADDRESS", "APP_SERVER_PORT",
              "APP_SERVER_LOG_LEVEL", "APP_SERVER_STATE_DIRECTORY",
              "APP_SERVER_DATABASE", "APP_SERVER_DATABASE_BACKEND",
              "APP_SERVER_DATABASE_SQLITE",
              "APP_SERVER_DATABASE_SQLITE_FILENAME",
              "APP_SERVER_DATABASE_POSTGRES",
              "APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING",
              "APP_SERVER_DATABASE_MIGRATE_ON_STARTUP"}) {
            if (unsetenv(name) != 0)
                throw std::runtime_error(
                    "Could not clear E2E environment overrides");
        }
        if (const auto* connection = std::getenv("TEST_POSTGRES_CONNECTION");
            connection && *connection) {
            if (setenv("APP_SERVER_DATABASE_BACKEND", "postgres", 1) != 0 ||
                setenv("APP_SERVER_DATABASE_POSTGRES_CONNECTION_STRING",
                       connection, 1) != 0)
                throw std::runtime_error(
                    "Could not set the E2E database connection");
            if (forge().migrate(root_.path(), MigrationMode::apply) != 0)
                throw std::runtime_error("Could not prepare the E2E database");
        }
        const auto settings = load_config<Config>(root_.path());
        database_ =
            resolve_server_config(root_.path(), settings.server).database;
        if (setenv("APP_JWT_SECRET", std::string(64, '1').c_str(), 1) != 0)
            throw std::runtime_error("Could not set the E2E signing key");

        std::promise<int> stopped;
        auto result = stopped.get_future();
        thread_ = std::thread([this, stopped = std::move(stopped)]() mutable {
            try {
                drogon::app().registerBeginningAdvice([this] {
                    loop_started_.store(true);
                    if (stopping_.load())
                        this->queue_shutdown();
                });
                stopped.set_value(
                    APP_NAMESPACE::forge().run_server(root_.path()));
            } catch (...) {
                stopped.set_exception(std::current_exception());
            }
        });

        const auto deadline = std::chrono::steady_clock::now() + 10s;
        const auto probe = drogon::HttpRequest::newHttpRequest();
        probe->setPath("/");
        while (std::chrono::steady_clock::now() < deadline) {
            if (result.wait_for(0s) == std::future_status::ready) {
                const auto code = result.get();
                throw std::runtime_error(
                    "E2E app exited during startup with code " +
                    std::to_string(code));
            }
            if (loop_started_.load()) {
                if (!client_)
                    client_ =
                        drogon::HttpClient::newHttpClient("127.0.0.1", port);
                // Any HTTP response proves the listener is serving requests.
                if (client_->sendRequest(probe, 0.25).first ==
                    drogon::ReqResult::Ok)
                    return;
            }
            std::this_thread::sleep_for(10ms);
        }
        throw std::runtime_error("E2E app did not start within 10 seconds");
    }

    drogon::HttpClient& client() const { return *client_; }

    drogon::Task<DatabaseBackendPtr> database() const {
        if (!database_.postgres_connection.empty())
            co_return co_await open_postgres_database(
                database_.postgres_connection);
        co_return co_await open_sqlite_database(database_.sqlite_path);
    }

  private:
    void queue_shutdown() {
        if (!shutdown_queued_.test_and_set())
            drogon::app().getLoop()->queueInLoop([] { drogon::app().quit(); });
    }

    TemporaryRoot root_;
    DatabaseTarget database_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> loop_started_{false};
    std::atomic_flag shutdown_queued_;
    std::thread thread_;
    drogon::HttpClientPtr client_;
};

TestApp& running_app() {
    using Startup = std::variant<std::unique_ptr<TestApp>, std::exception_ptr>;
    // Initialize Drogon before the fixture so teardown runs in reverse order.
    static const Startup startup = []() -> Startup {
        try {
            (void)drogon::app();
            auto app = std::make_unique<TestApp>();
            app->start();
            return app;
        } catch (...) {
            return std::current_exception();
        }
    }();
    if (const auto* error = std::get_if<std::exception_ptr>(&startup))
        std::rethrow_exception(*error);
    return *std::get<std::unique_ptr<TestApp>>(startup);
}

}

drogon::HttpResponsePtr e2e_request(const drogon::HttpRequestPtr& request) {
    const auto [result, response] =
        running_app().client().sendRequest(request, 5.0);
    INFO("Request failed for " << request->path());
    REQUIRE(result == drogon::ReqResult::Ok);
    REQUIRE(response);
    return response;
}

drogon::HttpResponsePtr e2e_get(std::string path) {
    return e2e_request(drogon::Get, std::move(path));
}

drogon::HttpResponsePtr e2e_request(drogon::HttpMethod method, std::string path,
                                    const std::string& token,
                                    std::string body) {
    auto request = drogon::HttpRequest::newHttpRequest();
    request->setMethod(method);
    request->setPath(std::move(path));
    request->setPathEncode(false);
    if (!token.empty())
        request->addHeader("Authorization", "Bearer " + token);
    if (!body.empty()) {
        request->setContentTypeCode(drogon::CT_APPLICATION_JSON);
        request->setBody(std::move(body));
    }
    return e2e_request(request);
}

Json::Value e2e_response_data(const drogon::HttpResponsePtr& response,
                              drogon::HttpStatusCode status) {
    REQUIRE(response->statusCode() == status);
    const auto json = response->getJsonObject();
    REQUIRE(json);
    REQUIRE((*json)["success"].asBool());
    REQUIRE((*json)["data"].isArray());
    return (*json)["data"];
}

Json::Value e2e_response_item(const drogon::HttpResponsePtr& response,
                              drogon::HttpStatusCode status) {
    const auto data = e2e_response_data(response, status);
    REQUIRE(data.size() == 1);
    return data[0];
}

const E2eAccount& e2e_account() {
    static const auto account = [] {
        E2eAccount account{.username = "e2e-test-account", .token = {}};
        Json::Value payload;
        payload["username"] = account.username;
        payload["password"] = "example-password";
        const auto credentials = Json::FastWriter().write(payload);

        const auto signup =
            e2e_request(drogon::Post, "/api/signup", {}, credentials);
        REQUIRE(signup->statusCode() == drogon::k201Created);
        const auto login = e2e_response_item(
            e2e_request(drogon::Post, "/api/login", {}, credentials),
            drogon::k200OK);
        account.token = login["access_token"].asString();
        REQUIRE_FALSE(account.token.empty());
        return account;
    }();
    return account;
}

Tokens e2e_tokens() {
    (void)running_app();
    return Tokens(load_signing_key(), 1800s);
}

E2eFixtureAccount e2e_seed_account(std::string username) {
    const auto create = [&]() -> drogon::Task<UserRecord::Id> {
        auto& app = running_app();
        co_await drogon::switchThreadCoro(app.client().getLoop());
        auto database = co_await app.database();
        auto users = co_await UserDao::init(database);
        Workers workers(1, 1);
        auto hasher = test_password_hasher(workers);
        auto password_hash = co_await hasher.hash("example-password");
        UserRecord record{{username, std::move(password_hash)}};
        co_return co_await users.create(std::move(record));
    };
    const auto id = drogon::sync_wait(create());
    return {id, e2e_tokens().issue(username)};
}

void e2e_set_roles(UserRecord::Id id, std::vector<Role> roles) {
    const auto update = [&]() -> drogon::Task<bool> {
        auto& app = running_app();
        co_await drogon::switchThreadCoro(app.client().getLoop());
        auto database = co_await app.database();
        auto users = co_await UserDao::init(database);
        co_return co_await users.set_roles(id, std::move(roles));
    };
    REQUIRE(drogon::sync_wait(update()));
}
