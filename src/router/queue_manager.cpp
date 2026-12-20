/**
 * @file queue_manager.cpp
 * @brief Persistent message queue implementation with SQLite storage
 */

#include "pacs/bridge/router/queue_manager.h"

#include "pacs/bridge/monitoring/bridge_metrics.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <future>
#include <iomanip>
#include <mutex>
#include <random>
#include <sstream>
#include <thread>
#include <vector>

// Database adapter for standardized database access
#include "pacs/bridge/integration/database_adapter.h"

// Thread adapter for centralized thread management (Phase 3a migration)
#include "pacs/bridge/integration/thread_adapter.h"

namespace pacs::bridge::router {

// =============================================================================
// IExecutor Job Implementations (when available)
// =============================================================================

#ifndef PACS_BRIDGE_STANDALONE_BUILD

/**
 * @brief Job implementation for queue worker execution
 *
 * Wraps a single worker iteration for execution via IExecutor.
 */
class queue_worker_job : public kcenon::common::interfaces::IJob {
public:
    explicit queue_worker_job(std::function<void()> work_func)
        : work_func_(std::move(work_func)) {}

    kcenon::common::VoidResult execute() override {
        if (work_func_) {
            work_func_();
        }
        return std::monostate{};
    }

    std::string get_name() const override { return "queue_worker"; }

private:
    std::function<void()> work_func_;
};

/**
 * @brief Job implementation for cleanup task execution
 *
 * Wraps periodic cleanup operations for execution via IExecutor.
 */
class queue_cleanup_job : public kcenon::common::interfaces::IJob {
public:
    explicit queue_cleanup_job(std::function<void()> cleanup_func)
        : cleanup_func_(std::move(cleanup_func)) {}

    kcenon::common::VoidResult execute() override {
        if (cleanup_func_) {
            cleanup_func_();
        }
        return std::monostate{};
    }

    std::string get_name() const override { return "queue_cleanup"; }

private:
    std::function<void()> cleanup_func_;
};

#endif  // PACS_BRIDGE_STANDALONE_BUILD

namespace {

/**
 * @brief Format a value as lowercase hexadecimal without allocations
 */
inline void write_hex(char* dst, size_t width, uint64_t val) noexcept {
    static constexpr char hex_digits[] = "0123456789abcdef";
    for (size_t i = width; i > 0; --i) {
        dst[i - 1] = hex_digits[static_cast<size_t>(val & 0xFULL)];
        val >>= 4;
    }
}

/**
 * @brief Generate a unique message ID (thread-safe, allocation-minimal)
 */
std::string generate_message_id() {
    static std::atomic<uint64_t> counter{0};
    static thread_local std::mt19937_64 gen{std::random_device{}()};

    const uint64_t millis = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch())
            .count());
    const uint64_t seq =
        counter.fetch_add(1, std::memory_order_relaxed) & 0xFFFFULL;
    const uint64_t rnd = gen() & 0xFFFFFFFFULL;

    char buf[24];
    write_hex(buf, 12, millis);
    write_hex(buf + 12, 4, seq);
    write_hex(buf + 16, 8, rnd);
    return std::string(buf, sizeof(buf));
}

/**
 * @brief Convert time_point to SQLite timestamp string
 */
std::string to_sqlite_timestamp(const std::chrono::system_clock::time_point& tp) {
    auto time_t_val = std::chrono::system_clock::to_time_t(tp);
    auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
                      tp.time_since_epoch())
                      .count() %
                  1000;
    std::tm tm_val{};
#ifdef _WIN32
    gmtime_s(&tm_val, &time_t_val);
#else
    gmtime_r(&time_t_val, &tm_val);
#endif
    std::ostringstream oss;
    oss << std::put_time(&tm_val, "%Y-%m-%d %H:%M:%S") << '.'
        << std::setfill('0') << std::setw(3) << millis;
    return oss.str();
}

/**
 * @brief Parse SQLite timestamp string to time_point
 */
std::chrono::system_clock::time_point from_sqlite_timestamp(const std::string& str) {
    if (str.empty()) {
        return std::chrono::system_clock::now();
    }

    std::tm tm_val{};
    int millis = 0;

    // Parse: "YYYY-MM-DD HH:MM:SS.mmm"
    std::istringstream iss(str);
    iss >> std::get_time(&tm_val, "%Y-%m-%d %H:%M:%S");
    if (iss.peek() == '.') {
        iss.ignore();
        iss >> millis;
    }

#ifdef _WIN32
    auto time_t_val = _mkgmtime(&tm_val);
#else
    auto time_t_val = timegm(&tm_val);
#endif

    return std::chrono::system_clock::from_time_t(time_t_val) +
           std::chrono::milliseconds(millis);
}

/**
 * @brief Calculate next retry delay with exponential backoff
 */
std::chrono::seconds calculate_retry_delay(int attempt_count,
                                            std::chrono::seconds initial_delay,
                                            double multiplier,
                                            std::chrono::seconds max_delay) {
    if (attempt_count <= 0) {
        return std::chrono::seconds{0};
    }

    double delay_seconds = static_cast<double>(initial_delay.count());
    for (int i = 1; i < attempt_count; ++i) {
        delay_seconds *= multiplier;
    }

    auto calculated = std::chrono::seconds{static_cast<int64_t>(delay_seconds)};
    return std::min(calculated, max_delay);
}

}  // namespace

// =============================================================================
// queue_manager::impl
// =============================================================================

class queue_manager::impl {
public:
    queue_config config_;
    std::atomic<bool> running_{false};
    std::atomic<bool> workers_running_{false};

    // Database adapter for standardized database access
    std::shared_ptr<integration::database_adapter> db_adapter_;

    // Worker thread pool (used in non-executor mode)
    std::unique_ptr<integration::thread_adapter> thread_pool_;
    std::mutex worker_mutex_;
    std::condition_variable worker_cv_;
    sender_function sender_;

    // Futures for tracking worker/cleanup tasks
    std::vector<std::future<void>> worker_futures_;
    std::future<void> cleanup_future_;

    // Callbacks
    dead_letter_callback dead_letter_callback_;
    delivery_callback delivery_callback_;

    // Atomic queue depth and cumulative statistics (avoid stats_mutex contention)
    std::atomic<size_t> queue_depth_{0};
    std::atomic<size_t> total_enqueued_{0};
    std::atomic<size_t> total_delivered_{0};
    std::atomic<size_t> total_dead_lettered_{0};
    std::atomic<size_t> total_retries_{0};
    std::atomic<size_t> expired_count_{0};
    std::atomic<size_t> delivery_samples_{0};
    std::atomic<uint64_t> total_delivery_ms_{0};
    bool supports_returning_{false};

    // Cleanup state
    std::atomic<bool> cleanup_running_{false};
    std::condition_variable cleanup_cv_;
    std::mutex cleanup_mutex_;

    explicit impl(const queue_config& config) : config_(config) {}

    ~impl() { stop(); }

    void increment_queue_depth() noexcept {
        queue_depth_.fetch_add(1, std::memory_order_release);
    }

    void decrement_queue_depth() noexcept {
        size_t cur = queue_depth_.load(std::memory_order_acquire);
        while (cur > 0 && !queue_depth_.compare_exchange_weak(
                              cur, cur - 1, std::memory_order_release,
                              std::memory_order_relaxed)) {
        }
    }

    void stop() {
        // Stop cleanup thread
        cleanup_running_ = false;
        cleanup_cv_.notify_all();

        if (cleanup_future_.valid()) {
            cleanup_future_.wait_for(std::chrono::seconds{5});
        }

        // Stop workers
        stop_workers();

        // Shutdown thread pool after all tasks have been waited on
        if (thread_pool_) {
            thread_pool_->shutdown(true);
            thread_pool_.reset();
        }

        // Release database adapter (closes all pooled connections)
        db_adapter_.reset();
        supports_returning_ = false;
        queue_depth_.store(0, std::memory_order_release);

        running_ = false;
    }

