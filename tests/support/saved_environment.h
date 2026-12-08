#pragma once

#include "app_namespace.h"

#include <cstdlib>
#include <optional>
#include <string>

namespace APP_NAMESPACE::test_support {

class SavedEnvironment {
  public:
    explicit SavedEnvironment(const char* name) : name_(name) {
        if (const auto* value = std::getenv(name))
            old_ = value;
    }

    ~SavedEnvironment() {
        if (old_)
            setenv(name_, old_->c_str(), 1);
        else
            unsetenv(name_);
    }

  private:
    const char* name_;
    std::optional<std::string> old_;
};

}
