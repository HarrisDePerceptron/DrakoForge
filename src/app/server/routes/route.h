#pragma once

#include "app/config.h"
#include "app/services/content_client.h"
#include "app/services/services.h"
#include "account_dtos.h"
#include "social_dtos.h"
#include "upload_dtos.h"
#include "framework/auth/auth.h"
#include "framework/crud/crud_router.h"
#include "framework/http/drakoforge_app.h"
#include "framework/http/json_response.h"
#include "framework/http/pagination.h"
#include "framework/http/server_runtime.h"
#include "framework/storage/uploads.h"
#include "framework/support/log.h"
#include "framework/support/validation.h"

#ifdef APP_INCLUDE_DOCS
#include "docs_content.h"
#endif

#include <drogon/drogon.h>

#include <algorithm>
#include <charconv>
#include <concepts>
#include <map>

namespace APP_NAMESPACE {

using ServerApp = DrakoForgeApp<Config, std::shared_ptr<Services>>;

namespace route_detail {

using namespace drogon;

inline Task<HttpResponsePtr> status(HttpRequestPtr request) {
    co_return api_ok(*request, std::map<std::string, bool>{{"ok", true}});
}

inline void register_demo_routes(ServerRuntime& runtime) {
    runtime.routes().get<"/status">(status).build();
}

#ifdef APP_INCLUDE_DOCS
inline HttpResponsePtr render_chapter(const std::string& asset_prefix,
                                      std::size_t number) {
    const auto& chapters = docs_content::chapters;
    const auto& chapter = chapters[number - 1];
    using Links = std::vector<std::pair<std::string, std::string_view>>;

    Links navigation;
    for (const auto& entry : chapters)
        navigation.emplace_back("/docs/" + std::string(entry.slug),
                                entry.title);

    Links outline;
    for (const auto& heading : chapter.outline)
        outline.emplace_back("#" + std::string(heading.id), heading.label);

    HttpViewData data;
    data.insert("public_url_prefix", HttpViewData::htmlTranslate(asset_prefix));
    data.insert("chapter_title", HttpViewData::htmlTranslate(chapter.title));
    data.insert("chapter_html", std::string(chapter.html));
    data.insert("chapter_number", number);
    data.insert("chapters", std::move(navigation));
    data.insert("outline", std::move(outline));
    return HttpResponse::newHttpViewResponse("AppViews::docs", data);
}

inline Task<HttpResponsePtr> docs_home(const std::string& asset_prefix,
                                       HttpRequestPtr) {
    co_return render_chapter(asset_prefix, 1);
}

inline Task<HttpResponsePtr> docs_chapter(const std::string& asset_prefix,
                                          HttpRequestPtr, std::string slug) {
    const auto& chapters = docs_content::chapters;
    const auto chapter =
        std::ranges::find(chapters, slug, &docs_content::Chapter::slug);
    if (chapter == chapters.end())
        co_return HttpResponse::newNotFoundResponse();

    const auto number =
        static_cast<std::size_t>(chapter - chapters.begin()) + 1;
    co_return render_chapter(asset_prefix, number);
}

inline void register_docs_routes(ServerRuntime& runtime) {
    runtime.routes<"/docs">()
        .with(runtime.config().public_url_prefix)
        .get<"">(docs_home)
        .get<"/{1}">(docs_chapter)
        .build();
}
#endif

inline Cookie session_cookie(const HttpRequestPtr& request, std::string value,
                             int max_age) {
    Cookie cookie(session_cookie_name, std::move(value));
    cookie.setPath("/");
    cookie.setHttpOnly(true);
    cookie.setSameSite(Cookie::SameSite::kStrict);
    cookie.setSecure(request->isOnSecureConnection());
    cookie.setMaxAge(max_age);
    return cookie;
}

inline Credentials read_credentials(const HttpRequestPtr& request,
                                    std::size_t max_body_bytes) {
    Credentials credentials;
    const auto body = request->body();
    if (request->contentType() != CT_APPLICATION_JSON ||
        body.size() > max_body_bytes || glz::validate_json(body) ||
        glz::read<glz::opts{.error_on_missing_keys = true}>(credentials,
                                                            body) ||
        credentials.username.empty() || credentials.username.size() > 128 ||
        credentials.password.empty() || credentials.password.size() > 1024) {
        throw RequestValidationError("Send a JSON username and password.");
    }
    return credentials;
}

inline Task<HttpResponsePtr> signup(std::shared_ptr<Services> services,
                                    HttpRequestPtr request) {
    auto credentials = read_credentials(request, 8192);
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
    if (!co_await services->users.signup(std::move(credentials))) {
        co_return api_error(*request, k409Conflict, "CONFLICT",
                            "That username is already taken.");
    }
    co_return api_ok(*request, std::move(identity), k201Created);
}

inline Task<HttpResponsePtr> login(std::shared_ptr<Services> services,
                                   const Tokens& tokens,
                                   HttpRequestPtr request) {
    const auto credentials = read_credentials(request, 4096);
    const auto roles = co_await services->users.authenticate(
        credentials.username, credentials.password);
    if (!roles) {
        co_return api_error(*request, k401Unauthorized, "UNAUTHORIZED",
                            "Invalid username or password.");
    }

    std::vector<std::string> names;
    names.reserve(roles->size());
    for (const auto role : *roles)
        names.emplace_back(role_name(role));
    const auto token = tokens.issue(credentials.username, names);
    const auto lifetime = tokens.lifetime().count();
    auto response = api_ok(*request, LoginResult{token, "Bearer", lifetime});
    response->addCookie(
        session_cookie(request, token, static_cast<int>(lifetime)));
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

inline Task<HttpResponsePtr> logout(HttpRequestPtr request) {
    auto response = api_ok(*request);
    response->addCookie(session_cookie(request, "expired", 0));
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

inline Task<HttpResponsePtr> current_user(HttpRequestPtr request) {
    auto response = api_ok(*request, Identity{get_current_username(*request)});
    response->addHeader("Cache-Control", "no-store");
    co_return response;
}

inline void register_auth_routes(ServerRuntime& runtime,
                                 const std::shared_ptr<Services>& services) {
    auto routes = runtime.routes<"/api">();
    auto accounts = routes.with(services)
                        .post<"/signup">(signup)
                        .with(std::cref(runtime.tokens()))
                        .post<"/login">(login);
    routes.post<"/logout">(logout)
        .get<"/me">(Auth(), current_user)
        .merge(accounts)
        .build();
}

inline std::int64_t positive_integer(std::string_view value) {
    std::int64_t number{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end || number < 1) {
        throw RequestValidationError(
            "Use a positive integer for the post ID or page.");
    }
    return number;
}

inline std::string normalize_text(std::string_view text, std::size_t limit,
                                  bool allow_blank = false) {
    text = trim_ascii_whitespace(text);
    const auto length = utf8_code_point_count(text);
    if ((!allow_blank && text.empty()) || !length || *length > limit ||
        text.contains('\0')) {
        throw RequestValidationError("Enter text within the character limit.");
    }
    return std::string(text);
}

inline std::string read_text(const HttpRequest& request, std::size_t limit) {
    SocialTextBody payload;
    const auto body = request.body();
    if (request.contentType() != CT_APPLICATION_JSON || body.size() > 8192 ||
        glz::validate_json(body) ||
        glz::read<glz::opts{.error_on_missing_keys = true}>(payload, body)) {
        throw RequestValidationError("Send a JSON text field.");
    }
    return normalize_text(payload.text, limit);
}

inline HttpResponsePtr missing_post(const HttpRequest& request) {
    return api_error(request, k404NotFound, "NOT_FOUND",
                     "That post could not be found.");
}

inline HttpResponsePtr unauthorized(const HttpRequest& request) {
    return api_error(request, k401Unauthorized, "UNAUTHORIZED",
                     "Sign in to use the social feed.");
}

inline HttpResponsePtr no_store(HttpResponsePtr response) {
    response->addHeader("Cache-Control", "no-store");
    return response;
}

inline HttpResponsePtr no_store_on_success(HttpResponsePtr response) {
    if (response->statusCode() == k200OK)
        return no_store(std::move(response));
    return response;
}

inline HttpResponsePtr render_page(const std::string& view,
                                   const std::string& public_url_prefix) {
    HttpViewData data;
    data.insert("public_url_prefix", public_url_prefix);
#ifdef APP_INCLUDE_DOCS
    data.insert("docs_enabled", true);
#endif
    return no_store(HttpResponse::newHttpViewResponse(view, data));
}

inline Task<HttpResponsePtr> feed_page(std::shared_ptr<Services> services,
                                       const Tokens& tokens,
                                       const std::string& public_url_prefix,
                                       HttpRequestPtr request) {
    const auto token = tokens.verify(request->getCookie(session_cookie_name));
    if (!token || !co_await services->users.find_id(token->subject)) {
        co_return no_store(
            HttpResponse::newRedirectionResponse("/social/login"));
    }
    co_return render_page("AppViews::social", public_url_prefix);
}

inline Task<HttpResponsePtr> redirect_to_feed(HttpRequestPtr) {
    co_return no_store(HttpResponse::newRedirectionResponse("/"));
}

inline Task<HttpResponsePtr> login_page(const std::string& public_url_prefix,
                                        HttpRequestPtr) {
    co_return render_page("AppViews::social_login", public_url_prefix);
}

inline Task<HttpResponsePtr> search(std::shared_ptr<Services> services,
                                    HttpRequestPtr request) {
    const auto viewer =
        co_await services->users.find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    auto matches = co_await services->social.search(
        normalize_text(request->getParameter("q"), 128, true), services->users);
    co_return no_store(api_ok(*request, std::move(matches)));
}

inline Task<HttpResponsePtr> view_post(std::shared_ptr<Services> services,
                                       HttpRequestPtr request, std::string id) {
    const auto viewer =
        co_await services->users.find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    auto post = co_await services->social.view(*viewer, positive_integer(id));
    if (!post)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, std::move(*post)));
}

inline Task<HttpResponsePtr> list_user_posts(std::shared_ptr<Services> services,
                                             HttpRequestPtr request,
                                             std::string id) {
    const auto viewer =
        co_await services->users.find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    const auto page = read_page(*request);
    auto profile = co_await services->social.user_posts(
        *viewer, positive_integer(id), page, services->users);
    if (!profile)
        co_return api_error(*request, k404NotFound, "NOT_FOUND",
                            "That person could not be found.");
    co_return no_store_on_success(api_ok(*request, std::move(*profile)));
}

inline Task<HttpResponsePtr> list_posts(std::shared_ptr<Services> services,
                                        HttpRequestPtr request) {
    const auto user =
        co_await services->users.find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    auto posts = co_await services->social.feed(*user, read_page(*request));
    co_return no_store_on_success(api_ok(*request, std::move(posts)));
}

inline Task<HttpResponsePtr> create_post(std::shared_ptr<Services> services,
                                         HttpRequestPtr request) {
    const auto username = get_current_username(*request);
    const auto user = co_await services->users.find_id(username);
    if (!user)
        co_return unauthorized(*request);
    auto post = co_await services->social.post(*user, username,
                                               read_text(*request, 280));
    co_return no_store(api_ok(*request, std::move(post), k201Created));
}

inline Task<HttpResponsePtr> list_comments(std::shared_ptr<Services> services,
                                           HttpRequestPtr request,
                                           std::string id) {
    const auto user =
        co_await services->users.find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    const auto post = positive_integer(id);
    const auto& parameters = request->getParameters();
    std::optional<PagedResult<CommentView>> comments;
    if (parameters.contains("before_id") ||
        parameters.contains("before_time")) {
        const auto& time = request->getParameter("before_time");
        const auto& before_id = request->getParameter("before_id");
        if (time.empty() || before_id.empty() || parameters.contains("page")) {
            throw RequestValidationError(
                "Send before_time and before_id together without page.");
        }
        comments = co_await services->social.older_comments(
            post, CommentCursor{time, positive_integer(before_id)},
            services->users);
    } else {
        comments = co_await services->social.thread(post, read_page(*request),
                                                    services->users);
    }
    if (!comments)
        co_return missing_post(*request);
    co_return no_store_on_success(api_ok(*request, std::move(*comments)));
}

inline Task<HttpResponsePtr> create_comment(std::shared_ptr<Services> services,
                                            HttpRequestPtr request,
                                            std::string id) {
    const auto username = get_current_username(*request);
    const auto user = co_await services->users.find_id(username);
    if (!user)
        co_return unauthorized(*request);
    const auto post = positive_integer(id);
    auto comment = co_await services->social.comment(post, *user, username,
                                                     read_text(*request, 500));
    if (!comment)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, std::move(*comment), k201Created));
}

