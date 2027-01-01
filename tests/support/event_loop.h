#pragma once

#include "app_namespace.h"

#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThread.h>

#include <functional>
#include <stdexcept>
#include <utility>

namespace APP_NAMESPACE::test_support {

template <typename T>
auto await_on_loop(std::reference_wrapper<trantor::EventLoop> loop,
                   drogon::Task<T> task) -> drogon::Task<T> {
    co_await drogon::switchThreadCoro(&loop.get());
    co_return co_await task;
}

template <typename T> auto run_on_event_loop(drogon::Task<T> task) -> T {
    trantor::EventLoopThread thread;
    thread.run();
    auto* loop = thread.getLoop();
    if (!loop)
        throw std::runtime_error("Test event loop did not start");
    return drogon::sync_wait(await_on_loop(std::ref(*loop), std::move(task)));
}

}
