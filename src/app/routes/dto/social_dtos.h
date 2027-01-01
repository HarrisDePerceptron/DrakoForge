#pragma once

#include "app_namespace.h"

#include <optional>
#include <string>

namespace APP_NAMESPACE {

struct SearchQuery {
    std::optional<std::string> q;
};
struct CursorQuery {
    std::optional<std::string> before_id;
    std::optional<std::string> before_time;
};

struct SocialTextBody {
    std::string text;
};

}
