#pragma once

#include "app_namespace.h"

#include <drogon/utils/coroutine.h>
#include <trantor/net/EventLoopThread.h>

namespace APP_NAMESPACE::test_support {

template <typename T> T run_on_event_loop(drogon::Task<T> task) {
    trantor::EventLoopThread thread;
    thread.run();
    const auto run = [&]() -> drogon::Task<T> {
        co_await drogon::switchThreadCoro(thread.getLoop());
        co_return co_await task;
    };
    return drogon::sync_wait(run());
}

}
