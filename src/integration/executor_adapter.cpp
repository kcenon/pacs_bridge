/**
 * @file executor_adapter.cpp
 * @brief Implementation of IExecutor adapter for pacs_bridge
 *
 * @see include/pacs/bridge/integration/executor_adapter.h
 * @see https://github.com/kcenon/pacs_bridge/issues/198
 */

#include "pacs/bridge/integration/executor_adapter.h"

#include <kcenon/thread/core/job.h>
#include <kcenon/thread/core/thread_pool.h>
#include <kcenon/thread/core/thread_worker.h>
#include <kcenon/thread/interfaces/thread_context.h>

#include <algorithm>
#include <exception>
#include <type_traits>

namespace pacs::bridge::integration {

namespace {

template <typename Fn>
class inline_callable_job final : public kcenon::thread::job {
public:
    explicit inline_callable_job(Fn fn, const std::string& name = "job")
        : kcenon::thread::job(name), fn_(std::move(fn)) {}

    [[nodiscard]] auto do_work() -> kcenon::common::VoidResult override {
        return fn_();
    }

private:
    Fn fn_;
};

template <typename Fn>
[[nodiscard]] auto make_adapter_job(Fn&& fn, const std::string& name)
    -> std::unique_ptr<kcenon::thread::job> {
    return std::make_unique<inline_callable_job<std::decay_t<Fn>>>(
        std::forward<Fn>(fn), name);
}

}  // namespace

// =============================================================================
// thread_pool_executor_adapter Implementation
// =============================================================================

thread_pool_executor_adapter::thread_pool_executor_adapter(
    std::shared_ptr<kcenon::thread::thread_pool> pool)
    : pool_(std::move(pool))
    , worker_count_(pool_ ? (pool_->get_active_worker_count() +
                             pool_->get_idle_worker_count())
                          : 0) {
    start_delay_thread();
}

thread_pool_executor_adapter::thread_pool_executor_adapter(std::size_t worker_count)
    : worker_count_(worker_count > 0 ? worker_count : 1) {
    kcenon::thread::thread_context context;
    pool_ = std::make_shared<kcenon::thread::thread_pool>("executor_pool", context);

    std::vector<std::unique_ptr<kcenon::thread::thread_worker>> workers;
    workers.reserve(worker_count_);
    for (std::size_t i = 0; i < worker_count_; ++i) {
        workers.push_back(
            std::make_unique<kcenon::thread::thread_worker>(false, context));
    }

    auto enqueue_res = pool_->enqueue_batch(std::move(workers));
    if (enqueue_res.is_err()) {
        throw std::runtime_error("Failed to enqueue workers to thread pool");
    }

    auto start_res = pool_->start();
    if (start_res.is_err()) {
        throw std::runtime_error("Failed to start thread pool");
    }

    start_delay_thread();
}

thread_pool_executor_adapter::~thread_pool_executor_adapter() {
    shutdown(true);
}

void thread_pool_executor_adapter::start_delay_thread() {
    delay_thread_ = std::thread([this] { delay_thread_loop(); });
}

void thread_pool_executor_adapter::delay_thread_loop() {
    while (!shutdown_requested_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(delay_mutex_);

        if (delayed_tasks_.empty()) {
            delay_cv_.wait(lock, [this] {
                return shutdown_requested_.load(std::memory_order_acquire) ||
                       !delayed_tasks_.empty();
            });
        }

        if (shutdown_requested_.load(std::memory_order_acquire)) {
            break;
        }

        while (!delayed_tasks_.empty()) {
            auto& top = delayed_tasks_.top();
            auto now = std::chrono::steady_clock::now();

            if (top.execute_at <= now) {
                auto task = std::move(const_cast<delayed_task&>(top).task);
                delayed_tasks_.pop();
                lock.unlock();

                if (task) {
                    task();
                }

                lock.lock();
            } else {
                delay_cv_.wait_until(lock, top.execute_at, [this] {
                    return shutdown_requested_.load(std::memory_order_acquire);
                });

                if (shutdown_requested_.load(std::memory_order_acquire)) {
                    break;
                }
            }
        }
    }
}

kcenon::common::Result<std::future<void>> thread_pool_executor_adapter::execute(
    std::unique_ptr<kcenon::common::interfaces::IJob>&& job) {
    if (!running_.load(std::memory_order_acquire)) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-1, "Executor is not running", "executor"});
    }

    if (!job) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-2, "Job is null", "executor"});
    }

    auto promise = std::make_shared<std::promise<void>>();
    auto future = promise->get_future();
    auto shared_job = std::shared_ptr<kcenon::common::interfaces::IJob>(std::move(job));

    pending_count_.fetch_add(1, std::memory_order_release);

    auto job_obj = make_adapter_job(
        [this, shared_job, promise]() -> kcenon::common::VoidResult {
            try {
                auto result = shared_job->execute();
                if (result.is_ok()) {
                    promise->set_value();
                } else {
                    promise->set_exception(std::make_exception_ptr(
                        std::runtime_error(result.error().message)));
                }
            } catch (...) {
                promise->set_exception(std::current_exception());
            }
            pending_count_.fetch_sub(1, std::memory_order_release);
            return kcenon::common::ok();
        },
        "executor_task");

    auto enqueue_res = pool_->enqueue(std::move(job_obj));
    if (enqueue_res.is_err()) {
        pending_count_.fetch_sub(1, std::memory_order_release);
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-3, "Failed to enqueue job", "executor"});
    }

    return kcenon::common::Result<std::future<void>>(std::move(future));
}