    void stop_workers() {
        workers_running_ = false;
        worker_cv_.notify_all();

        for (auto& future : worker_futures_) {
            if (future.valid()) {
                future.wait_for(std::chrono::seconds{5});
            }
        }
        worker_futures_.clear();
    }

    std::expected<void, queue_error> start() {
        if (running_) {
            return std::unexpected(queue_error::already_running);
        }

        if (!config_.is_valid()) {
            return std::unexpected(queue_error::invalid_message);
        }

        // Open database
        auto db_result = open_database();
        if (!db_result) {
            return db_result;
        }

        // Recover in-progress messages before syncing atomic queue depth
        recover_internal();
        queue_depth_.store(queue_depth_internal(""), std::memory_order_release);

        running_ = true;

        // Start cleanup thread
        cleanup_running_ = true;
#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            schedule_cleanup_job();
        } else
#endif
        {
            thread_pool_ = integration::create_thread_adapter();
            integration::worker_pool_config pool_config;
            pool_config.name = "queue_manager";
            pool_config.min_threads = config_.worker_count + 1;
            pool_config.max_threads = config_.worker_count + 1;
            if (!thread_pool_->initialize(pool_config)) {
                thread_pool_.reset();
                running_ = false;
                return std::unexpected(queue_error::worker_error);
            }
            cleanup_future_ = thread_pool_->submit(
                [this]() { cleanup_loop(); }, integration::task_priority::low);
        }

