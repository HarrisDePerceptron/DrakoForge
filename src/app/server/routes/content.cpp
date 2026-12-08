#include "route.h"

#include "app/services/content_client.h"
#include "framework/http/json_response.h"
#include "framework/support/log.h"

#include <drogon/drogon.h>

#include <functional>

namespace APP_NAMESPACE::route_detail {

namespace {

using namespace drogon;

Task<HttpResponsePtr> content(const Logger& log, HttpRequestPtr request) {
    const auto result = co_await fetch_content();
    if (result)
        co_return api_ok(*request, *result);

    if (result.error() == ContentError::timeout) {
        log.write(LogLevel::warn, "Content provider timed out");
        co_return api_error(*request, k504GatewayTimeout, "GATEWAY_TIMEOUT",
                            "The content provider timed out.");
    }
    log.write(LogLevel::warn, "Content provider returned an unusable response");
    co_return api_error(*request, k502BadGateway, "BAD_GATEWAY",
                        "Could not fetch content from the provider.");
}

}

void register_content_routes(ServerRuntime& runtime) {
    runtime.routes()
        .with(std::cref(runtime.log()))
        .get<"/api/content">(content)
        .build();
}

}
