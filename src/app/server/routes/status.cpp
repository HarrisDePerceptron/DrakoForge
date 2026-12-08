#include "route.h"

#include "framework/http/json_response.h"

#include <drogon/drogon.h>

#include <map>

namespace APP_NAMESPACE::route_detail {

namespace {

using namespace drogon;

Task<HttpResponsePtr> status(HttpRequestPtr request) {
    co_return api_ok(*request, std::map<std::string, bool>{{"ok", true}});
}

}

void register_demo_routes(ServerRuntime& runtime) {
    runtime.routes().get<"/status">(status).build();
}

}
