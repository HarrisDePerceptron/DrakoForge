#include "password_hasher.h"
#include "framework/support/workers.h"

#include <sodium.h>
#include <array>
#include <stdexcept>

namespace APP_NAMESPACE {

PasswordHasher::PasswordHasher(Workers& workers)
    : PasswordHasher(workers, {crypto_pwhash_OPSLIMIT_INTERACTIVE,
                               crypto_pwhash_MEMLIMIT_INTERACTIVE}) {}

PasswordHasher::PasswordHasher(Workers& workers, Cost cost)
    : workers_(workers), cost_(cost) {}

drogon::Task<std::string> PasswordHasher::hash(std::string password) const {
    auto hash_job = [password = std::move(password), cost = cost_] {
        std::array<char, crypto_pwhash_STRBYTES> encoded;
        if (crypto_pwhash_str(encoded.data(), password.data(), password.size(),
                              cost.operations, cost.memory_bytes) != 0)
            throw std::runtime_error("could not hash user password");
        return std::string(encoded.data());
    };
    co_return co_await workers_.get().run_blocking(std::move(hash_job));
}

drogon::Task<bool> PasswordHasher::verify(std::string password,
                                          std::string encoded) const {
    auto verify_job = [password = std::move(password),
                       encoded = std::move(encoded)] {
        return crypto_pwhash_str_verify(encoded.c_str(), password.data(),
                                        password.size()) == 0;
    };
    co_return co_await workers_.get().run_blocking(std::move(verify_job));
}

}