        return {};
    }

    std::expected<void, queue_error> open_database() {
        integration::database_config db_config;
        db_config.database_path = config_.database_path;
        db_config.pool_size = 5;
        db_config.connection_timeout = std::chrono::seconds{30};
        db_config.query_timeout = std::chrono::seconds{60};
        db_config.enable_wal = config_.enable_wal_mode;
        db_config.busy_timeout_ms = 5000;

        db_adapter_ = integration::create_database_adapter(db_config);
        if (!db_adapter_) {
            return std::unexpected(queue_error::database_error);
        }

        auto create_result = create_tables();
        if (!create_result) {
            db_adapter_.reset();
            return create_result;
        }

        supports_returning_ = probe_returning_support();

        return {};
    }

    bool probe_returning_support() {
        if (!db_adapter_) return false;
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) return false;
        auto guard =
            integration::transaction_guard::begin(conn_result->connection());
        if (!guard) return false;

        auto ins = conn_result->connection().execute(
            "INSERT INTO message_queue "
            "(id, destination, payload, priority, state, created_at, scheduled_at) "
            "VALUES ('__ret_probe__', '__probe__', 'x', 0, 99, "
            "'1970-01-01 00:00:00.000', '1970-01-01 00:00:00.000')");
        if (!ins) return false;

        auto del_stmt = conn_result->connection().prepare(
            "DELETE FROM message_queue WHERE id = ? RETURNING id, destination");
        if (!del_stmt) return false;
        if (!(*del_stmt)->bind_string(1, "__ret_probe__")) return false;
        auto res = (*del_stmt)->execute();
        if (!res || !(*res)->next()) return false;
        return (*res)->current_row().get_string(0) == "__ret_probe__";
    }

    std::expected<void, queue_error> create_tables() {
        // Main queue table
        const char* queue_table = R"(
            CREATE TABLE IF NOT EXISTS message_queue (
                id TEXT PRIMARY KEY,
                destination TEXT NOT NULL,
                payload TEXT NOT NULL,
                priority INTEGER DEFAULT 0,
                state INTEGER DEFAULT 0,
                created_at TEXT NOT NULL,
                scheduled_at TEXT NOT NULL,
                attempt_count INTEGER DEFAULT 0,
                last_error TEXT,
                correlation_id TEXT,
                message_type TEXT
            )
        )";

        // Dead letter table
        const char* dead_letter_table = R"(
            CREATE TABLE IF NOT EXISTS dead_letter_queue (
                id TEXT PRIMARY KEY,
                destination TEXT NOT NULL,
                payload TEXT NOT NULL,
                priority INTEGER DEFAULT 0,
                created_at TEXT NOT NULL,
                attempt_count INTEGER DEFAULT 0,
                reason TEXT NOT NULL,
                dead_lettered_at TEXT NOT NULL,
                error_history TEXT,
                correlation_id TEXT,
                message_type TEXT
            )
        )";

        // Composite indexes for index-only O(log N) dequeue and destination queries
        const char* indexes[] = {
            "CREATE INDEX IF NOT EXISTS idx_queue_dequeue ON message_queue(state, priority, scheduled_at, destination)",
            "CREATE INDEX IF NOT EXISTS idx_queue_dest_dequeue ON message_queue(destination, state, priority, scheduled_at)",
            "CREATE INDEX IF NOT EXISTS idx_dlq_destination ON dead_letter_queue(destination)"};

        // Create main queue table
        auto result = db_adapter_->execute_schema(queue_table);
        if (!result) {
            return std::unexpected(queue_error::database_error);
        }

        // Create dead letter table
        result = db_adapter_->execute_schema(dead_letter_table);
        if (!result) {
            return std::unexpected(queue_error::database_error);
        }

        // Create indexes (optional, don't fail on error)
        for (const auto* idx : indexes) {
            (void)db_adapter_->execute_schema(idx);  // Intentionally ignore result
        }

        return {};
    }

    void cleanup_loop() {
        // Queue depth update interval (5 seconds as per issue requirement)
        constexpr auto metrics_update_interval = std::chrono::seconds{5};
        auto last_cleanup = std::chrono::steady_clock::now();

        while (cleanup_running_) {
            std::unique_lock<std::mutex> lock(cleanup_mutex_);
            cleanup_cv_.wait_for(lock, metrics_update_interval,
                                  [this]() { return !cleanup_running_.load(); });

            if (!cleanup_running_) break;

            // Update queue depth metrics for each destination
            update_queue_depth_metrics();

            // Check if cleanup interval has passed
            auto now = std::chrono::steady_clock::now();
            if (now - last_cleanup >= config_.cleanup_interval) {
                cleanup_expired_internal();
                last_cleanup = now;
            }
        }
    }

    void update_queue_depth_metrics() {
        auto destinations = destinations_internal();
        auto& metrics = monitoring::bridge_metrics_collector::instance();

        // Use atomic queue depth counter instead of full-table SELECT COUNT(*)
        size_t total_depth = queue_depth_.load(std::memory_order_acquire);
        metrics.set_queue_depth("total", total_depth);

        // Update depth per destination
        for (const auto& dest : destinations) {
            size_t depth = queue_depth_internal(dest);
            metrics.set_queue_depth(dest, depth);
        }
    }

    size_t cleanup_expired_internal() {
        if (config_.message_ttl.count() == 0) {
            return 0;  // No TTL configured
        }

        if (!db_adapter_) return 0;

        auto cutoff = std::chrono::system_clock::now() - config_.message_ttl;
        std::string cutoff_str = to_sqlite_timestamp(cutoff);

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return 0;
        }
        auto& conn_scope = *conn_result;

        // Move expired messages to dead letter
        const char* select_sql =
            "SELECT id FROM message_queue WHERE created_at < ? AND state != ?";

        auto stmt_result = conn_scope.connection().prepare(select_sql);
        if (!stmt_result) {
            return 0;
        }
        auto& stmt = *stmt_result.value();

        auto bind_result = stmt.bind_string(1, cutoff_str);
        if (!bind_result) {
            return 0;
        }
        bind_result = stmt.bind_int64(2, static_cast<int>(message_state::delivered));
        if (!bind_result) {
            return 0;
        }

        auto result = stmt.execute();
        if (!result) {
            return 0;
        }

        std::vector<std::string> expired_ids;
        while (result.value()->next()) {
            const auto& row = result.value()->current_row();
            std::string id = row.get_string(0);
            if (!id.empty()) {
                expired_ids.emplace_back(std::move(id));
            }
        }

        size_t count = 0;
        for (const auto& id : expired_ids) {
            // Get the message first
            auto msg = get_message_internal(id);
            if (msg) {
                // Move to dead letter
                dead_letter_internal(id, "Message expired (TTL exceeded)");
                count++;
            }
        }

        // Update statistics
        expired_count_.fetch_add(count, std::memory_order_relaxed);

        return count;
    }

    size_t recover_internal() {
        if (!db_adapter_) return 0;

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) return 0;
        auto& conn_scope = *conn_result;

        // Reset processing state to pending
        const char* sql =
            "UPDATE message_queue SET state = ?, scheduled_at = ? "
            "WHERE state = ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return 0;
        auto& stmt = *stmt_result.value();

        std::string now_str = to_sqlite_timestamp(std::chrono::system_clock::now());
        if (!stmt.bind_int64(1, static_cast<int>(message_state::pending))) return 0;
        if (!stmt.bind_string(2, now_str)) return 0;
        if (!stmt.bind_int64(3, static_cast<int>(message_state::processing))) return 0;

        auto result = stmt.execute();
        if (!result) return 0;

        size_t recovered = result.value()->affected_rows();
        if (running_.load(std::memory_order_acquire) && recovered > 0) {
            queue_depth_.fetch_add(recovered, std::memory_order_release);
            worker_cv_.notify_all();
        }
        return recovered;
    }

    std::expected<std::string, queue_error> enqueue_internal(std::string_view destination,
                                                              std::string_view payload,
                                                              int priority,
                                                              std::string_view correlation_id,
                                                              std::string_view message_type) {
        if (destination.empty() || payload.empty()) {
            return std::unexpected(queue_error::invalid_message);
        }

        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        // Atomically reserve queue capacity using atomic queue depth counter
        size_t cur_depth = queue_depth_.load(std::memory_order_acquire);
        while (cur_depth < config_.max_queue_size &&
               !queue_depth_.compare_exchange_weak(
                   cur_depth, cur_depth + 1, std::memory_order_acq_rel,
                   std::memory_order_acquire)) {
        }
        if (cur_depth >= config_.max_queue_size) {
            return std::unexpected(queue_error::queue_full);
        }

        std::string id = generate_message_id();
        auto now = std::chrono::system_clock::now();
        std::string now_str = to_sqlite_timestamp(now);

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            decrement_queue_depth();
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        const char* sql =
            "INSERT INTO message_queue "
            "(id, destination, payload, priority, state, created_at, scheduled_at, "
            "attempt_count, correlation_id, message_type) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, 0, ?, ?)";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) {
            decrement_queue_depth();
            return std::unexpected(queue_error::database_error);
        }
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_string(1, id) ||
            !stmt.bind_string(2, destination) ||
            !stmt.bind_string(3, payload) ||
            !stmt.bind_int64(4, priority) ||
            !stmt.bind_int64(5, static_cast<int>(message_state::pending)) ||
            !stmt.bind_string(6, now_str) ||
            !stmt.bind_string(7, now_str) ||
            !stmt.bind_string(8, correlation_id) ||
            !stmt.bind_string(9, message_type)) {
            decrement_queue_depth();
            return std::unexpected(queue_error::database_error);
        }

        auto result = stmt.execute();
        if (!result) {
            decrement_queue_depth();
            return std::unexpected(queue_error::database_error);
        }

        // Update statistics atomically
        total_enqueued_.fetch_add(1, std::memory_order_relaxed);

        // Record metrics
        monitoring::bridge_metrics_collector::instance().record_message_enqueued(
            std::string(destination));

        // Notify workers
        worker_cv_.notify_one();

        return id;
    }

    static queued_message row_to_message(const integration::database_row& row) {
        queued_message msg;
        msg.id = row.get_string(0);
        msg.destination = row.get_string(1);
        msg.payload = row.get_string(2);
        msg.priority = static_cast<int>(row.get_int64(3));
        msg.state = static_cast<message_state>(row.get_int64(4));
        msg.created_at = from_sqlite_timestamp(row.get_string(5));
        msg.scheduled_at = from_sqlite_timestamp(row.get_string(6));
        msg.attempt_count = static_cast<int>(row.get_int64(7));
        if (!row.is_null(8)) msg.last_error = row.get_string(8);
        if (!row.is_null(9)) msg.correlation_id = row.get_string(9);
        if (!row.is_null(10)) msg.message_type = row.get_string(10);
        return msg;
    }

    std::optional<queued_message> dequeue_internal(std::string_view destination) {
        if (!db_adapter_) return std::nullopt;

        auto now = std::chrono::system_clock::now();
        std::string now_str = to_sqlite_timestamp(now);

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::nullopt;
        }
        auto& conn_scope = *conn_result;

        constexpr int MAX_CONTENTION_RETRIES = 8;

        if (supports_returning_) {
            static constexpr const char* kDequeueReturningAllSql =
                "UPDATE message_queue "
                "SET state = ?, attempt_count = attempt_count + 1 "
                "WHERE id = ("
                "SELECT id FROM ("
                "SELECT id, priority, scheduled_at FROM ("
                "SELECT id, priority, scheduled_at FROM message_queue "
                "WHERE state = ? ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
                ") UNION ALL "
                "SELECT id, priority, scheduled_at FROM ("
                "SELECT id, priority, scheduled_at FROM message_queue "
                "WHERE state = ? AND scheduled_at <= ? "
                "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
                ")"
                ") ORDER BY priority ASC, scheduled_at ASC LIMIT 1) "
                "RETURNING id, destination, payload, priority, state, created_at, "
                "scheduled_at, attempt_count, last_error, correlation_id, message_type";

            static constexpr const char* kDequeueReturningDestSql =
                "UPDATE message_queue "
                "SET state = ?, attempt_count = attempt_count + 1 "
                "WHERE id = ("
                "SELECT id FROM ("
                "SELECT id, priority, scheduled_at FROM ("
                "SELECT id, priority, scheduled_at FROM message_queue "
                "WHERE destination = ? AND state = ? "
                "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
                ") UNION ALL "
                "SELECT id, priority, scheduled_at FROM ("
                "SELECT id, priority, scheduled_at FROM message_queue "
                "WHERE destination = ? AND state = ? AND scheduled_at <= ? "
                "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
                ")"
                ") ORDER BY priority ASC, scheduled_at ASC LIMIT 1) "
                "RETURNING id, destination, payload, priority, state, created_at, "
                "scheduled_at, attempt_count, last_error, correlation_id, message_type";

            const char* sql = destination.empty() ? kDequeueReturningAllSql
                                                  : kDequeueReturningDestSql;

            for (int attempt = 0; attempt < MAX_CONTENTION_RETRIES; ++attempt) {
                auto stmt_result = conn_scope.connection().prepare(sql);
                if (!stmt_result) {
                    return std::nullopt;
                }
                auto& stmt = *stmt_result.value();

                size_t param = 1;
                bool bound = stmt.bind_int64(
                                     param++, static_cast<int>(message_state::processing))
                                 .has_value();
                if (bound && !destination.empty()) {
                    bound = stmt.bind_string(param++, destination).has_value();
                }
                bound = bound && stmt.bind_int64(
                                     param++, static_cast<int>(message_state::pending))
                                     .has_value();
                if (bound && !destination.empty()) {
                    bound = stmt.bind_string(param++, destination).has_value();
                }
                bound = bound &&
                        stmt.bind_int64(
                            param++, static_cast<int>(message_state::retry_scheduled))
                            .has_value() &&
                        stmt.bind_string(param++, now_str).has_value();
                if (!bound) {
                    return std::nullopt;
                }

                auto result = stmt.execute();
                if (!result) {
                    // Retry brief SQLITE_BUSY / snapshot contention
                    std::this_thread::yield();
                    continue;
                }

                if (!result.value()->next()) {
                    return std::nullopt;
                }

                queued_message msg = row_to_message(result.value()->current_row());
                decrement_queue_depth();
                return msg;
            }
            return std::nullopt;
        }

        // Fallback path for SQLite versions without UPDATE ... RETURNING
        static constexpr const char* kSelectAllSql =
            "SELECT id, destination, payload, priority, state, created_at, "
            "scheduled_at, attempt_count, last_error, correlation_id, message_type "
            "FROM message_queue WHERE id = ("
            "SELECT id FROM ("
            "SELECT id, priority, scheduled_at FROM ("
            "SELECT id, priority, scheduled_at FROM message_queue "
            "WHERE state = ? ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
            ") UNION ALL "
            "SELECT id, priority, scheduled_at FROM ("
            "SELECT id, priority, scheduled_at FROM message_queue "
            "WHERE state = ? AND scheduled_at <= ? "
            "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
            ")"
            ") ORDER BY priority ASC, scheduled_at ASC LIMIT 1)";

        static constexpr const char* kSelectDestSql =
            "SELECT id, destination, payload, priority, state, created_at, "
            "scheduled_at, attempt_count, last_error, correlation_id, message_type "
            "FROM message_queue WHERE id = ("
            "SELECT id FROM ("
            "SELECT id, priority, scheduled_at FROM ("
            "SELECT id, priority, scheduled_at FROM message_queue "
            "WHERE destination = ? AND state = ? "
            "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
            ") UNION ALL "
            "SELECT id, priority, scheduled_at FROM ("
            "SELECT id, priority, scheduled_at FROM message_queue "
            "WHERE destination = ? AND state = ? AND scheduled_at <= ? "
            "ORDER BY priority ASC, scheduled_at ASC LIMIT 1"
            ")"
            ") ORDER BY priority ASC, scheduled_at ASC LIMIT 1)";

        const char* select_sql =
            destination.empty() ? kSelectAllSql : kSelectDestSql;

        const char* update_sql =
            "UPDATE message_queue SET state = ?, attempt_count = attempt_count + 1 "
            "WHERE id = ? AND state IN (?, ?)";

        for (int attempt = 0; attempt < MAX_CONTENTION_RETRIES; ++attempt) {
            auto guard = integration::transaction_guard::begin(conn_scope.connection());
            if (!guard) {
                std::this_thread::yield();
                continue;
            }

            auto stmt_result = conn_scope.connection().prepare(select_sql);
            if (!stmt_result) return std::nullopt;
            auto& stmt = *stmt_result.value();

            size_t param = 1;
            bool bound = true;
            if (!destination.empty()) {
                bound = stmt.bind_string(param++, destination).has_value();
            }
            bound = bound && stmt.bind_int64(
                                 param++, static_cast<int>(message_state::pending))
                                 .has_value();
            if (bound && !destination.empty()) {
                bound = stmt.bind_string(param++, destination).has_value();
            }
            bound = bound &&
                    stmt.bind_int64(
                        param++, static_cast<int>(message_state::retry_scheduled))
                        .has_value() &&
                    stmt.bind_string(param++, now_str).has_value();
            if (!bound) {
                return std::nullopt;
            }

            auto result = stmt.execute();
            if (!result) {
                std::this_thread::yield();
                continue;
            }

            if (!result.value()->next()) {
                return std::nullopt;
            }

            queued_message msg = row_to_message(result.value()->current_row());

            auto update_stmt_result = conn_scope.connection().prepare(update_sql);
            if (!update_stmt_result) return std::nullopt;
            auto& update_stmt = *update_stmt_result.value();

            if (!update_stmt.bind_int64(1, static_cast<int>(message_state::processing)) ||
                !update_stmt.bind_string(2, msg.id) ||
                !update_stmt.bind_int64(3, static_cast<int>(message_state::pending)) ||
                !update_stmt.bind_int64(4, static_cast<int>(message_state::retry_scheduled))) {
                return std::nullopt;
            }

            auto update_res = update_stmt.execute();
            if (!update_res || update_res.value()->affected_rows() == 0) {
                std::this_thread::yield();
                continue;
            }

            if (!guard->commit()) {
                std::this_thread::yield();
                continue;
            }

            msg.state = message_state::processing;
            msg.attempt_count++;
            decrement_queue_depth();
            return msg;
        }

        return std::nullopt;
    }

    std::expected<void, queue_error> ack_internal(std::string_view message_id) {
        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        std::string destination;
        message_state prev_state = message_state::processing;

        if (supports_returning_) {
            const char* sql =
                "DELETE FROM message_queue WHERE id = ? RETURNING destination, state";

            auto stmt_result = conn_scope.connection().prepare(sql);
            if (!stmt_result) {
                return std::unexpected(queue_error::database_error);
            }
            auto& stmt = *stmt_result.value();

            if (!stmt.bind_string(1, message_id)) {
                return std::unexpected(queue_error::database_error);
            }

            auto result = stmt.execute();
            if (!result) {
                return std::unexpected(queue_error::database_error);
            }

            if (!result.value()->next()) {
                return std::unexpected(queue_error::message_not_found);
            }

            const auto& row = result.value()->current_row();
            destination = row.get_string(0);
            prev_state = static_cast<message_state>(row.get_int64(1));
        } else {
            auto guard =
                integration::transaction_guard::begin(conn_scope.connection());
            if (!guard) {
                return std::unexpected(queue_error::database_error);
            }

            const char* sel_sql =
                "SELECT destination, state FROM message_queue WHERE id = ?";
            auto sel_stmt_res = conn_scope.connection().prepare(sel_sql);
            if (!sel_stmt_res) {
                return std::unexpected(queue_error::database_error);
            }
            if (!(*sel_stmt_res)->bind_string(1, message_id)) {
                return std::unexpected(queue_error::database_error);
            }
            auto sel_res = (*sel_stmt_res)->execute();
            if (!sel_res) {
                return std::unexpected(queue_error::database_error);
            }
            if (!(*sel_res)->next()) {
                return std::unexpected(queue_error::message_not_found);
            }
            destination = (*sel_res)->current_row().get_string(0);
            prev_state =
                static_cast<message_state>((*sel_res)->current_row().get_int64(1));

            const char* del_sql = "DELETE FROM message_queue WHERE id = ?";
            auto del_stmt_res = conn_scope.connection().prepare(del_sql);
            if (!del_stmt_res) {
                return std::unexpected(queue_error::database_error);
            }
            if (!(*del_stmt_res)->bind_string(1, message_id)) {
                return std::unexpected(queue_error::database_error);
            }
            auto del_res = (*del_stmt_res)->execute();
            if (!del_res) {
                return std::unexpected(queue_error::database_error);
            }
            if ((*del_res)->affected_rows() == 0) {
                return std::unexpected(queue_error::message_not_found);
            }
            if (!guard->commit()) {
                return std::unexpected(queue_error::database_error);
            }
        }

        if (prev_state == message_state::pending ||
            prev_state == message_state::retry_scheduled) {
            decrement_queue_depth();
        }
        total_delivered_.fetch_add(1, std::memory_order_relaxed);

        // Record metrics
        if (!destination.empty()) {
            monitoring::bridge_metrics_collector::instance().record_message_delivered(
                destination);
        }

        return {};
    }

    std::expected<void, queue_error> nack_internal(std::string_view message_id,
                                                    std::string_view error) {
        // Get current message to check attempt count
        auto msg = get_message_internal(std::string(message_id));
        if (!msg) {
            return std::unexpected(queue_error::message_not_found);
        }

        // Record delivery failure metric
        monitoring::bridge_metrics_collector::instance().record_delivery_failure(
            msg->destination);

        // Check if max retries exceeded
        if (static_cast<size_t>(msg->attempt_count) >= config_.max_retry_count) {
            return dead_letter_internal(message_id, std::string("Max retries exceeded: ") +
                                                        std::string(error));
        }

        // Calculate next retry time
        auto delay = calculate_retry_delay(msg->attempt_count, config_.initial_retry_delay,
                                            config_.retry_backoff_multiplier,
                                            config_.max_retry_delay);
        auto next_retry = std::chrono::system_clock::now() + delay;
        std::string next_retry_str = to_sqlite_timestamp(next_retry);

        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        const char* sql =
            "UPDATE message_queue SET state = ?, scheduled_at = ?, last_error = ? "
            "WHERE id = ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_int64(1, static_cast<int>(message_state::retry_scheduled)) ||
            !stmt.bind_string(2, next_retry_str) ||
            !stmt.bind_string(3, error) ||
            !stmt.bind_string(4, message_id)) {
            return std::unexpected(queue_error::database_error);
        }

        auto result = stmt.execute();
        if (!result) {
            return std::unexpected(queue_error::database_error);
        }

        // Update statistics and queue depth atomically
        total_retries_.fetch_add(1, std::memory_order_relaxed);
        if (msg->state == message_state::processing) {
            increment_queue_depth();
            worker_cv_.notify_one();
        }

        return {};
    }

    std::expected<void, queue_error> dead_letter_internal(std::string_view message_id,
                                                           std::string_view reason) {
        auto msg = get_message_internal(std::string(message_id));
        if (!msg) {
            return std::unexpected(queue_error::message_not_found);
        }

        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        auto now = std::chrono::system_clock::now();
        std::string now_str = to_sqlite_timestamp(now);

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        // Use transaction_guard for atomic INSERT + DELETE
        auto guard = integration::transaction_guard::begin(conn_scope.connection());
        if (!guard) {
            return std::unexpected(queue_error::database_error);
        }

        // Insert into dead letter queue
        const char* insert_sql =
            "INSERT INTO dead_letter_queue "
            "(id, destination, payload, priority, created_at, attempt_count, "
            "reason, dead_lettered_at, error_history, correlation_id, message_type) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)";

        auto insert_stmt_result = conn_scope.connection().prepare(insert_sql);
        if (!insert_stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& insert_stmt = *insert_stmt_result.value();

        std::string created_str = to_sqlite_timestamp(msg->created_at);
        if (!insert_stmt.bind_string(1, msg->id) ||
            !insert_stmt.bind_string(2, msg->destination) ||
            !insert_stmt.bind_string(3, msg->payload) ||
            !insert_stmt.bind_int64(4, msg->priority) ||
            !insert_stmt.bind_string(5, created_str) ||
            !insert_stmt.bind_int64(6, msg->attempt_count) ||
            !insert_stmt.bind_string(7, reason) ||
            !insert_stmt.bind_string(8, now_str) ||
            !insert_stmt.bind_string(9, msg->last_error) ||
            !insert_stmt.bind_string(10, msg->correlation_id) ||
            !insert_stmt.bind_string(11, msg->message_type)) {
            return std::unexpected(queue_error::database_error);
        }

        auto insert_result = insert_stmt.execute();
        if (!insert_result) {
            return std::unexpected(queue_error::database_error);
        }

        // Delete from main queue
        const char* delete_sql = "DELETE FROM message_queue WHERE id = ?";
        auto delete_stmt_result = conn_scope.connection().prepare(delete_sql);
        if (!delete_stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& delete_stmt = *delete_stmt_result.value();

        if (!delete_stmt.bind_string(1, message_id)) {
            return std::unexpected(queue_error::database_error);
        }

        auto delete_result = delete_stmt.execute();
        if (!delete_result) {
            return std::unexpected(queue_error::database_error);
        }

        // Commit transaction (auto-rollback if this line is not reached)
        auto commit_result = guard->commit();
        if (!commit_result) {
            return std::unexpected(queue_error::database_error);
        }

        // Update statistics atomically
        total_dead_lettered_.fetch_add(1, std::memory_order_relaxed);
        if (msg->state == message_state::pending ||
            msg->state == message_state::retry_scheduled) {
            decrement_queue_depth();
        }

        // Record dead letter metric
        monitoring::bridge_metrics_collector::instance().record_dead_letter(
            msg->destination);

        // Notify callback
        if (dead_letter_callback_) {
            dead_letter_entry entry;
            entry.message = *msg;
            entry.reason = std::string(reason);
            entry.dead_lettered_at = now;
            entry.error_history.push_back(msg->last_error);
            dead_letter_callback_(entry);
        }

        return {};
    }

    std::optional<queued_message> get_message_internal(const std::string& message_id) const {
        if (!db_adapter_) return std::nullopt;

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::nullopt;
        }
        auto& conn_scope = *conn_result;

        const char* sql =
            "SELECT id, destination, payload, priority, state, created_at, "
            "scheduled_at, attempt_count, last_error, correlation_id, message_type "
            "FROM message_queue WHERE id = ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return std::nullopt;
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_string(1, message_id)) {
            return std::nullopt;
        }

        auto result = stmt.execute();
        if (!result) {
            return std::nullopt;
        }

        if (result.value()->next()) {
            const auto& row = result.value()->current_row();
            queued_message msg;
            msg.id = row.get_string(0);
            msg.destination = row.get_string(1);
            msg.payload = row.get_string(2);
            msg.priority = static_cast<int>(row.get_int64(3));
            msg.state = static_cast<message_state>(row.get_int64(4));
            msg.created_at = from_sqlite_timestamp(row.get_string(5));
            msg.scheduled_at = from_sqlite_timestamp(row.get_string(6));
            msg.attempt_count = static_cast<int>(row.get_int64(7));

            if (!row.is_null(8)) msg.last_error = row.get_string(8);
            if (!row.is_null(9)) msg.correlation_id = row.get_string(9);
            if (!row.is_null(10)) msg.message_type = row.get_string(10);

            return msg;
        }

        return std::nullopt;
    }

    size_t queue_depth_internal(std::string_view destination) const {
        if (!db_adapter_) return 0;

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return 0;
        }
        auto& conn_scope = *conn_result;

        // Count only pending and retry_scheduled messages (not processing or delivered)
        std::string sql = "SELECT COUNT(*) FROM message_queue WHERE state IN (?, ?)";
        if (!destination.empty()) {
            sql += " AND destination = ?";
        }

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return 0;
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_int64(1, static_cast<int>(message_state::pending))) {
            return 0;
        }
        if (!stmt.bind_int64(2, static_cast<int>(message_state::retry_scheduled))) {
            return 0;
        }
        if (!destination.empty()) {
            if (!stmt.bind_string(3, destination)) {
                return 0;
            }
        }

        auto result = stmt.execute();
        if (!result) {
            return 0;
        }

        if (result.value()->next()) {
            return static_cast<size_t>(result.value()->current_row().get_int64(0));
        }

        return 0;
    }

    void worker_loop() {
        while (workers_running_) {
            std::optional<queued_message> msg;

            {
                std::unique_lock<std::mutex> lock(worker_mutex_);
                worker_cv_.wait(lock, [this]() {
                    return !workers_running_ ||
                           queue_depth_.load(std::memory_order_acquire) > 0;
                });

                if (!workers_running_) break;
            }

            msg = dequeue_internal("");
            if (!msg) {
                // No message ready, wait a bit
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }

            // Process the message
            if (sender_) {
                auto start = std::chrono::steady_clock::now();
                auto result = sender_(*msg);
                auto end = std::chrono::steady_clock::now();
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

                if (result) {
                    ack_internal(msg->id);

                    delivery_samples_.fetch_add(1, std::memory_order_relaxed);
                    total_delivery_ms_.fetch_add(
                        static_cast<uint64_t>(std::max<int64_t>(0, duration.count())),
                        std::memory_order_relaxed);

                    if (delivery_callback_) {
                        delivery_callback_(*msg, true, "");
                    }
                } else {
                    nack_internal(msg->id, result.error());

                    if (delivery_callback_) {
                        delivery_callback_(*msg, false, result.error());
                    }
                }
            }
        }
    }

    void start_workers_internal() {
        if (workers_running_) return;

        workers_running_ = true;
#ifndef PACS_BRIDGE_STANDALONE_BUILD
        if (config_.executor) {
            for (size_t i = 0; i < config_.worker_count; ++i) {
                schedule_worker_job();
            }
        } else
#endif
        {
            for (size_t i = 0; i < config_.worker_count; ++i) {
                worker_futures_.push_back(
                    thread_pool_->submit(
                        [this]() { worker_loop(); },
                        integration::task_priority::normal));
            }
        }
    }

    std::vector<dead_letter_entry> get_dead_letters_internal(size_t limit, size_t offset) const {
        if (!db_adapter_) return {};

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return {};
        }
        auto& conn_scope = *conn_result;

        const char* sql =
            "SELECT id, destination, payload, priority, created_at, attempt_count, "
            "reason, dead_lettered_at, error_history, correlation_id, message_type "
            "FROM dead_letter_queue ORDER BY dead_lettered_at DESC LIMIT ? OFFSET ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return {};
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_int64(1, static_cast<int64_t>(limit))) {
            return {};
        }
        if (!stmt.bind_int64(2, static_cast<int64_t>(offset))) {
            return {};
        }

        auto result = stmt.execute();
        if (!result) {
            return {};
        }

        std::vector<dead_letter_entry> results;
        while (result.value()->next()) {
            const auto& row = result.value()->current_row();
            dead_letter_entry entry;
            entry.message.id = row.get_string(0);
            entry.message.destination = row.get_string(1);
            entry.message.payload = row.get_string(2);
            entry.message.priority = static_cast<int>(row.get_int64(3));
            entry.message.created_at = from_sqlite_timestamp(row.get_string(4));
            entry.message.attempt_count = static_cast<int>(row.get_int64(5));
            entry.reason = row.get_string(6);
            entry.dead_lettered_at = from_sqlite_timestamp(row.get_string(7));

            if (!row.is_null(8)) {
                entry.error_history.push_back(row.get_string(8));
            }

            if (!row.is_null(9)) entry.message.correlation_id = row.get_string(9);
            if (!row.is_null(10)) entry.message.message_type = row.get_string(10);

            entry.message.state = message_state::dead_letter;
            results.push_back(std::move(entry));
        }

        return results;
    }

    size_t dead_letter_count_internal() const {
        if (!db_adapter_) return 0;

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return 0;
        }
        auto& conn_scope = *conn_result;

        const char* sql = "SELECT COUNT(*) FROM dead_letter_queue";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return 0;

        auto result = stmt_result.value()->execute();
        if (!result) {
            return 0;
        }

        if (result.value()->next()) {
            return static_cast<size_t>(result.value()->current_row().get_int64(0));
        }

        return 0;
    }

    std::vector<std::string> destinations_internal() const {
        if (!db_adapter_) return {};

        // Acquire connection from pool
        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return {};
        }
        auto& conn_scope = *conn_result;

        const char* sql = "SELECT DISTINCT destination FROM message_queue WHERE state != ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) return {};
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_int64(1, static_cast<int>(message_state::delivered))) {
            return {};
        }

        auto result = stmt.execute();
        if (!result) {
            return {};
        }

        std::vector<std::string> results;
        while (result.value()->next()) {
            std::string dest = result.value()->current_row().get_string(0);
            if (!dest.empty()) {
                results.emplace_back(std::move(dest));
            }
        }

        return results;
    }

    std::expected<void, queue_error> retry_dead_letter_internal(std::string_view message_id) {
        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        // Get the dead letter message
        const char* select_sql =
            "SELECT id, destination, payload, priority, created_at, correlation_id, message_type "
            "FROM dead_letter_queue WHERE id = ?";

        auto select_stmt_result = conn_scope.connection().prepare(select_sql);
        if (!select_stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& select_stmt = *select_stmt_result.value();

        if (!select_stmt.bind_string(1, message_id)) {
            return std::unexpected(queue_error::database_error);
        }

        auto select_result = select_stmt.execute();
        if (!select_result) {
            return std::unexpected(queue_error::database_error);
        }

        if (!select_result.value()->next()) {
            return std::unexpected(queue_error::message_not_found);
        }

        const auto& row = select_result.value()->current_row();
        queued_message msg;
        msg.id = row.get_string(0);
        msg.destination = row.get_string(1);
        msg.payload = row.get_string(2);
        msg.priority = static_cast<int>(row.get_int64(3));
        msg.created_at = from_sqlite_timestamp(row.get_string(4));
        if (!row.is_null(5)) msg.correlation_id = row.get_string(5);
        if (!row.is_null(6)) msg.message_type = row.get_string(6);

        // Use transaction_guard for atomic INSERT + DELETE
        auto guard = integration::transaction_guard::begin(conn_scope.connection());
        if (!guard) {
            return std::unexpected(queue_error::database_error);
        }

        // Insert back into main queue with reset attempt count
        auto now = std::chrono::system_clock::now();
        std::string now_str = to_sqlite_timestamp(now);
        std::string created_str = to_sqlite_timestamp(msg.created_at);

        const char* insert_sql =
            "INSERT INTO message_queue "
            "(id, destination, payload, priority, state, created_at, scheduled_at, "
            "attempt_count, correlation_id, message_type) "
            "VALUES (?, ?, ?, ?, ?, ?, ?, 0, ?, ?)";

        auto insert_stmt_result = conn_scope.connection().prepare(insert_sql);
        if (!insert_stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& insert_stmt = *insert_stmt_result.value();

        if (!insert_stmt.bind_string(1, msg.id) ||
            !insert_stmt.bind_string(2, msg.destination) ||
            !insert_stmt.bind_string(3, msg.payload) ||
            !insert_stmt.bind_int64(4, msg.priority) ||
            !insert_stmt.bind_int64(5, static_cast<int>(message_state::pending)) ||
            !insert_stmt.bind_string(6, created_str) ||
            !insert_stmt.bind_string(7, now_str) ||
            !insert_stmt.bind_string(8, msg.correlation_id) ||
            !insert_stmt.bind_string(9, msg.message_type)) {
            return std::unexpected(queue_error::database_error);
        }

        auto insert_result = insert_stmt.execute();
        if (!insert_result) {
            return std::unexpected(queue_error::database_error);
        }

        // Delete from dead letter queue
        const char* delete_sql = "DELETE FROM dead_letter_queue WHERE id = ?";
        auto delete_stmt_result = conn_scope.connection().prepare(delete_sql);
        if (!delete_stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& delete_stmt = *delete_stmt_result.value();

        if (!delete_stmt.bind_string(1, message_id)) {
            return std::unexpected(queue_error::database_error);
        }

        auto delete_result = delete_stmt.execute();
        if (!delete_result) {
            return std::unexpected(queue_error::database_error);
        }

        auto commit_result = guard->commit();
        if (!commit_result) {
            return std::unexpected(queue_error::database_error);
        }

        // Update queue depth atomically and notify workers
        increment_queue_depth();
        worker_cv_.notify_one();

        return {};
    }

    std::expected<void, queue_error> delete_dead_letter_internal(std::string_view message_id) {
        if (!db_adapter_) {
            return std::unexpected(queue_error::not_running);
        }

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& conn_scope = *conn_result;

        const char* sql = "DELETE FROM dead_letter_queue WHERE id = ?";

        auto stmt_result = conn_scope.connection().prepare(sql);
        if (!stmt_result) {
            return std::unexpected(queue_error::database_error);
        }
        auto& stmt = *stmt_result.value();

        if (!stmt.bind_string(1, message_id)) {
            return std::unexpected(queue_error::database_error);
        }

        auto result = stmt.execute();
        if (!result) {
            return std::unexpected(queue_error::database_error);
        }

        if (result.value()->affected_rows() == 0) {
            return std::unexpected(queue_error::message_not_found);
        }

        return {};
    }

    size_t purge_dead_letters_internal() {
        if (!db_adapter_) return 0;

        size_t count = dead_letter_count_internal();

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) return 0;

        (void)conn_result->connection().execute("DELETE FROM dead_letter_queue");

        return count;
    }

    void compact_internal() {
        if (!db_adapter_) return;

        auto conn_result = integration::connection_scope::acquire(*db_adapter_);
        if (!conn_result) return;

        (void)conn_result->connection().execute("VACUUM");
    }

#ifndef PACS_BRIDGE_STANDALONE_BUILD
    /**
     * @brief Schedule worker job using IExecutor
     *
     * Processes messages and reschedules itself for continuous operation.
     */
    void schedule_worker_job() {
        if (!workers_running_ || !config_.executor) {
            return;
        }

        auto job = std::make_unique<queue_worker_job>([this]() {
            if (!workers_running_) {
                return;
            }

            std::optional<queued_message> msg;

            {
                std::unique_lock<std::mutex> lock(worker_mutex_);
                worker_cv_.wait_for(lock, std::chrono::milliseconds{100}, [this]() {
                    return !workers_running_ ||
                           queue_depth_.load(std::memory_order_acquire) > 0;
                });

                if (!workers_running_) {
                    return;
                }
            }

            msg = dequeue_internal("");
            if (msg && sender_) {
                auto start = std::chrono::steady_clock::now();
                auto result = sender_(*msg);
                auto end = std::chrono::steady_clock::now();
                auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start);

                if (result) {
                    ack_internal(msg->id);

                    delivery_samples_.fetch_add(1, std::memory_order_relaxed);
                    total_delivery_ms_.fetch_add(
                        static_cast<uint64_t>(std::max<int64_t>(0, duration.count())),
                        std::memory_order_relaxed);

                    if (delivery_callback_) {
                        delivery_callback_(*msg, true, "");
                    }
                } else {
                    nack_internal(msg->id, result.error());

                    if (delivery_callback_) {
                        delivery_callback_(*msg, false, result.error());
                    }
                }
            }

            // Reschedule for next iteration
            schedule_worker_job();
        });

        auto result = config_.executor->execute(std::move(job));
        if (result.is_ok()) {
            worker_futures_.push_back(std::move(result.value()));
        }
    }

    /**
     * @brief Schedule cleanup job using IExecutor with delayed execution
     *
     * Performs periodic cleanup and reschedules itself.
     */
    void schedule_cleanup_job() {
        if (!cleanup_running_ || !config_.executor) {
            return;
        }

        // Queue depth update interval (5 seconds as per issue requirement)
        constexpr auto metrics_update_interval = std::chrono::milliseconds{5000};

        auto job = std::make_unique<queue_cleanup_job>([this]() {
            if (!cleanup_running_) {
                return;
            }

            // Update queue depth metrics
            update_queue_depth_metrics();

            // Check if cleanup interval has passed (handled by delayed scheduling)
            static auto last_cleanup = std::chrono::steady_clock::now();
            auto now = std::chrono::steady_clock::now();
            if (now - last_cleanup >= config_.cleanup_interval) {
                cleanup_expired_internal();
                last_cleanup = now;
            }

            // Reschedule for next iteration
            schedule_cleanup_job();
        });

        auto result = config_.executor->execute_delayed(std::move(job), metrics_update_interval);
        if (result.is_ok()) {
            cleanup_future_ = std::move(result.value());
        }
    }
#endif  // PACS_BRIDGE_STANDALONE_BUILD
};

