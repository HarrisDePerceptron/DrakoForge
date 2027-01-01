#include "route.h"

#include "app/routes/dto/status_dtos.h"
#include "framework/http/json_response.h"

#include <drogon/drogon.h>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

Task<APP_NAMESPACE::Result<StatusPayload>> status() {
    co_return StatusPayload{true};
}

}

void register_demo_routes(ServerRuntime& runtime) {
    runtime.routes().get<"/status">(status).build();
}

}
