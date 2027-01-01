#pragma once

#include "schema_field.h"

#include <drogon/orm/DbClient.h>
#include <drogon/utils/coroutine.h>

#include <cstdint>
#include <exception>
#include <filesystem>
#include <functional>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace APP_NAMESPACE {

class DatabaseBackend;

class DaoTransaction {
  public:
    virtual ~DaoTransaction() = default;
    DaoTransaction(const DaoTransaction&) = delete;
    DaoTransaction& operator=(const DaoTransaction&) = delete;

    virtual const DatabaseBackend& backend() const = 0;
    virtual const drogon::orm::DbClientPtr& client() const = 0;

  protected:
    DaoTransaction() = default;
};

using TransactionCallback = std::function<drogon::Task<>(DaoTransaction&)>;

using BatchCallback = std::function<drogon::Task<>(const DaoTransaction&)>;

using CompositeUniqueness = std::vector<std::vector<std::string>>;

struct TableSchema {
    std::string name;
    std::vector<DatabaseColumn> columns;
    CompositeUniqueness composite;
};

namespace detail {
enum class SchemaMode { legacy, apply, validate, finish_sql };
}

struct RankedTextSearch {
    std::string predicate;
    std::string rank;
    std::string pattern;
};

class DatabaseBackend {
  public:
    virtual ~DatabaseBackend() = default;
    virtual const drogon::orm::DbClientPtr& client() const = 0;
    virtual std::string_view current_timestamp_sql() const = 0;
    virtual std::string parameter(std::size_t index) const = 0;
    virtual std::string contains_text(std::string_view column,
                                      std::size_t index) const = 0;
    virtual std::string case_folded_text(std::string_view column) const = 0;
    // The term and the returned pattern are bound at the respective indices.
    virtual RankedTextSearch
    ranked_text_search(std::string_view column, std::size_t term_index,
                       std::size_t pattern_index,
                       std::string_view term) const = 0;
    virtual std::string null_safe_equal(std::string_view column,
                                        std::size_t index) const = 0;
    virtual drogon::Task<> transaction(TransactionCallback work) = 0;
    virtual drogon::Task<> savepoint(const DaoTransaction& tx,
                                     BatchCallback work) = 0;
    virtual drogon::Task<> initialize_table(std::string table,
                                            std::vector<DatabaseColumn> columns,
                                            CompositeUniqueness composite) = 0;
    virtual drogon::Task<> migration_transaction(bool write, bool rebuild,
                                                 TransactionCallback work) = 0;
    virtual drogon::Task<> reconcile_table(const DaoTransaction& tx,
                                           const TableSchema& table,
                                           detail::SchemaMode mode) = 0;
    virtual drogon::Task<>
    refresh_migration_timestamps(const DaoTransaction& tx,
                                 std::string table) const = 0;
    virtual std::optional<std::reference_wrapper<drogon::Mutex>>
    query_gate() const {
        return std::nullopt;
    }
};

using DatabaseBackendPtr = std::shared_ptr<DatabaseBackend>;

drogon::Task<DatabaseBackendPtr>
open_sqlite_database(std::filesystem::path path);

drogon::Task<DatabaseBackendPtr>
open_postgres_database(std::string connection_info);

namespace detail {

std::string quote_identifier(std::string_view identifier);

inline RankedTextSearch make_ranked_text_search(const DatabaseBackend& backend,
                                                std::string_view column,
                                                std::size_t term_index,
                                                std::size_t pattern_index,
                                                std::string_view term) {
    const auto value = backend.case_folded_text(column);
    const auto query = backend.case_folded_text(backend.parameter(term_index));
    const auto pattern_marker =
        backend.case_folded_text(backend.parameter(pattern_index));
    std::string pattern = "%";
    for (const char character : term) {
        if (character == '!' || character == '%' || character == '_')
            pattern += '!';
        pattern += character;
    }
    pattern += '%';

    return {value + " LIKE " + pattern_marker + " ESCAPE '!'",
            "CASE WHEN " + value + " = " + query + " THEN 0 WHEN substr(" +
                value + ", 1, length(" + query + ")) = " + query +
                " THEN 1 ELSE 2 END",
            std::move(pattern)};
}

using QueryValue =
    std::variant<std::nullptr_t, std::int64_t, double, bool, std::string>;

template <typename Awaiter>
drogon::Task<drogon::orm::Result> await_query(Awaiter query) {
    auto* caller = trantor::EventLoop::getEventLoopOfCurrentThread();
    std::optional<drogon::orm::Result> result;
    std::exception_ptr error;
    try {
        result.emplace(co_await query);
    } catch (...) {
        error = std::current_exception();
    }
    if (caller && !caller->isInLoopThread())
        co_await drogon::switchThreadCoro(caller);
    if (error)
        std::rethrow_exception(error);
    co_return std::move(*result);
}

// Drogon reads one-byte SQLite parameters through plain char, which is
// unsigned on Linux ARM64. Widen before the driver sees the original bytes.
template <typename T> constexpr decltype(auto) sqlite_argument(const T& value) {
    using Scalar = typename Nullable<T>::Type;
    if constexpr (std::signed_integral<Scalar> && sizeof(Scalar) <= 2) {
        if constexpr (std::same_as<T, Scalar>)
            return static_cast<std::int64_t>(value);
        else
            return std::optional<std::int64_t>(value);
    } else {
        return (value);
    }
}

// Text-format numeric parameters let PostgreSQL infer the target width
// from the expression, instead of requiring the binder's binary width.
template <typename T>
void bind_argument(drogon::orm::internal::SqlBinder& binder,
                   drogon::orm::ClientType client_type, const T& value) {
    using Scalar = typename Nullable<T>::Type;
    if constexpr (std::integral<Scalar> || std::floating_point<Scalar>) {
        if (client_type == drogon::orm::ClientType::PostgreSQL) {
            const auto bind_scalar = [&](Scalar scalar) {
                if constexpr (std::same_as<Scalar, bool>)
                    binder << std::string(scalar ? "true" : "false");
                else
                    binder << std::format("{}", scalar);
            };
            if constexpr (std::same_as<T, Scalar>) {
                bind_scalar(value);
            } else if (value) {
                bind_scalar(*value);
            } else {
                binder << nullptr;
            }
            return;
        }
    }
    if (client_type == drogon::orm::ClientType::Sqlite3)
        binder << sqlite_argument(value);
    else
        binder << value;
}

template <typename... Args>
drogon::Task<drogon::orm::Result> execute_on(drogon::orm::DbClientPtr client,
                                             // cppcheck-suppress passedByValue
                                             std::string sql, Args... args) {
    auto binder = *client << sql;
    (bind_argument(binder, client->type(), args), ...);
    co_return co_await await_query(
        drogon::orm::internal::SqlAwaiter(std::move(binder)));
}

inline drogon::Task<drogon::orm::Result>
// cppcheck-suppress-begin passedByValue
execute_bound_on(drogon::orm::DbClientPtr client, std::string sql,
                 std::vector<QueryValue> values) {
    // cppcheck-suppress-end passedByValue
    auto binder = *client << sql;
    for (const auto& value : values) {
        std::visit(
            [&](const auto& argument) {
                bind_argument(binder, client->type(), argument);
            },
            value);
    }
    co_return co_await await_query(
        drogon::orm::internal::SqlAwaiter(std::move(binder)));
}

}

}