// =============================================================================
// queue_manager Implementation
// =============================================================================

queue_manager::queue_manager() : pimpl_(std::make_unique<impl>(queue_config{})) {}

queue_manager::queue_manager(const queue_config& config)
    : pimpl_(std::make_unique<impl>(config)) {}

queue_manager::~queue_manager() = default;

queue_manager::queue_manager(queue_manager&&) noexcept = default;
queue_manager& queue_manager::operator=(queue_manager&&) noexcept = default;

std::expected<void, queue_error> queue_manager::start() {
    return pimpl_->start();
}

void queue_manager::stop() {
    pimpl_->stop();
}

bool queue_manager::is_running() const noexcept {
    return pimpl_->running_;
}

std::expected<std::string, queue_error> queue_manager::enqueue(std::string_view destination,
                                                                std::string_view payload,
                                                                int priority) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->enqueue_internal(destination, payload, priority, "", "");
}

std::expected<std::string, queue_error> queue_manager::enqueue(std::string_view destination,
                                                                std::string_view payload,
                                                                int priority,
                                                                std::string_view correlation_id,
                                                                std::string_view message_type) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->enqueue_internal(destination, payload, priority, correlation_id, message_type);
}

std::optional<queued_message> queue_manager::dequeue(std::string_view destination) {
    if (!pimpl_->running_) {
        return std::nullopt;
    }
    return pimpl_->dequeue_internal(destination);
}

