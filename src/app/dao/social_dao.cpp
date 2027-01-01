#include "social_dao.h"
#include "user_dao.h"

namespace APP_NAMESPACE {

drogon::Task<PagedResult<PostView>>
SocialPostDao::feed(std::int64_t user, PageQuery page,
                    std::optional<std::int64_t> author) const& {
    auto rows = co_await this->read_views(
        user, page.fetch_limit(), page.offset(),
        author ? " AND p.author_id = " + this->parameter(4) : "",
        author.value_or(0));
    co_return page.finish(std::move(rows));
}

drogon::Task<std::optional<PostView>>
SocialPostDao::view(std::int64_t user, std::int64_t post) const& {
    auto rows = co_await read_views(user, 1, 0,
                                    " AND p.id = " + this->parameter(4), post);
    if (rows.empty())
        co_return std::nullopt;
    co_return std::move(rows.front());
}

drogon::Task<std::vector<PostView>>
SocialPostDao::read_views(std::int64_t user, std::int64_t limit,
                          std::int64_t offset, std::string filter,
                          std::int64_t key) const {
    const auto sql =
        "SELECT p.id, COALESCE(u.username, 'Deleted user'), p.text, "
        "p.created_at, "
        "(SELECT COUNT(*) FROM social_comments c WHERE c.post_id = p.id AND "
        "c.deleted_at IS NULL), "
        "(SELECT COUNT(*) FROM social_likes l WHERE l.post_id = p.id AND "
        "l.deleted_at IS NULL), "
        "EXISTS(SELECT 1 FROM social_likes l WHERE l.post_id = p.id AND "
        "l.user_id = " +
        this->parameter(1) +
        " AND l.deleted_at IS NULL), "
        "latest.id, COALESCE(reply_author.username, 'Deleted user'), "
        "latest.text, latest.created_at "
        "FROM social_posts p LEFT JOIN users u ON u.id = p.author_id AND "
        "u.deleted_at IS NULL "
        "LEFT JOIN social_comments latest ON latest.id = (SELECT c.id FROM "
        "social_comments c "
        "WHERE c.post_id = p.id AND c.deleted_at IS NULL ORDER BY c.created_at "
        "DESC, c.id DESC LIMIT 1) "
        "LEFT JOIN users reply_author ON reply_author.id = latest.author_id "
        "AND reply_author.deleted_at IS NULL "
        "WHERE p.deleted_at IS NULL" +
        filter + " ORDER BY p.created_at DESC, p.id DESC LIMIT " +
        this->parameter(2) + " OFFSET " + this->parameter(3);
    const auto rows =
        co_await (filter.empty() ? execute_sql(sql, user, limit, offset)
                                 : execute_sql(sql, user, limit, offset, key));
    std::vector<PostView> result;
    for (const auto& row : rows) {
        std::optional<CommentView> latest;
        if (!row[7].isNull()) {
            latest =
                CommentView{row[7].as<std::int64_t>(), row[8].as<std::string>(),
                            row[9].as<std::string>(),
                            detail::format_dao_date_time(
                                detail::read_scalar<DaoDateTime>(row[10]))};
        }
        result.push_back({row[0].as<std::int64_t>(), row[1].as<std::string>(),
                          row[2].as<std::string>(),
                          detail::format_dao_date_time(
                              detail::read_scalar<DaoDateTime>(row[3])),
                          row[4].as<std::int64_t>(), row[5].as<std::int64_t>(),
                          row[6].as<bool>(), std::move(latest)});
    }
    co_return result;
}

drogon::Task<std::vector<PostMatch>>
SocialPostDao::search(std::string query, const UserDao& users) const& {
    auto rows = co_await this->find()
                    .search_text<&SocialPost::text>(std::move(query))
                    .order_by<&SocialPost::created_at>(SortDirection::desc)
                    .order_by<&SocialPost::id>(SortDirection::desc)
                    .with_foreign<&SocialPost::author_id>(users)
                    .limit(5)
                    .collect();
    co_return std::move(rows)
        .map([](SocialPost&& row) {
            const auto& author = row.author_id.record();
            return PostMatch{row.id.value(),
                             author ? author->username.value : "Deleted user",
                             std::move(row.text)};
        })
        .items;
}

namespace {

CommentView to_comment_view(SocialComment&& row) {
    const auto& author = row.author_id.record();
    return {row.id.value(), author ? author->username.value : "Deleted user",
            std::move(row.text),
            detail::format_dao_date_time(row.created_at.value())};
}

}

drogon::Task<PagedResult<CommentView>>
SocialCommentDao::thread(std::int64_t post, PageQuery page,
                         const UserDao& users) const& {
    auto rows = co_await this->find()
                    .page(page)
                    .select<&SocialComment::created_at>()
                    .where<&SocialComment::post_id>(post)
                    .order_by<&SocialComment::created_at>()
                    .order_by<&SocialComment::id>()
                    .with_foreign<&SocialComment::author_id>(users)
                    .collect();
    co_return std::move(rows).map(to_comment_view);
}

drogon::Task<PagedResult<CommentView>>
SocialCommentDao::older(std::int64_t post, DaoDateTime before_time,
                        std::int64_t before_id, PageQuery page,
                        const UserDao& users) const& {
    auto rows =
        co_await this->find()
            .page(page)
            .select<&SocialComment::created_at>()
            .where<&SocialComment::post_id>(post)
            .where(where_tuple_less<&SocialComment::created_at,
                                    &SocialComment::id>(before_time, before_id))
            .order_by<&SocialComment::created_at>(SortDirection::desc)
            .order_by<&SocialComment::id>(SortDirection::desc)
            .with_foreign<&SocialComment::author_id>(users)
            .collect();
    co_return std::move(rows).map(to_comment_view);
}

drogon::Task<LikeView> SocialLikeDao::set(std::int64_t post, std::int64_t user,
                                          bool liked) const& {
    LikeView result{};
    co_await transaction([&](DaoTransaction& tx) {
        const auto execute =
            [](decltype(this) self,
               std::reference_wrapper<const DaoTransaction> tx_arg,
               std::int64_t post_arg, std::int64_t user_arg, bool liked_arg,
               decltype(std::ref(result)) result_arg) static -> drogon::Task<> {
            const auto existing = co_await self->find(tx_arg.get())
                                      .limit(1)
                                      .include_deleted()
                                      .select<&SocialLike::deleted_at>()
                                      .where<&SocialLike::post_id>(post_arg)
                                      .where<&SocialLike::user_id>(user_arg)
                                      .collect();
            if (liked_arg && existing.items.empty()) {
                co_await self->create(tx_arg.get(), {{post_arg, user_arg}});
            } else if (liked_arg && existing.items.front().deleted_at) {
                co_await self->restore_by_id(tx_arg.get(),
                                             existing.items.front().id.value());
            } else if (!liked_arg && !existing.items.empty()) {
                co_await self->delete_by_id(tx_arg.get(),
                                            existing.items.front().id.value());
            }
            const auto total = co_await self->count(tx_arg.get())
                                   .where<&SocialLike::post_id>(post_arg)
                                   .collect();
            result_arg.get() = {total, liked_arg};
        };
        return execute(this, std::ref(tx), post, user, liked, std::ref(result));
    });
    co_return result;
}

}
