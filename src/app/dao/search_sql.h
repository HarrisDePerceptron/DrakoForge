#pragma once

#include <string>
#include <string_view>

namespace APP_NAMESPACE::search_sql {

inline std::string literal_pattern(std::string_view query) {
    std::string pattern = "%";
    for (const char character : query) {
        if (character == '!' || character == '%' || character == '_')
            pattern += '!';
        pattern += character;
    }
    return pattern + '%';
}

inline std::string ranking(std::string_view column, std::string_view marker) {
    const auto value = "lower(" + std::string(column) + ")";
    const auto query = "lower(" + std::string(marker) + ")";
    return "CASE WHEN " + value + " = " + query + " THEN 0 WHEN substr(" +
           value + ", 1, length(" + query + ")) = " + query +
           " THEN 1 ELSE 2 END";
}

}