std::vector<queued_message> queue_manager::dequeue_batch(size_t count,
                                                          std::string_view destination) {
    if (!pimpl_->running_) {
        return {};
    }

    std::vector<queued_message> results;
    results.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        auto msg = pimpl_->dequeue_internal(destination);
        if (!msg) break;
        results.push_back(std::move(*msg));
    }
    return results;
}

std::expected<void, queue_error> queue_manager::ack(std::string_view message_id) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->ack_internal(message_id);
}

std::expected<void, queue_error> queue_manager::nack(std::string_view message_id,
                                                      std::string_view error) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->nack_internal(message_id, error);
}

std::expected<void, queue_error> queue_manager::dead_letter(std::string_view message_id,
                                                             std::string_view reason) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->dead_letter_internal(message_id, reason);
}

void queue_manager::start_workers(sender_function sender) {
    pimpl_->sender_ = std::move(sender);
    pimpl_->start_workers_internal();
}

void queue_manager::stop_workers() {
    pimpl_->stop_workers();
}

bool queue_manager::workers_running() const noexcept {
    return pimpl_->workers_running_;
}

std::vector<dead_letter_entry> queue_manager::get_dead_letters(size_t limit,
                                                                size_t offset) const {
    return pimpl_->get_dead_letters_internal(limit, offset);
}

