#pragma once

#include "app/dao/records/social_records.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace APP_NAMESPACE {

class UserDao;

class SocialPostDao final : public BaseDao<SocialPost, SocialPostDao> {
  public:
    drogon::Task<PagedResult<PostView>>
    feed(std::int64_t user, PageQuery page,
         std::optional<std::int64_t> author = {}) const&;
    drogon::Task<PagedResult<PostView>>
    feed(std::int64_t user, PageQuery page,
         std::optional<std::int64_t> author = {}) const&& = delete;
    drogon::Task<std::optional<PostView>> view(std::int64_t user,
                                               std::int64_t post) const&;
    drogon::Task<std::optional<PostView>>
    view(std::int64_t user, std::int64_t post) const&& = delete;
    drogon::Task<std::vector<PostMatch>> search(std::string query,
                                                const UserDao& users) const&;
    drogon::Task<std::vector<PostMatch>>
    search(std::string query, const UserDao& users) const&& = delete;

  private:
    drogon::Task<std::vector<PostView>>
    read_views(std::int64_t user, std::int64_t limit, std::int64_t offset,
               std::string filter, std::int64_t key) const;
    using BaseDao::BaseDao;
};

class SocialCommentDao final : public BaseDao<SocialComment, SocialCommentDao> {
  public:
    drogon::Task<PagedResult<CommentView>>
    thread(std::int64_t post, PageQuery page, const UserDao& users) const&;
    drogon::Task<PagedResult<CommentView>>
    thread(std::int64_t post, PageQuery page,
           const UserDao& users) const&& = delete;
    drogon::Task<PagedResult<CommentView>>
    older(std::int64_t post, DaoDateTime before_time, std::int64_t before_id,
          PageQuery page, const UserDao& users) const&;
    drogon::Task<PagedResult<CommentView>>
    older(std::int64_t post, DaoDateTime before_time, std::int64_t before_id,
          PageQuery page, const UserDao& users) const&& = delete;

  private:
    using BaseDao::BaseDao;
};

class SocialLikeDao final : public BaseDao<SocialLike, SocialLikeDao> {
  public:
    drogon::Task<LikeView> set(std::int64_t post, std::int64_t user,
                               bool liked) const&;
    drogon::Task<LikeView> set(std::int64_t post, std::int64_t user,
                               bool liked) const&& = delete;

  private:
    using BaseDao::BaseDao;
};

}
