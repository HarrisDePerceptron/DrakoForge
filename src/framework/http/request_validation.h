#pragma once

#include <map>
#include <stdexcept>
#include <string>
#include <vector>

namespace APP_NAMESPACE {

using ApiErrorFields = std::map<std::string, std::vector<std::string>>;

class AuthenticationRequired : public std::runtime_error {
  public:
    using std::runtime_error::runtime_error;
};

class RequestValidationError : public std::runtime_error {
  public:
    explicit RequestValidationError(std::string message,
                                    ApiErrorFields details = {})
        : std::runtime_error(std::move(message)), fields(std::move(details)) {}

    const ApiErrorFields fields;
};

}
