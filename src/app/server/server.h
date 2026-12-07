#pragma once

#include "app/config.h"
#include "app/services/services.h"
#include "framework/http/drakoforge_app.h"
#include "routes/route.h"

namespace APP_NAMESPACE {

inline auto forge() {
    auto app = DrakoForgeApp<Config>{}.setup(initialize_services);
    register_app_routes(app);
    return app;
}

}
