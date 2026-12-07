#pragma once

#include "framework/crud/crud_service.h"
#include "framework/support/validation.h"

namespace APP_NAMESPACE::todo_detail {

inline void normalize_title(std::string& title) {
    const auto text = trim_ascii_whitespace(title);
    const auto length = utf8_code_point_count(text);
    if (!length || *length == 0 || *length > 120 || text.contains('\0'))
        throw CrudValidationError("Enter a title of 1 to 120 characters.");

    title = std::string(text);
}

}
