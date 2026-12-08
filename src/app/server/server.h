#pragma once

#include "app/config.h"
#include "app_dependencies.h"
#include "app/services/services.h"
#include "framework/http/drakoforge_app.h"
#include "framework/support/log.h"
#include "routes/route.h"

#include <utility>

namespace APP_NAMESPACE {

inline drogon::Task<AppDependencies>
setup_server(Daos daos, const Config& config, const ServerRuntime& runtime) {
    runtime.log().write(LogLevel::info, "Running setup");
    auto services =
        co_await initialize_services(std::move(daos), config, runtime);
    co_return AppDependencies{
        .users = {services, &services->users},
        .social = {services, &services->social},
        .todo_lists = services->todo_lists,
        .todo_items = services->todo_items,
        .public_url_prefix = {runtime.config().public_url_prefix},
    };
}

inline auto forge() {
    auto app = DrakoForgeApp<Config>{}.setup(setup_server);
    register_app_routes(app);
    return app;
}

}
