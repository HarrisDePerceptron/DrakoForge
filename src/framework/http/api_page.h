#pragma once

#include <string>

namespace APP_NAMESPACE::detail {
std::string api_page(const std::string& path, const std::string& json,
                     bool live_test);
std::string scalar_bundle();
}