inline Task<HttpResponsePtr> set_like(std::shared_ptr<Services> services,
                                      HttpRequestPtr request, std::string id,
                                      bool liked) {
    const auto user =
        co_await services->users.find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    auto like =
        co_await services->social.like(positive_integer(id), *user, liked);
    if (!like)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, *like));
}

inline Task<HttpResponsePtr> like_post(std::shared_ptr<Services> services,
                                       HttpRequestPtr request, std::string id) {
    return set_like(std::move(services), std::move(request), std::move(id),
                    true);
}

inline Task<HttpResponsePtr> unlike_post(std::shared_ptr<Services> services,
                                         HttpRequestPtr request,
                                         std::string id) {
    return set_like(std::move(services), std::move(request), std::move(id),
                    false);
}

inline void register_social_routes(ServerRuntime& runtime,
                                   const std::shared_ptr<Services>& services) {
    const auto& asset_prefix = runtime.config().public_url_prefix;

    runtime.routes()
        .with(services, std::cref(runtime.tokens()), asset_prefix)
        .get<"/">(feed_page)
        .build();

    runtime.routes().get<"/social">(redirect_to_feed).build();

    runtime.routes()
        .with(asset_prefix)
        .get<"/social/login">(login_page)
        .build();

    runtime.routes<"/api">()
        .with(services)
        .get<"/search">(Auth(), search)
        .get<"/users/{1}/posts">(Auth(), list_user_posts)
        .build();

    runtime.routes<"/api/posts">()
        .with(services)
        .get<"">(Auth(), list_posts)
        .post<"">(Auth(), create_post)
        .get<"/{1}">(Auth(), view_post)
        .get<"/{1}/comments">(Auth(), list_comments)
        .post<"/{1}/comments">(Auth(), create_comment)
        .put<"/{1}/like">(Auth(), like_post)
        .del<"/{1}/like">(Auth(), unlike_post)
        .build();
}

