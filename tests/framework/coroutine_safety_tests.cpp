#include "framework/support/workers.h"
#include "support/event_loop.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>

#include <atomic>
#include <future>
#include <memory>
#include <stdexcept>
#include <string>

namespace {
using namespace APP_NAMESPACE;
using test_support::run_on_event_loop;

auto read_after_suspend(std::string value) -> drogon::Task<std::string> {
    Workers workers(1, 1);
    co_await workers.run_blocking([] {});
    co_return value;
}

auto make_pending_read() -> drogon::Task<std::string> {
    const auto callback = [value = std::string(256, 'a')] {
        return read_after_suspend(value);
    };
    return callback();
}

auto fail_after_suspend(std::unique_ptr<std::string> message)
    -> drogon::Task<> {
    const auto text = co_await read_after_suspend(*message);
    throw std::runtime_error(text);
}

TEST_CASE("A lazy task owns its input after the callback is destroyed",
          "[coroutine]") {
    auto pending = make_pending_read();
    CHECK(run_on_event_loop(std::move(pending)) == std::string(256, 'a'));
}

TEST_CASE("Nested suspension preserves a temporary and propagates errors",
          "[coroutine]") {
    CHECK_THROWS_WITH(run_on_event_loop(fail_after_suspend(
                          std::make_unique<std::string>("nested failure"))),
                      "nested failure");
}

TEST_CASE("Shutdown drains accepted work and rejects later submissions",
          "[coroutine][workers]") {
    Workers workers(1, 2);
    std::atomic<int> completed{};
    const auto run = [](std::reference_wrapper<Workers> pool,
                        std::reference_wrapper<std::atomic<int>> counter) static
        -> drogon::Task<> {
        co_await pool.get().run_blocking([counter] { ++counter.get(); });
    };
    run_on_event_loop(run(std::ref(workers), std::ref(completed)));
    workers.stop();
    CHECK_THROWS_AS(
        run_on_event_loop(run(std::ref(workers), std::ref(completed))),
        WorkersBusy);
    CHECK(completed.load() == 1);
}

auto submit_pending(std::reference_wrapper<Workers> pool,
                    std::shared_future<void> gate,
                    std::reference_wrapper<std::atomic<int>> completed,
                    std::reference_wrapper<std::atomic<int>> resumed)
    -> drogon::Task<> {
    auto job = [gate, completed] {
        gate.wait();
        ++completed.get();
    };
    co_await pool.get().run_blocking(std::move(job));
    ++resumed.get();
}

TEST_CASE("Queued work survives frame destruction without resuming the "
          "discarded task",
          "[coroutine][workers]") {
    std::atomic<int> completed{}, resumed{};
    std::promise<void> release, discarded, drained;
    const auto gate = release.get_future().share();
    trantor::EventLoopThread thread;
    thread.run();
    Workers workers(1, 2);
    thread.getLoop()->queueInLoop([&] {
        // Start both tasks on the owning loop. The gate holds the first job
        // while the second is queued, then both suspended frames are destroyed.
        for (int i = 0; i < 2; ++i) {
            auto pending =
                submit_pending(std::ref(workers), gate, std::ref(completed),
                               std::ref(resumed));
            pending.coro_.resume();
        }
        discarded.set_value();
    });
    discarded.get_future().get();
    release.set_value();
    workers.stop();
    thread.getLoop()->queueInLoop([&] { drained.set_value(); });
    drained.get_future().get();
    CHECK(completed.load() == 2);
    CHECK(resumed.load() == 0);
}
}
