#pragma once

#include "app_namespace.h"

#include <cstdlib>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <unistd.h>

namespace APP_NAMESPACE::test_support {

class TemporaryDirectory {
  public:
    TemporaryDirectory()
        : path_((std::filesystem::temp_directory_path() / "app-test-XXXXXX")
                    .string()) {
        if (!mkdtemp(path_.data()))
            throw std::runtime_error("could not create test directory");
    }

    ~TemporaryDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path_, error);
    }

    std::filesystem::path path() const { return path_; }

  private:
    std::string path_;
};

}