inline Task<UserRecord::Id> require_todo_owner(const Services& services,
                                               const HttpRequest& request) {
    const auto owner =
        co_await services.users.find_id(get_current_username(request));
    if (!owner)
        throw AuthenticationRequired("Sign in to use your todo lists.");
    co_return *owner;
}

template <auto service_member>
inline auto require_record_owner(std::shared_ptr<const Services> services) {
    return [services = std::move(services)](
               const HttpRequestPtr& request) -> Task<HttpResponsePtr> {
        const auto& path = request->getRoutingParameters();
        if (path.empty())
            co_return nullptr;

        const auto id = parse_crud_integer<TodoList::Id>(path.front());
        const auto owner = co_await require_todo_owner(*services, *request);
        if (!co_await ((*services).*service_member)->owns(owner, id))
            co_return api_error(*request, k404NotFound, "NOT_FOUND",
                                "Resource not found.");

        co_return nullptr;
    };
}

inline TodoList::Id read_todo_list_id(const HttpRequest& request) {
    for (const auto& [name, value] : request.parameters()) {
        if (name != "page" && name != "per_page" && name != "list_id")
            throw CrudValidationError("Unknown item filter.");
    }
    const auto list_id =
        parse_crud_integer<TodoList::Id>(request.getParameter("list_id"));
    if (list_id <= 0)
        throw CrudValidationError("Use a positive list_id as the item filter.");
    return list_id;
}

