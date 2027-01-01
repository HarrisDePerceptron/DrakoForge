#include "route_registrar.h"

#include <algorithm>
#include <stdexcept>

namespace APP_NAMESPACE::detail {

void RouteTable::install(const std::vector<RouteDefinition>& routes) {
    auto pending = installed_;
    for (const auto& route : routes) {
        const auto clash =
            std::ranges::find_if(pending, [&](const auto& existing) {
                return routes_clash(route.match(), existing.match());
            });
        if (clash != pending.end())
            throw std::invalid_argument("Route clash: " + route.path + " and " +
                                        clash->path);
        pending.push_back({route.method, route.path, route.operations});
    }

    for (const auto& route : routes)
        route.install(server_, route.path);
    installed_.swap(pending);
}

}
