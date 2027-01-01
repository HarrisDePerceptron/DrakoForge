#pragma once

#include "http_reply.h"

#include <drogon/HttpClient.h>
#include <string>
#include <string_view>
#include <future>

namespace http_test {

inline constexpr auto fixture_signing_key = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";

class FixtureClient {
  public:
    explicit FixtureClient(std::string prefix, std::string bearer = {},
                           std::string session = {});

    static FixtureClient member();

    auto get_async(std::string path) const
        -> std::future<drogon::HttpResponsePtr>;
    auto get(const std::string_view path) const -> drogon::HttpResponsePtr;
    auto post(const std::string_view path, const std::string_view body,
              double timeout_seconds = 2) const -> drogon::HttpResponsePtr;
    auto patch(const std::string_view path, const std::string_view body) const
        -> drogon::HttpResponsePtr;
    auto remove(const std::string_view path) const -> drogon::HttpResponsePtr;

  private:
    auto send(drogon::HttpMethod method, const std::string_view path,
              const std::string_view body = {},
              double timeout_seconds = 2) const -> drogon::HttpResponsePtr;

    std::string prefix_;
    std::string bearer_;
    std::string session_;
    drogon::HttpClientPtr client_;
};

}
