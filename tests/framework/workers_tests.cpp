#include "framework/support/workers.h"
#include "support/event_loop.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <chrono>
#include <future>
#include <memory>
#include <stdexcept>
#include <thread>

namespace {
using namespace APP_NAMESPACE;
using test_support::run_on_event_loop;
using namespace std::chrono_literals;

TEST_CASE("Blocking work runs off-loop and resumes on its calling thread",
          "[workers]") {
    Workers workers;
    std::thread::id caller, worker, resumed;
    const auto run =
        [](std::reference_wrapper<Workers> workers_arg,
           std::reference_wrapper<std::thread::id> worker_arg,
           std::reference_wrapper<std::thread::id> caller_arg,
           std::reference_wrapper<std::thread::id> resumed_arg) static
        -> drogon::Task<> {
        caller_arg.get() = std::this_thread::get_id();
        co_await workers_arg.get().run_blocking(
            [worker_arg] { worker_arg.get() = std::this_thread::get_id(); });
        resumed_arg.get() = std::this_thread::get_id();
    };
    run_on_event_loop(run(std::ref(workers), std::ref(worker), std::ref(caller),
                          std::ref(resumed)));
    CHECK(worker != std::thread::id{});
    CHECK(worker != caller);
    CHECK(resumed == caller);
}

TEST_CASE("Blocking work accepts a move-only callable and result",
          "[workers]") {
    Workers workers;
    const auto run = [](std::reference_wrapper<Workers> workers_arg) static
        -> drogon::Task<int> {
        auto result = co_await workers_arg.get().run_blocking(
            [value = std::make_unique<int>(42)]() mutable {
                return std::move(value);
            });
        co_return *result;
    };
    CHECK(run_on_event_loop(run(std::ref(workers))) == 42);
}

TEST_CASE("A blocking job exception reaches the awaiting coroutine",
          "[workers]") {
    Workers workers;
    const auto run = [](std::reference_wrapper<Workers> workers_arg) static
        -> drogon::Task<> {
        co_await workers_arg.get().run_blocking(
            [] { throw std::runtime_error("job failed"); });
    };
    CHECK_THROWS_WITH(run_on_event_loop(run(std::ref(workers))), "job failed");
}

TEST_CASE("Workers enforce configured running and waiting limits",
          "[workers]") {
    Workers workers(2, 1);
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> first_started, second_started;
    std::promise<int> first, second, queued, overflow;
    trantor::EventLoopThread thread;
    thread.run();

    const auto submit = [&](std::promise<int>& done, auto work) {
        thread.getLoop()->queueInLoop([&workers, &done,
                                       work = std::move(work)]() mutable {
            drogon::async_run([&workers, &done,
                               work = std::move(work)]() mutable {
                const auto execute =
                    [](std::reference_wrapper<Workers> workers_arg,
                       decltype(std::ref(done)) done_arg,
                       decltype(work) work_arg) static -> drogon::Task<> {
                    try {
                        done_arg.get().set_value(
                            co_await workers_arg.get().run_blocking(
                                std::move(work_arg)));
                    } catch (...) {
                        done_arg.get().set_exception(std::current_exception());
                    }
                };
                return execute(std::ref(workers), std::ref(done),
                               std::move(work));
            });
        });
    };

    submit(first, [&] {
        first_started.set_value();
        gate.wait();
        return 1;
    });
    const auto first_ready = first_started.get_future().wait_for(2s);
    submit(second, [&] {
        second_started.set_value();
        gate.wait();
        return 2;
    });
    const auto second_ready = second_started.get_future().wait_for(2s);

    submit(queued, [] { return 3; });
    submit(overflow, [] { return 4; });
    auto rejected = overflow.get_future();
    const auto overflow_ready = rejected.wait_for(2s);
    auto waiting = queued.get_future();
    const auto queued_before_release = waiting.wait_for(0s);
    release.set_value();

    CHECK(first_ready == std::future_status::ready);
    CHECK(second_ready == std::future_status::ready);
    CHECK(overflow_ready == std::future_status::ready);
    CHECK(queued_before_release == std::future_status::timeout);
    CHECK_THROWS_AS(rejected.get(), WorkersBusy);
    CHECK(first.get_future().get() == 1);
    CHECK(second.get_future().get() == 2);
    CHECK(waiting.get() == 3);
}

}
