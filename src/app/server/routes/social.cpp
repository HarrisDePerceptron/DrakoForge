#include "route.h"

#include "app/routes/dto/social_dtos.h"
#include "app/services/social_service.h"
#include "app/services/user_service.h"
#include "framework/auth/auth.h"
#include "framework/http/json_response.h"
#include "framework/http/pagination.h"
#include "framework/support/validation.h"

#include <drogon/drogon.h>

#include <charconv>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace APP_NAMESPACE {

namespace {

using namespace drogon;

std::int64_t positive_integer(std::string_view value) {
    std::int64_t number{};
    const auto end = value.data() + value.size();
    const auto result = std::from_chars(value.data(), end, number);
    if (result.ec != std::errc{} || result.ptr != end || number < 1) {
        throw RequestValidationError(
            "Use a positive integer for the post ID or page.");
    }
    return number;
}

std::string normalize_text(std::string_view text, std::size_t limit,
                           bool allow_blank = false) {
    text = trim_ascii_whitespace(text);
    const auto length = utf8_code_point_count(text);
    if ((!allow_blank && text.empty()) || !length || *length > limit ||
        text.contains('\0')) {
        throw RequestValidationError("Enter text within the character limit.");
    }
    return std::string(text);
}

struct SearchQuery {
    std::optional<std::string> q;
};
struct CursorQuery {
    std::optional<std::string> before_id, before_time;
};
HttpResponsePtr missing_post(const HttpRequest& request) {
    return api_error(request, k404NotFound, "NOT_FOUND",
                     "That post could not be found.");
}

HttpResponsePtr unauthorized(const HttpRequest& request) {
    return api_error(request, k401Unauthorized, "UNAUTHORIZED",
                     "Sign in to use the social feed.");
}

HttpResponsePtr no_store(HttpResponsePtr response) {
    response->addHeader("Cache-Control", "no-store");
    return response;
}

HttpResponsePtr no_store_on_success(HttpResponsePtr response) {
    if (response->statusCode() == k200OK)
        return no_store(std::move(response));
    return response;
}

HttpResponsePtr render_page(const std::string& view,
                            const std::string& public_url_prefix) {
    HttpViewData data;
    data.insert("public_url_prefix", public_url_prefix);
#ifdef APP_INCLUDE_DOCS
    data.insert("docs_enabled", true);
#endif
    return no_store(HttpResponse::newHttpViewResponse(view, data));
}

Task<HttpResponsePtr> feed_page(std::shared_ptr<const UserService> users,
                                const Tokens& tokens,
                                const std::string& public_url_prefix,
                                HttpRequestPtr request) {
    const auto token = tokens.verify(request->getCookie(session_cookie_name));
    if (!token || !co_await users->find_id(token->subject)) {
        co_return no_store(
            HttpResponse::newRedirectionResponse("/social/login"));
    }
    co_return render_page("AppViews::social", public_url_prefix);
}

Task<HttpResponsePtr> redirect_to_feed(HttpRequestPtr) {
    co_return no_store(HttpResponse::newRedirectionResponse("/"));
}

Task<HttpResponsePtr> login_page(const std::string& public_url_prefix,
                                 HttpRequestPtr) {
    co_return render_page("AppViews::social_login", public_url_prefix);
}

Task<APP_NAMESPACE::Result<SearchResults>>
search(std::shared_ptr<const UserService> users,
       std::shared_ptr<const SocialService> social, HttpRequestPtr request,
       Query<SearchQuery> query) {
    const auto viewer = co_await users->find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    auto matches = co_await social->search(
        normalize_text(query.value.q.value_or(""), 128, true), *users);
    co_return no_store(api_ok(*request, std::move(matches)));
}

Task<APP_NAMESPACE::Result<PostView>>
view_post(std::shared_ptr<const UserService> users,
          std::shared_ptr<const SocialService> social, HttpRequestPtr request,
          std::string id) {
    const auto viewer = co_await users->find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    auto post = co_await social->view(*viewer, positive_integer(id));
    if (!post)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, std::move(*post)));
}

Task<APP_NAMESPACE::Result<PagedResult<PostView>>>
list_user_posts(std::shared_ptr<const UserService> users,
                std::shared_ptr<const SocialService> social,
                HttpRequestPtr request, std::string id) {
    const auto viewer = co_await users->find_id(get_current_username(*request));
    if (!viewer)
        co_return unauthorized(*request);
    const auto page = read_page(*request);
    auto profile = co_await social->user_posts(*viewer, positive_integer(id),
                                               page, *users);
    if (!profile)
        co_return api_error(*request, k404NotFound, "NOT_FOUND",
                            "That person could not be found.");
    co_return no_store_on_success(api_ok(*request, std::move(*profile)));
}

Task<APP_NAMESPACE::Result<PagedResult<PostView>>>
list_posts(std::shared_ptr<const UserService> users,
           std::shared_ptr<const SocialService> social,
           HttpRequestPtr request) {
    const auto user = co_await users->find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    auto posts = co_await social->feed(*user, read_page(*request));
    co_return no_store_on_success(api_ok(*request, std::move(posts)));
}

