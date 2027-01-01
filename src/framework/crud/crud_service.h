#pragma once

#include "framework/db/database_backend.h"
#include "crud_fields.h"

#include <stdexcept>
#include "framework/http/request_validation.h"

namespace APP_NAMESPACE {

using CrudValidationError = RequestValidationError;

template <typename Dao, typename... Options> class CrudService {
    using PolicySelection = detail::CrudPolicyFor<Dao, Options...>;

  public:
    using Policy = typename PolicySelection::Type;
    using Record = typename Dao::RecordType;
    using Id = typename Record::Id;
    using Response = typename Policy::Response;
    using Create = typename Policy::Create;
    using Patch = typename Policy::Patch;
    using Filters = typename Dao::EqualityFilters;

    explicit CrudService(Dao dao) : dao_(std::move(dao)) {}
    virtual ~CrudService() = default;

    virtual drogon::Task<PagedResult<Response>> list(PageQuery page,
                                                     Filters filters) const {
        auto query = dao_.find().page(page).matching(std::move(filters));
        auto rows = co_await [&] {
            if constexpr (PolicySelection::reflected)
                return std::move(query).select_all().collect();
            else
                return std::move(query).collect();
        }();
        co_return std::move(rows).map(
            [](const Record& row) { return Policy::to_response(row); });
    }

    virtual drogon::Task<std::optional<Response>> get(Id id) const {
        const auto row = co_await dao_.find_by_id(std::move(id)).collect();
        if (!row)
            co_return std::nullopt;
        co_return Policy::to_response(*row);
    }

    virtual drogon::Task<Response> create(Create input) const {
        this->validate_create(input);
        std::optional<Response> result;
        co_await dao_.transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](decltype(this) self,
                   std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(input) input_arg,
                   std::reference_wrapper<std::optional<Response>>
                       result_arg) static -> drogon::Task<> {
                const auto id = co_await self->dao_.create(
                    tx_arg.get(), Policy::make_record(std::move(input_arg)));
                const auto row =
                    co_await self->dao_.find_by_id(tx_arg.get(), id).collect();
                if (!row)
                    throw std::logic_error("Created row could not be read");
                result_arg.get().emplace(Policy::to_response(*row));
            };
            return execute(this, std::ref(tx), std::move(input),
                           std::ref(result));
        });
        co_return std::move(result).value();
    }

    virtual drogon::Task<std::optional<Response>> patch(Id id,
                                                        Patch input) const {
        this->validate_patch(input);
        std::optional<Response> result;
        co_await dao_.transaction([&](DaoTransaction& tx) {
            const auto execute =
                [](decltype(this) self,
                   std::reference_wrapper<const DaoTransaction> tx_arg,
                   decltype(id) id_arg, decltype(input) input_arg,
                   std::reference_wrapper<std::optional<Response>>
                       result_arg) static -> drogon::Task<> {
                auto row = co_await self->dao_.find_by_id(tx_arg.get(), id_arg)
                               .collect();
                if (!row)
                    co_return;
                Policy::apply_patch(*row, std::move(input_arg));
                if (!co_await self->dao_.update(tx_arg.get(), std::move(*row)))
                    throw std::logic_error("Patch target disappeared");
                const auto updated =
                    co_await self->dao_.find_by_id(tx_arg.get(), id_arg)
                        .collect();
                if (!updated)
                    throw std::logic_error("Updated row could not be read");
                result_arg.get().emplace(Policy::to_response(*updated));
            };
            return execute(this, std::ref(tx), id, std::move(input),
                           std::ref(result));
        });
        co_return result;
    }

    virtual drogon::Task<bool> remove(Id id) const {
        return dao_.delete_by_id(std::move(id));
    }

  protected:
    virtual void validate_create(Create&) const {}
    virtual void validate_patch(Patch&) const {}

    const Dao& dao() const { return dao_; }

  private:
    Dao dao_;
};

}