size_t queue_manager::dead_letter_count() const {
    return pimpl_->dead_letter_count_internal();
}

std::expected<void, queue_error> queue_manager::retry_dead_letter(std::string_view message_id) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->retry_dead_letter_internal(message_id);
}

std::expected<void, queue_error> queue_manager::delete_dead_letter(std::string_view message_id) {
    if (!pimpl_->running_) {
        return std::unexpected(queue_error::not_running);
    }
    return pimpl_->delete_dead_letter_internal(message_id);
}

size_t queue_manager::purge_dead_letters() {
    if (!pimpl_->running_) {
        return 0;
    }
    return pimpl_->purge_dead_letters_internal();
}

void queue_manager::set_dead_letter_callback(dead_letter_callback callback) {
    pimpl_->dead_letter_callback_ = std::move(callback);
}

void queue_manager::clear_dead_letter_callback() {
    pimpl_->dead_letter_callback_ = nullptr;
}

std::optional<queued_message> queue_manager::get_message(std::string_view message_id) const {
    return pimpl_->get_message_internal(std::string(message_id));
}

std::vector<queued_message> queue_manager::get_pending(std::string_view destination,
                                                        size_t limit) const {
    if (!pimpl_->running_) {
        return {};
    }

    if (!pimpl_->db_adapter_) return {};

    // Acquire connection from pool
    auto conn_result = integration::connection_scope::acquire(*pimpl_->db_adapter_);
    if (!conn_result) {
        return {};
    }
    auto& conn_scope = *conn_result;

    std::string sql =
        "SELECT id, destination, payload, priority, state, created_at, "
        "scheduled_at, attempt_count, last_error, correlation_id, message_type "
        "FROM message_queue WHERE state IN (?, ?)";

    if (!destination.empty()) {
        sql += " AND destination = ?";
    }

    sql += " ORDER BY priority ASC, scheduled_at ASC LIMIT ?";

    auto stmt_result = conn_scope.connection().prepare(sql);
    if (!stmt_result) return {};
    auto& stmt = *stmt_result.value();

    int param = 1;
    if (!stmt.bind_int64(param++, static_cast<int>(message_state::pending))) {
        return {};
    }
    if (!stmt.bind_int64(param++, static_cast<int>(message_state::retry_scheduled))) {
        return {};
    }
    if (!destination.empty()) {
        if (!stmt.bind_string(param++, destination)) {
            return {};
        }
    }
    if (!stmt.bind_int64(param++, static_cast<int64_t>(limit))) {
        return {};
    }

    auto result = stmt.execute();
    if (!result) {
        return {};
    }

    std::vector<queued_message> results;
    while (result.value()->next()) {
        const auto& row = result.value()->current_row();
        queued_message msg;
        msg.id = row.get_string(0);
        msg.destination = row.get_string(1);
        msg.payload = row.get_string(2);
        msg.priority = static_cast<int>(row.get_int64(3));
        msg.state = static_cast<message_state>(row.get_int64(4));
        msg.created_at = from_sqlite_timestamp(row.get_string(5));
        msg.scheduled_at = from_sqlite_timestamp(row.get_string(6));
        msg.attempt_count = static_cast<int>(row.get_int64(7));

        if (!row.is_null(8)) msg.last_error = row.get_string(8);
        if (!row.is_null(9)) msg.correlation_id = row.get_string(9);
        if (!row.is_null(10)) msg.message_type = row.get_string(10);

        results.push_back(std::move(msg));
    }

    return results;
}