kcenon::common::Result<std::future<void>> thread_pool_executor_adapter::execute_delayed(
    std::unique_ptr<kcenon::common::interfaces::IJob>&& job,
    std::chrono::milliseconds delay) {
    if (!running_.load(std::memory_order_acquire)) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-1, "Executor is not running", "executor"});
    }

    if (!job) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-2, "Job is null", "executor"});
    }

    auto promise = std::make_shared<std::promise<void>>();
    auto future = promise->get_future();
    auto shared_job = std::shared_ptr<kcenon::common::interfaces::IJob>(std::move(job));

    pending_count_.fetch_add(1, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(delay_mutex_);
        delayed_tasks_.push(delayed_task{
            std::chrono::steady_clock::now() + delay,
            [this, shared_job, promise]() {
                auto job_obj = make_adapter_job(
                    [this, shared_job, promise]() -> kcenon::common::VoidResult {
                        try {
                            auto result = shared_job->execute();
                            if (result.is_ok()) {
                                promise->set_value();
                            } else {
                                promise->set_exception(std::make_exception_ptr(
                                    std::runtime_error(result.error().message)));
                            }
                        } catch (...) {
                            promise->set_exception(std::current_exception());
                        }
                        pending_count_.fetch_sub(1, std::memory_order_release);
                        return kcenon::common::ok();
                    },
                    "delayed_executor_task");
                if (pool_) {
                    auto enqueue_res = pool_->enqueue(std::move(job_obj));
                    if (enqueue_res.is_err()) {
                        pending_count_.fetch_sub(1, std::memory_order_release);
                    }
                } else {
                    pending_count_.fetch_sub(1, std::memory_order_release);
                }
            }});
    }
    delay_cv_.notify_one();

    return kcenon::common::Result<std::future<void>>(std::move(future));
}

std::size_t thread_pool_executor_adapter::worker_count() const {
    return worker_count_;
}

bool thread_pool_executor_adapter::is_running() const {
    return running_.load(std::memory_order_acquire);
}

std::size_t thread_pool_executor_adapter::pending_tasks() const {
    return pending_count_.load(std::memory_order_acquire);
}

void thread_pool_executor_adapter::shutdown(bool wait_for_completion) {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;  // Already shutdown
    }

    shutdown_requested_.store(true, std::memory_order_release);
    delay_cv_.notify_all();

    if (delay_thread_.joinable()) {
        delay_thread_.join();
    }

    if (pool_) {
        (void)pool_->stop(!wait_for_completion);
    }
}

std::shared_ptr<kcenon::thread::thread_pool>
thread_pool_executor_adapter::get_underlying_pool() const {
    return pool_;
}

// =============================================================================
// simple_executor Implementation
// =============================================================================

simple_executor::simple_executor(std::size_t worker_count)
    : worker_count_(worker_count > 0 ? worker_count : 1) {
    for (std::size_t i = 0; i < worker_count_; ++i) {
        workers_.emplace_back([this] { worker_loop(); });
    }
    delay_thread_ = std::thread([this] { delay_thread_loop(); });
}

simple_executor::~simple_executor() {
    shutdown(true);
}

void simple_executor::worker_loop() {
    while (true) {
        std::function<void()> task;

        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            queue_cv_.wait(lock, [this] {
                return !running_.load(std::memory_order_acquire) || !task_queue_.empty();
            });

            if (!running_.load(std::memory_order_acquire) && task_queue_.empty()) {
                return;
            }

            if (!task_queue_.empty()) {
                task = std::move(task_queue_.front());
                task_queue_.pop();
            }
        }

        if (task) {
            task();
        }
    }
}

