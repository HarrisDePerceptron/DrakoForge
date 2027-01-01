#pragma once

#include "app_namespace.h"

#include <trantor/net/EventLoop.h>

#include <condition_variable>
#include <coroutine>
#include <cstddef>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <queue>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace APP_NAMESPACE {

class WorkersBusy : public std::runtime_error {
  public:
    WorkersBusy() : std::runtime_error("worker queue is full or closed") {}
};

class Workers {
  public:
    static constexpr std::size_t default_thread_count = 4;
    static constexpr std::size_t default_queue_capacity = 32;

    Workers() : Workers(default_thread_count, default_queue_capacity) {}

    Workers(std::size_t thread_count, std::size_t queue_capacity)
        : queue_capacity_(queue_capacity) {
        if (thread_count == 0 || queue_capacity == 0)
            throw std::invalid_argument("worker limits must be positive");
        try {
            for (std::size_t index = 0; index < thread_count; ++index) {
                threads_.emplace_back([this] { this->run(); });
            }
        } catch (...) {
            this->stop();
            throw;
        }
    }

    ~Workers() { stop(); }

    template <class Work> auto submit(Work work) {
        return this->run_blocking(std::move(work));
    }

    template <class Work> auto run_blocking(Work work) {
        return Awaiter<Work>{*this, std::move(work)};
    }

    void stop() {
        {
            std::lock_guard lock(mutex_);
            closed_ = true;
        }
        ready_.notify_all();
        for (auto& thread : threads_)
            thread.join();
        threads_.clear();
    }

  private:
    template <class Work> struct Job {
        explicit Job(Work callable) : work(std::move(callable)) {}
        Work work;
        using Result = std::invoke_result_t<Work&>;
        std::optional<
            std::conditional_t<std::is_void_v<Result>, std::monostate, Result>>
            result;
        std::exception_ptr error;
    };

    template <class Work> struct Awaiter {
        Awaiter(Workers& pool, Work callable)
            : workers(pool),
              job(std::make_shared<Job<Work>>(std::move(callable))) {}
        Awaiter(const Awaiter&) = delete;
        Awaiter(Awaiter&&) noexcept = default;

        Workers& workers;
        std::shared_ptr<Job<Work>> job;
        using Result = typename Job<Work>::Result;

        static constexpr auto await_ready() noexcept -> bool { return false; }

        void await_suspend(std::coroutine_handle<> continuation) {
            auto* loop = trantor::EventLoop::getEventLoopOfCurrentThread();
            if (!loop)
                throw std::logic_error("worker await requires an event loop");
            // Work can finish after the awaiting frame has been discarded.
            // Only the event loop may destroy or resume a suspended frame.
            workers.enqueue([state = job, loop, continuation]() mutable {
                try {
                    if constexpr (std::is_void_v<Result>)
                        std::invoke(state->work);
                    else
                        state->result.emplace(std::invoke(state->work));
                } catch (...) {
                    state->error = std::current_exception();
                }
                const std::weak_ptr<Job<Work>> waiting = state;
                state.reset();
                loop->queueInLoop([waiting, continuation] {
                    if (const auto alive = waiting.lock())
                        continuation.resume();
                });
            });
        }

        auto await_resume() {
            if (job->error)
                std::rethrow_exception(job->error);
            if constexpr (!std::is_void_v<Result>)
                return std::move(*job->result);
        }
    };

    void enqueue(std::function<void()> job) {
        {
            std::lock_guard lock(mutex_);
            if (closed_ || pending_.size() >= queue_capacity_)
                throw WorkersBusy{};
            pending_.push(std::move(job));
        }
        ready_.notify_one();
    }

    void run() {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock lock(mutex_);
                ready_.wait(lock,
                            [this] { return closed_ || !pending_.empty(); });
                if (pending_.empty())
                    return;
                job = std::move(pending_.front());
                pending_.pop();
            }
            job();
        }
    }

    std::mutex mutex_;
    std::condition_variable ready_;
    std::queue<std::function<void()>> pending_;
    const std::size_t queue_capacity_;
    bool closed_ = false;
    std::vector<std::thread> threads_;
};

}