size_t queue_manager::queue_depth() const {
    return pimpl_->queue_depth_.load(std::memory_order_acquire);
}

size_t queue_manager::queue_depth(std::string_view destination) const {
    if (destination.empty()) {
        return pimpl_->queue_depth_.load(std::memory_order_acquire);
    }
    return pimpl_->queue_depth_internal(destination);
}

std::vector<std::string> queue_manager::destinations() const {
    return pimpl_->destinations_internal();
}

queue_statistics queue_manager::get_statistics() const {
    queue_statistics stats;
    stats.total_enqueued = pimpl_->total_enqueued_.load(std::memory_order_relaxed);
    stats.total_delivered = pimpl_->total_delivered_.load(std::memory_order_relaxed);
    stats.total_dead_lettered =
        pimpl_->total_dead_lettered_.load(std::memory_order_relaxed);
    stats.total_retries = pimpl_->total_retries_.load(std::memory_order_relaxed);
    stats.expired_count = pimpl_->expired_count_.load(std::memory_order_relaxed);

    auto samples = pimpl_->delivery_samples_.load(std::memory_order_relaxed);
    if (samples > 0) {
        stats.avg_delivery_time_ms =
            static_cast<double>(pimpl_->total_delivery_ms_.load(std::memory_order_relaxed)) /
            static_cast<double>(samples);
    }

    // Query current state counts from database
    if (pimpl_->db_adapter_) {
        auto conn_result = integration::connection_scope::acquire(*pimpl_->db_adapter_);
        if (conn_result) {
            auto& conn_scope = *conn_result;

            const char* sql =
                "SELECT state, COUNT(*) FROM message_queue GROUP BY state";

            auto stmt_result = conn_scope.connection().prepare(sql);
            if (stmt_result) {
                auto result = stmt_result.value()->execute();
                if (result) {
                    while (result.value()->next()) {
                        const auto& row = result.value()->current_row();
                        auto state = static_cast<message_state>(row.get_int64(0));
                        size_t count = static_cast<size_t>(row.get_int64(1));

                        switch (state) {
                            case message_state::pending:
                                stats.pending_count = count;
                                break;
                            case message_state::processing:
                                stats.processing_count = count;
                                break;
                            case message_state::retry_scheduled:
                                stats.retry_scheduled_count = count;
                                break;
                            default:
                                break;
                        }
                    }
                }
            }

            // Get depth by destination
            const char* dest_sql =
                "SELECT destination, COUNT(*) FROM message_queue WHERE state != ? "
                "GROUP BY destination";

            auto dest_stmt_result = conn_scope.connection().prepare(dest_sql);
            if (dest_stmt_result) {
                auto& dest_stmt = *dest_stmt_result.value();
                if (dest_stmt.bind_int64(1, static_cast<int>(message_state::delivered))) {
                    auto dest_result = dest_stmt.execute();
                    if (dest_result) {
                        stats.depth_by_destination.clear();
                        while (dest_result.value()->next()) {
                            const auto& row = dest_result.value()->current_row();
                            std::string dest = row.get_string(0);
                            size_t count = static_cast<size_t>(row.get_int64(1));
                            if (!dest.empty()) {
                                stats.depth_by_destination.emplace_back(std::move(dest), count);
                            }
                        }
                    }
                }
            }
        }
    }

    stats.dead_letter_count = pimpl_->dead_letter_count_internal();

    return stats;
}

