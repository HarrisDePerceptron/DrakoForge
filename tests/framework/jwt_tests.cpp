#include "app/dao/records/user_records.h"
#include "framework/auth/tokens.h"
#include "framework/support/base_config.h"
#include "support/saved_environment.h"
#include "support/temporary_directory.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <sodium.h>
#include <string>
#include <vector>

namespace {
using namespace APP_NAMESPACE;
using test_support::SavedEnvironment;
using test_support::TemporaryDirectory;
using namespace std::chrono_literals;

TEST_CASE("An existing environment variable overrides .env", "[config]") {
    REQUIRE(sodium_init() >= 0);
    TemporaryDirectory temporary;
    SavedEnvironment saved("APP_JWT_SECRET");
    const auto path = temporary.path() / ".env";
    REQUIRE(unsetenv("APP_JWT_SECRET") == 0);

    CHECK(load_signing_key().size() == 32);
    std::ofstream(path) << "APP_JWT_SECRET=" << std::string(64, 'a') << '\n';
    load_environment(path);
    CHECK(load_signing_key() == std::string(32, static_cast<char>(0xaa)));

    REQUIRE(setenv("APP_JWT_SECRET", std::string(64, '1').c_str(), 1) == 0);
    load_environment(path);
    CHECK(load_signing_key() == std::string(32, '\x11'));
    REQUIRE(setenv("APP_JWT_SECRET", "invalid", 1) == 0);
    CHECK_THROWS(load_signing_key());
    REQUIRE(setenv("APP_JWT_SECRET", std::string(64, 'z').c_str(), 1) == 0);
    CHECK_THROWS(load_signing_key());
}

TEST_CASE("Glaze JWT serialization and verification preserve signed claims",
          "[jwt]") {
    const auto key = std::string(32, 'x');
    const Tokens tokens(key, 1800s);
    const auto token =
        tokens.issue("demo-user", std::vector<std::string>{"member", "admin"});
    const auto verified = Tokens(key, 1800s).verify(token);
    REQUIRE(verified);
    CHECK(verified->subject == "demo-user");
    CHECK(verified->issuer == "drakoforge");
    REQUIRE(verified->issued_at);
    CHECK(verified->expires_at - *verified->issued_at == 1800s);
    CHECK(verified->header.at("alg").get<std::string>() == "HS256");
    CHECK(verified->claims.at("sub").get<std::string>() == "demo-user");
    CHECK(verified->roles<Role>() == std::vector{Role::admin, Role::member});
    CHECK_FALSE(Tokens(std::string(32, 'y'), 1800s).verify(token));
    CHECK_FALSE(tokens.verify(""));
    CHECK_FALSE(tokens.verify("garbage"));
    auto modified = token;
    const auto signature = modified.rfind('.') + 1;
    modified[signature] = modified[signature] == 'A' ? 'B' : 'A';
    CHECK_FALSE(tokens.verify(modified));
    const Tokens expired(key, -1s);
    CHECK_FALSE(tokens.verify(expired.issue("demo-user")));
    CHECK_FALSE(tokens.verify(tokens.issue("")));
}

TEST_CASE(
    "JWT verification preserves legacy claims and rejects malformed roles",
    "[jwt]") {
    const Tokens tokens(std::string(32, 'x'), 1800s);
    // Fixtures signed with the test key, with an expiration in 2100.
    constexpr auto legacy =
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InRlc3QifQ."
        "eyJpc3MiOiJhcHAtdGVtcGxhdGUiLCJzdWIiOiJsZWdhY3ktdXNlciIsImV4cCI6"
        "NDEwMjQ0NDgwMCwidGVuYW50X2lkIjoiZml4dHVyZSJ9."
        "gI68uq4ZB5g37sXO0_ir6DVcfC-CY6dfojAk4FWse6g";
    constexpr auto legacy_claims =
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InRlc3QifQ."
        "eyJpc3MiOiJkcmFrb2ZvcmdlIiwic3ViIjoibGVnYWN5LXVzZXIiLCJleHAiOjQx"
        "MDI0NDQ4MDAsInRlbmFudF9pZCI6ImZpeHR1cmUifQ."
        "kIA23ly6dUfcau71e332RoCwOTUl7tYcJuwIEmhbHbk";
    CHECK_FALSE(tokens.verify(legacy));

    const auto verified = tokens.verify(legacy_claims);
    REQUIRE(verified);
    CHECK(verified->subject == "legacy-user");
    CHECK_FALSE(verified->issued_at);
    CHECK(verified->roles<Role>().empty());
    CHECK(verified->header.at("kid").get<std::string>() == "test");
    CHECK(verified->claims.at("tenant_id").get<std::string>() == "fixture");

    constexpr auto scalar_roles =
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InRlc3QifQ."
        "eyJpc3MiOiJkcmFrb2ZvcmdlIiwic3ViIjoibGVnYWN5LXVzZXIiLCJleHAiOjQx"
        "MDI0NDQ4MDAsInRlbmFudF9pZCI6ImZpeHR1cmUiLCJyb2xlcyI6ImFkbWluIn0."
        "q057xfdfVyIPD57Ub8vi-IFNCEz47qaRTfYoQtofpB8";
    constexpr auto numeric_role =
        "eyJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6InRlc3QifQ."
        "eyJpc3MiOiJkcmFrb2ZvcmdlIiwic3ViIjoibGVnYWN5LXVzZXIiLCJleHAiOjQx"
        "MDI0NDQ4MDAsInRlbmFudF9pZCI6ImZpeHR1cmUiLCJyb2xlcyI6WzQyXX0."
        "jDmKyRQ4Cm_tNLx1XyZFTVmZq9BKZEYcbmsZSbkTgUg";
    CHECK_FALSE(tokens.verify(scalar_roles));
    CHECK_FALSE(tokens.verify(numeric_role));
}

}
