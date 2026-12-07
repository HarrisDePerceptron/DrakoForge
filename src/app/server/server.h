#pragma once

#include "app/config.h"
#include "app/services/services.h"
#include "framework/http/drakoforge_app.h"
#include "routes/route.h"

#include <utility>

namespace APP_NAMESPACE {

inline drogon::Task<std::shared_ptr<Services>>
setup_server(Daos daos, const Config& config, const ServerRuntime& runtime) {
    co_return co_await initialize_services(std::move(daos), config, runtime);
}

inline auto forge() {
    auto app = DrakoForgeApp<Config>{}.setup(setup_server);
    register_app_routes(app);
    return app;
}

}
