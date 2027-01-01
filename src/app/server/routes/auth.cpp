#include "route.h"

#include "app/routes/dto/account_dtos.h"
#include "app/services/user_service.h"
#include "framework/auth/auth.h"
#include "framework/http/json_response.h"

#include <drogon/drogon.h>

#include <algorithm>
#include <iterator>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

Cookie session_cookie(const HttpRequestPtr& request, std::string value,
                      int max_age) {
    Cookie cookie(session_cookie_name, std::move(value));
    cookie.setPath("/");
    cookie.setHttpOnly(true);
    cookie.setSameSite(Cookie::SameSite::kStrict);
    cookie.setSecure(request->isOnSecureConnection());
    cookie.setMaxAge(max_age);
    return cookie;
}

Credentials read_credentials(Credentials credentials) {
    if (credentials.username.empty() || credentials.username.size() > 128 ||
        credentials.password.empty() || credentials.password.size() > 1024) {
        throw RequestValidationError("Send a JSON username and password.");
    }
    return credentials;
}

Task<APP_NAMESPACE::Result<Identity, 201>>
signup(std::shared_ptr<const UserService> users, HttpRequestPtr request,
       Body<Credentials, 8192, "Send a JSON username and password."> body) {
    auto credentials = read_credentials(std::move(body.value));
    const auto& name = credentials.username;
    if (name.size() < 3 || name.size() > 32 ||
        name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTU"
                               "VWXYZ0123456789_-") != std::string::npos ||
        credentials.password.size() < 8) {
        throw RequestValidationError(
            "Use 3–32 letters, digits, underscores, or hyphens for the "
            "username, and at least 8 bytes for the password.");
    }
    Identity identity{name};
    if (!co_await users->signup(std::move(credentials))) {
        co_return api_error(*request, k409Conflict, "CONFLICT",
                            "That username is already taken.");
    }
    co_return identity;
}

Task<APP_NAMESPACE::Result<LoginResult>>
login(std::shared_ptr<const UserService> users, const Tokens& tokens,
      HttpRequestPtr request,
      Body<Credentials, 4096, "Send a JSON username and password."> body) {
    const auto credentials = read_credentials(std::move(body.value));
    const auto roles = co_await users->authenticate(credentials.username,
                                                    credentials.password);
    if (!roles) {
        co_return api_error(*request, k401Unauthorized, "UNAUTHORIZED",
                            "Invalid username or password.");
    }

    std::vector<std::string> names;
    names.reserve(roles->size());
    std::ranges::transform(
        *roles, std::back_inserter(names),
        [](const auto role) { return std::string(role_name(role)); });
    const auto token = tokens.issue(credentials.username, names);
    const auto lifetime = tokens.lifetime().count();
    auto response = api_ok(*request, LoginResult{token, "Bearer", lifetime});
    response->addCookie(
        session_cookie(request, token, static_cast<int>(lifetime)));
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

Task<APP_NAMESPACE::Result<void>> logout(HttpRequestPtr request) {
    auto response = api_ok(*request);
    response->addCookie(session_cookie(request, "expired", 0));
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

Task<APP_NAMESPACE::Result<Identity>> current_user(HttpRequestPtr request) {
    auto response = api_ok(*request, Identity{get_current_username(*request)});
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

}

void register_auth_routes(ServerRuntime& runtime,
                          std::shared_ptr<const UserService> users,
                          const Tokens& tokens) {
    auto routes = runtime.routes<"/api">();
    auto accounts =
        routes.with(users)
            .post<"/signup">(signup)
            .document(ApiDoc("Sign up").error(409, "Username already taken"))
            .with(std::cref(tokens))
            .post<"/login">(login)
            .document(ApiDoc("Login").error(401, "Invalid credentials"));
    routes.post<"/logout">(logout)
        .get<"/me">(Auth(), current_user)
        .merge(accounts)
        .build();
}

}