Task<APP_NAMESPACE::Result<PostView, 201>>
create_post(std::shared_ptr<const UserService> users,
            std::shared_ptr<const SocialService> social, HttpRequestPtr request,
            Body<SocialTextBody, 8192, "Send a JSON text field."> body) {
    const auto username = get_current_username(*request);
    const auto user = co_await users->find_id(username);
    if (!user)
        co_return unauthorized(*request);
    auto post = co_await social->post(*user, username,
                                      normalize_text(body.value.text, 280));
    co_return no_store(api_ok(*request, std::move(post), k201Created));
}

Task<APP_NAMESPACE::Result<PagedResult<CommentView>>>
list_comments(std::shared_ptr<const UserService> users,
              std::shared_ptr<const SocialService> social,
              HttpRequestPtr request, Query<CursorQuery> query,
              std::string id) {
    const auto user = co_await users->find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    const auto post = positive_integer(id);
    const auto& parameters = request->getParameters();
    std::optional<PagedResult<CommentView>> comments;
    if (parameters.contains("before_id") ||
        parameters.contains("before_time")) {
        const auto& time = query.value.before_time.value_or("");
        const auto& before_id = query.value.before_id.value_or("");
        if (time.empty() || before_id.empty() || parameters.contains("page")) {
            throw RequestValidationError(
                "Send before_time and before_id together without page.");
        }
        comments = co_await social->older_comments(
            post, CommentCursor{time, positive_integer(before_id)}, *users);
    } else {
        comments = co_await social->thread(post, read_page(*request), *users);
    }
    if (!comments)
        co_return missing_post(*request);
    co_return no_store_on_success(api_ok(*request, std::move(*comments)));
}

Task<APP_NAMESPACE::Result<CommentView, 201>>
create_comment(std::shared_ptr<const UserService> users,
               std::shared_ptr<const SocialService> social,
               HttpRequestPtr request,
               Body<SocialTextBody, 8192, "Send a JSON text field."> body,
               std::string id) {
    const auto username = get_current_username(*request);
    const auto user = co_await users->find_id(username);
    if (!user)
        co_return unauthorized(*request);
    const auto post = positive_integer(id);
    auto comment = co_await social->comment(
        post, *user, username, normalize_text(body.value.text, 500));
    if (!comment)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, std::move(*comment), k201Created));
}

Task<APP_NAMESPACE::Result<LikeView>>
set_like(std::shared_ptr<const UserService> users,
         std::shared_ptr<const SocialService> social, HttpRequestPtr request,
         std::string id, bool liked) {
    const auto user = co_await users->find_id(get_current_username(*request));
    if (!user)
        co_return unauthorized(*request);
    auto like = co_await social->like(positive_integer(id), *user, liked);
    if (!like)
        co_return missing_post(*request);
    co_return no_store(api_ok(*request, *like));
}

Task<APP_NAMESPACE::Result<LikeView>>
like_post(std::shared_ptr<const UserService> users,
          std::shared_ptr<const SocialService> social, HttpRequestPtr request,
          std::string id) {
    return set_like(std::move(users), std::move(social), std::move(request),
                    std::move(id), true);
}

Task<APP_NAMESPACE::Result<LikeView>>
unlike_post(std::shared_ptr<const UserService> users,
            std::shared_ptr<const SocialService> social, HttpRequestPtr request,
            std::string id) {
    return set_like(std::move(users), std::move(social), std::move(request),
                    std::move(id), false);
}

}

void register_social_routes(ServerRuntime& runtime,
                            std::shared_ptr<const UserService> users,
                            std::shared_ptr<const SocialService> social,
                            const Tokens& tokens,
                            const PublicUrlPrefix& asset_prefix) {
    runtime.routes()
        .with(users, std::cref(tokens), asset_prefix.value)
        .get<"/">(feed_page)
        .build();

    runtime.routes().get<"/social">(redirect_to_feed).build();

    runtime.routes()
        .with(asset_prefix.value)
        .get<"/social/login">(login_page)
        .build();

    runtime.routes<"/api">()
        .with(users, social)
        .get<"/search">(Auth(), search)
        .get<"/users/{1}/posts">(Auth(), list_user_posts)
        .document(ApiDoc("List user posts").error(404, "Resource not found"))
        .build();

    runtime.routes<"/api/posts">()
        .with(users, social)
        .get<"">(Auth(), list_posts)
        .post<"">(Auth(), create_post)
        .get<"/{1}">(Auth(), view_post)
        .document(ApiDoc("View post").error(404, "Resource not found"))
        .get<"/{1}/comments">(Auth(), list_comments)
        .document(ApiDoc("List comments")
                      .description("Send before_time and before_id together "
                                   "without page for older comments.")
                      .error(404, "Resource not found"))
        .post<"/{1}/comments">(Auth(), create_comment)
        .document(ApiDoc("Add comment").error(404, "Resource not found"))
        .put<"/{1}/like">(Auth(), like_post)
        .document(ApiDoc("Like post").error(404, "Resource not found"))
        .del<"/{1}/like">(Auth(), unlike_post)
        .document(ApiDoc("Unlike post").error(404, "Resource not found"))
        .build();
}

}