template <typename Service>
class TodoRouter final : public CrudRouter<Service> {
    using Base = CrudRouter<Service>;

    using typename Base::Items;
    using typename Base::Policy;
    using typename Base::Request;
    using typename Base::Response;

  public:
    TodoRouter(std::shared_ptr<const Service> service,
               std::shared_ptr<const Services> services)
        : Base(std::move(service)), services_(std::move(services)) {}

  protected:
    Task<Items> list(const Request& request, PageQuery page) const override {
        const auto owner = co_await require_todo_owner(*services_, request);
        if constexpr (std::same_as<Service, TodoListService>) {
            co_return co_await this->service().list_for(
                owner, page, read_crud_filters<Service>(request));
        } else {
            co_return co_await this->service().list_for(
                owner, read_todo_list_id(request), page);
        }
    }

    Task<Response> create(const Request& request) const override {
        const auto owner = co_await require_todo_owner(*services_, request);
        co_return co_await this->service().create_for(
            owner, Policy::parse_create(this->object_body(request)));
    }

  private:
    std::shared_ptr<const Services> services_;
};

inline Task<HttpResponsePtr>
list_user_todos(std::shared_ptr<const Services> services,
                HttpRequestPtr request, std::string user_id) {
    const auto id = parse_crud_integer<UserRecord::Id>(user_id);
    if (id <= 0)
        throw RequestValidationError("Invalid user ID.");

    const auto owner = co_await require_todo_owner(*services, *request);
    if (id != owner)
        co_return api_error(*request, k404NotFound, "NOT_FOUND",
                            "Resource not found.");

    auto lists = co_await services->todo_lists->list_for(
        owner, read_page(*request, 100),
        read_crud_filters<TodoListService>(*request));
    co_return api_ok(*request, std::move(lists));
}

inline Task<HttpResponsePtr> todo_page(const std::string& asset_prefix,
                                       HttpRequestPtr) {
    HttpViewData data;
    data.insert("public_url_prefix", asset_prefix);
    co_return HttpResponse::newHttpViewResponse("AppViews::todos", data);
}