void simple_executor::delay_thread_loop() {
    while (running_.load(std::memory_order_acquire)) {
        std::unique_lock<std::mutex> lock(delay_mutex_);

        if (delayed_tasks_.empty()) {
            delay_cv_.wait(lock, [this] {
                return !running_.load(std::memory_order_acquire) ||
                       !delayed_tasks_.empty();
            });
        }

        if (!running_.load(std::memory_order_acquire)) {
            break;
        }

        while (!delayed_tasks_.empty()) {
            auto& top = delayed_tasks_.top();
            auto now = std::chrono::steady_clock::now();

            if (top.execute_at <= now) {
                auto task = std::move(const_cast<delayed_task&>(top).task);
                delayed_tasks_.pop();
                lock.unlock();

                if (task) {
                    std::lock_guard<std::mutex> queue_lock(queue_mutex_);
                    task_queue_.push(std::move(task));
                    queue_cv_.notify_one();
                }

                lock.lock();
            } else {
                delay_cv_.wait_until(lock, top.execute_at, [this] {
                    return !running_.load(std::memory_order_acquire);
                });

                if (!running_.load(std::memory_order_acquire)) {
                    break;
                }
            }
        }
    }
}

kcenon::common::Result<std::future<void>> simple_executor::execute(
    std::unique_ptr<kcenon::common::interfaces::IJob>&& job) {
    if (!running_.load(std::memory_order_acquire)) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-1, "Executor is not running", "executor"});
    }

    if (!job) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-2, "Job is null", "executor"});
    }

    auto promise = std::make_shared<std::promise<void>>();
    auto future = promise->get_future();
    auto shared_job = std::shared_ptr<kcenon::common::interfaces::IJob>(std::move(job));

    pending_count_.fetch_add(1, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        task_queue_.push([this, shared_job, promise]() {
            try {
                auto result = shared_job->execute();
                if (result.is_ok()) {
                    promise->set_value();
                } else {
                    promise->set_exception(std::make_exception_ptr(
                        std::runtime_error(result.error().message)));
                }
            } catch (...) {
                promise->set_exception(std::current_exception());
            }
            pending_count_.fetch_sub(1, std::memory_order_release);
        });
    }
    queue_cv_.notify_one();

    return kcenon::common::Result<std::future<void>>(std::move(future));
}

kcenon::common::Result<std::future<void>> simple_executor::execute_delayed(
    std::unique_ptr<kcenon::common::interfaces::IJob>&& job,
    std::chrono::milliseconds delay) {
    if (!running_.load(std::memory_order_acquire)) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-1, "Executor is not running", "executor"});
    }

    if (!job) {
        return kcenon::common::Result<std::future<void>>(
            kcenon::common::error_info{-2, "Job is null", "executor"});
    }

    auto promise = std::make_shared<std::promise<void>>();
    auto future = promise->get_future();
    auto shared_job = std::shared_ptr<kcenon::common::interfaces::IJob>(std::move(job));

    pending_count_.fetch_add(1, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(delay_mutex_);
        delayed_tasks_.push(delayed_task{
            std::chrono::steady_clock::now() + delay,
            [this, shared_job, promise]() {
                try {
                    auto result = shared_job->execute();
                    if (result.is_ok()) {
                        promise->set_value();
                    } else {
                        promise->set_exception(std::make_exception_ptr(
                            std::runtime_error(result.error().message)));
                    }
                } catch (...) {
                    promise->set_exception(std::current_exception());
                }
                pending_count_.fetch_sub(1, std::memory_order_release);
            }});
    }
    delay_cv_.notify_one();

    return kcenon::common::Result<std::future<void>>(std::move(future));
}

std::size_t simple_executor::worker_count() const {
    return worker_count_;
}

bool simple_executor::is_running() const {
    return running_.load(std::memory_order_acquire);
}

std::size_t simple_executor::pending_tasks() const {
    return pending_count_.load(std::memory_order_acquire);
}

void simple_executor::shutdown(bool wait_for_completion) {
    // Use exchange to ensure only one thread performs shutdown
    bool expected = true;
    if (!running_.compare_exchange_strong(expected, false, std::memory_order_acq_rel)) {
        return;  // Already shutdown or in progress
    }

    queue_cv_.notify_all();
    delay_cv_.notify_all();

    if (delay_thread_.joinable()) {
        delay_thread_.join();
    }

    for (auto& worker : workers_) {
        if (worker.joinable()) {
            worker.join();
        }
    }
    workers_.clear();

    // Clear remaining tasks if not waiting for completion
    if (!wait_for_completion) {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        while (!task_queue_.empty()) {
            task_queue_.pop();
        }
    }
}

// =============================================================================
// Factory Functions
// =============================================================================

std::shared_ptr<kcenon::common::interfaces::IExecutor>
make_executor(std::size_t worker_count) {
    // Prefer thread_system integration when available
    try {
        return std::make_shared<thread_pool_executor_adapter>(worker_count);
    } catch (const std::exception& e) {
        // Fallback to simple_executor if thread_pool initialization fails
        // This can happen if thread_system is not properly initialized or
        // if system resources are exhausted
        return std::make_shared<simple_executor>(worker_count);
    }
}

std::shared_ptr<kcenon::common::interfaces::IExecutor>
make_executor(std::shared_ptr<kcenon::thread::thread_pool> pool) {
    return std::make_shared<thread_pool_executor_adapter>(std::move(pool));
}

}  // namespace pacs::bridge::integration