void queue_manager::reset_statistics() {
    pimpl_->total_enqueued_.store(0, std::memory_order_relaxed);
    pimpl_->total_delivered_.store(0, std::memory_order_relaxed);
    pimpl_->total_dead_lettered_.store(0, std::memory_order_relaxed);
    pimpl_->total_retries_.store(0, std::memory_order_relaxed);
    pimpl_->expired_count_.store(0, std::memory_order_relaxed);
    pimpl_->delivery_samples_.store(0, std::memory_order_relaxed);
    pimpl_->total_delivery_ms_.store(0, std::memory_order_relaxed);
}

size_t queue_manager::cleanup_expired() {
    return pimpl_->cleanup_expired_internal();
}

void queue_manager::compact() {
    pimpl_->compact_internal();
}

size_t queue_manager::recover() {
    return pimpl_->recover_internal();
}

const queue_config& queue_manager::config() const noexcept {
    return pimpl_->config_;
}

void queue_manager::set_delivery_callback(delivery_callback callback) {
    pimpl_->delivery_callback_ = std::move(callback);
}

void queue_manager::clear_delivery_callback() {
    pimpl_->delivery_callback_ = nullptr;
}

// =============================================================================
// queue_config_builder Implementation
// =============================================================================

queue_config_builder queue_config_builder::create() {
    return queue_config_builder();
}

queue_config_builder::queue_config_builder() : config_() {}

queue_config_builder& queue_config_builder::database(std::string_view path) {
    config_.database_path = std::string(path);
    return *this;
}

queue_config_builder& queue_config_builder::max_size(size_t size) {
    config_.max_queue_size = size;
    return *this;
}

queue_config_builder& queue_config_builder::workers(size_t count) {
    config_.worker_count = count;
    return *this;
}

queue_config_builder& queue_config_builder::retry_policy(size_t max_retries,
                                                          std::chrono::seconds initial_delay,
                                                          double backoff_multiplier) {
    config_.max_retry_count = max_retries;
    config_.initial_retry_delay = initial_delay;
    config_.retry_backoff_multiplier = backoff_multiplier;
    return *this;
}

queue_config_builder& queue_config_builder::max_retry_delay(std::chrono::seconds delay) {
    config_.max_retry_delay = delay;
    return *this;
}

queue_config_builder& queue_config_builder::ttl(std::chrono::hours ttl) {
    config_.message_ttl = ttl;
    return *this;
}

queue_config_builder& queue_config_builder::batch_size(size_t size) {
    config_.batch_size = size;
    return *this;
}

queue_config_builder& queue_config_builder::cleanup_interval(std::chrono::minutes interval) {
    config_.cleanup_interval = interval;
    return *this;
}

queue_config_builder& queue_config_builder::wal_mode(bool enable) {
    config_.enable_wal_mode = enable;
    return *this;
}

queue_config queue_config_builder::build() const {
    return config_;
}

}  // namespace pacs::bridge::router