inline void register_todo_routes(ServerRuntime& runtime,
                                 const std::shared_ptr<Services>& services) {
    runtime.routes()
        .with(runtime.config().public_url_prefix)
        .get<"/todos">(todo_page)
        .build();

    auto lists = std::make_shared<TodoRouter<TodoListService>>(
        services->todo_lists, services);
    lists
        ->route<"/api/todo-lists">(
            runtime, Auth(),
            require_record_owner<&Services::todo_lists>(services))
        .build();

    auto items = std::make_shared<TodoRouter<TodoItemService>>(
        services->todo_items, services);
    items
        ->route<"/api/todo-items">(
            runtime, Auth(),
            require_record_owner<&Services::todo_items>(services))
        .build();

    runtime.routes<"/api/users">()
        .with(std::shared_ptr<const Services>(services))
        .get<"/{1}/todo-lists">(Auth(), list_user_todos)
        .build();
}

inline constexpr RoutePath download_prefix{"/public/uploads"};

inline Task<HttpResponsePtr> upload(const ServerRuntime& runtime,
                                    HttpRequestPtr request) {
    const auto saved = co_await runtime.run_blocking(
        [&] -> std::expected<std::string, UploadError> {
            MultiPartParser parser;
            if (parser.parse(request) != 0 || parser.getFiles().size() != 1 ||
                parser.getFiles().front().getItemName() != "file") {
                return std::unexpected(UploadError::empty);
            }
            return runtime.uploads().save(
                parser.getFiles().front().fileContent());
        });

    if (!saved) {
        switch (saved.error()) {
        case UploadError::empty:
            co_return api_error(*request, k400BadRequest, "VALIDATION_FAILED",
                                "Choose one file to upload.");
        case UploadError::too_large: {
            const auto limit = runtime.uploads().maximum_bytes();
            auto message = limit == max_upload_bytes
                               ? std::string("The file exceeds 10 MiB.")
                               : "The file exceeds the " +
                                     std::to_string(limit) + " byte limit.";
            co_return api_error(*request, k413RequestEntityTooLarge,
                                "PAYLOAD_TOO_LARGE", std::move(message));
        }
        case UploadError::unsupported:
            co_return api_error(*request, k415UnsupportedMediaType,
                                "UNSUPPORTED_MEDIA_TYPE",
                                "Choose a PDF or a supported image.");
        }
    }

    const auto url = std::string(download_prefix.view()) + '/' + *saved;
    auto response = api_ok(*request, UploadResult{url}, k201Created);
    response->addHeader("Location", url);
    co_return response;
}

inline Task<HttpResponsePtr> download(const ServerRuntime& runtime,
                                      HttpRequestPtr request,
                                      std::string name) {
    co_return co_await runtime.run_blocking([&] {
        const auto file = runtime.uploads().find(name);
        if (!file)
            return api_error(*request, k404NotFound, "NOT_FOUND",
                             "Upload not found.");
        auto response = HttpResponse::newFileResponse(
            file->first.string(), name, CT_CUSTOM,
            std::string(file->second.mime), request);
        response->addHeader("X-Content-Type-Options", "nosniff");
        return response;
    });
}

inline void register_upload_routes(ServerRuntime& runtime) {
    runtime.routes<"/api">()
        .with(std::cref(runtime))
        .post<"/uploads">(Auth(), upload)
        .build();

    runtime.routes<download_prefix>()
        .with(std::cref(runtime))
        .get<"/{1}">(download)
        .build();
}

inline Task<HttpResponsePtr> content(const Logger& log,
                                     HttpRequestPtr request) {
    const auto result = co_await fetch_content();
    if (result)
        co_return api_ok(*request, *result);

    if (result.error() == ContentError::timeout) {
        log.write(LogLevel::warn, "Content provider timed out");
        co_return api_error(*request, k504GatewayTimeout, "GATEWAY_TIMEOUT",
                            "The content provider timed out.");
    }
    log.write(LogLevel::warn, "Content provider returned an unusable response");
    co_return api_error(*request, k502BadGateway, "BAD_GATEWAY",
                        "Could not fetch content from the provider.");
}

inline void register_content_routes(ServerRuntime& runtime) {
    runtime.routes()
        .with(std::cref(runtime.log()))
        .get<"/api/content">(content)
        .build();
}

}

inline void register_app_routes(ServerApp& app) {
    app.routes(route_detail::register_demo_routes)
#ifdef APP_INCLUDE_DOCS
        .routes(route_detail::register_docs_routes)
#endif
        .routes(route_detail::register_auth_routes)
        .routes(route_detail::register_social_routes)
        .routes(route_detail::register_todo_routes)
        .routes(route_detail::register_upload_routes)
        .routes(route_detail::register_content_routes);
}

}
