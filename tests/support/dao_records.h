#pragma once

#include "app/dao/records/user_records.h"
#include "framework/db/base_dao.h"

#include <optional>
#include <string>
#include <string_view>

namespace APP_NAMESPACE {

struct IndexedFields {
    static constexpr std::string_view table_name = "indexed_records";

    Primary<int> id;
    Indexed<std::string> category;
    std::optional<std::string> note;
    Default<bool, false> active;
    Default<int, 5> priority;
    Default<double, 1.25> ratio;
    Default<DaoDateTime, SqlText{"2027-04-01T12:34:56.789Z"}> starts_at;
    std::optional<DaoDateTime> ends_at;
    Indexed<Default<std::string, SqlText{"O'Brien"}>> label;
};

using IndexedRecord = DaoRecord<IndexedFields>;

struct PostFields {
    static constexpr std::string_view table_name = "posts";

    std::string title;
    Indexed<RequiredForeign<UserRecord>> author_id;
    Foreign<IndexedRecord> reviewer_id;
};

using PostRecord = DaoRecord<PostFields>;

enum class PostStatus { draft, published };
enum class ChangedStatus { draft, archived };

template <typename Status> struct StatusFields {
    static constexpr std::string_view table_name = "status_records";

    std::string title;
    Default<Status, Status::draft> status;
    std::optional<Status> previous_status;
};

using IndexedDao = BaseDao<IndexedRecord>;
using UntimedUserDao =
    BaseDao<UserRecord, void, DaoOptions{.timestamps = false}>;
using PostDao = BaseDao<PostRecord>;

template <typename Status>
using StatusDao = BaseDao<DaoRecord<StatusFields<Status>>>;

}
