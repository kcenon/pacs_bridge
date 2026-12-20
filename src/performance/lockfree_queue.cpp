/**
 * @file lockfree_queue.cpp
 * @brief Implementation of lock-free queue for high-performance message passing
 *
 * @see https://github.com/kcenon/pacs_bridge/issues/70 - C++20 Concepts support
 */

#include "pacs/bridge/performance/lockfree_queue.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <concepts>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// Platform-specific pause intrinsic
#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace pacs::bridge::performance {

// =============================================================================
// Utility: Power of 2 rounding
// =============================================================================

namespace {

constexpr size_t next_power_of_2(size_t n) {
    if (n == 0) return 1;
    --n;
    n |= n >> 1;
    n |= n >> 2;
    n |= n >> 4;
    n |= n >> 8;
    n |= n >> 16;
    n |= n >> 32;
    return n + 1;
}

// Backoff strategy for contention
class exponential_backoff {
public:
    explicit exponential_backoff(size_t initial_spins = 32, size_t max_spins = 4096)
        : spins_(initial_spins), max_spins_(max_spins) {}

    void backoff() {
        for (size_t i = 0; i < spins_; ++i) {
            // Pause instruction (reduces power consumption during spin)
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
            _mm_pause();
#elif defined(__x86_64__) || defined(__i386__)
            __builtin_ia32_pause();
#elif defined(__aarch64__)
            asm volatile("yield");
#endif
        }
        spins_ = std::min(spins_ * 2, max_spins_);
    }

    void reset() { spins_ = 32; }

private:
    size_t spins_;
    size_t max_spins_;
};

}  // namespace

// =============================================================================
// Work-Stealing Queue Implementation
// =============================================================================

template <concepts::Queueable T>
struct work_stealing_queue<T>::impl {
    static constexpr size_t CACHE_LINE_SIZE = 64;

    struct alignas(CACHE_LINE_SIZE) padded_atomic_size {
        std::atomic<int64_t> value{0};
    };

    struct circular_array {
        size_t capacity;
        size_t mask;
        std::unique_ptr<std::atomic<T*>[]> slots;

        explicit circular_array(size_t cap)
            : capacity(cap),
              mask(cap - 1),
              slots(std::make_unique<std::atomic<T*>[]>(cap)) {
            for (size_t i = 0; i < cap; ++i) {
                slots[i].store(nullptr, std::memory_order_relaxed);
            }
        }

        T* get(int64_t index) const noexcept {
            return slots[static_cast<size_t>(index) & mask].load(
                std::memory_order_relaxed);
        }

        void put(int64_t index, T* value) noexcept {
            slots[static_cast<size_t>(index) & mask].store(
                value, std::memory_order_relaxed);
        }
    };

    std::atomic<circular_array*> array{nullptr};
    std::vector<std::unique_ptr<circular_array>> arrays;
    padded_atomic_size top;
    padded_atomic_size bottom;

    explicit impl(size_t cap) {
        size_t initial_cap = next_power_of_2(cap);
        auto initial = std::make_unique<circular_array>(initial_cap);
        array.store(initial.get(), std::memory_order_relaxed);
        arrays.push_back(std::move(initial));
    }

    ~impl() {
        // Clean up any remaining items
        // try_pop() already handles pointer deletion internally
        while (try_pop()) {
            // Just discard the returned value
        }
    }

    circular_array* grow(circular_array* old_arr, int64_t t, int64_t b) {
        size_t new_cap = old_arr->capacity * 2;
        auto new_arr = std::make_unique<circular_array>(new_cap);
        for (int64_t i = t; i < b; ++i) {
            new_arr->put(i, old_arr->get(i));
        }
        circular_array* raw = new_arr.get();
        arrays.push_back(std::move(new_arr));
        array.store(raw, std::memory_order_release);
        return raw;
    }

    void push(T item) {
        int64_t b = bottom.value.load(std::memory_order_relaxed);
        int64_t t = top.value.load(std::memory_order_acquire);
        circular_array* a = array.load(std::memory_order_relaxed);

        if (b - t >= static_cast<int64_t>(a->capacity)) {
            a = grow(a, t, b);
        }

        a->put(b, new T(std::move(item)));
        bottom.value.store(b + 1, std::memory_order_release);
    }

    std::optional<T> try_pop() {
        int64_t b = bottom.value.load(std::memory_order_relaxed) - 1;
        circular_array* a = array.load(std::memory_order_relaxed);
        bottom.value.store(b, std::memory_order_relaxed);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t t = top.value.load(std::memory_order_relaxed);

        if (t <= b) {
            // Non-empty queue
            T* item = a->get(b);
            if (t == b) {
                // Last item - potential race with steal
                if (!top.value.compare_exchange_strong(
                        t, t + 1, std::memory_order_seq_cst,
                        std::memory_order_relaxed)) {
                    // Lost race
                    bottom.value.store(b + 1, std::memory_order_relaxed);
                    return std::nullopt;
                }
                bottom.value.store(b + 1, std::memory_order_relaxed);
            }
            T result = std::move(*item);
            delete item;
            return result;
        } else {
            // Empty queue
            bottom.value.store(b + 1, std::memory_order_relaxed);
            return std::nullopt;
        }
    }

    std::optional<T> try_steal() {
        int64_t t = top.value.load(std::memory_order_acquire);
        std::atomic_thread_fence(std::memory_order_seq_cst);
        int64_t b = bottom.value.load(std::memory_order_acquire);

        if (t < b) {
            circular_array* a = array.load(std::memory_order_acquire);
            T* item = a->get(t);
            if (!top.value.compare_exchange_strong(
                    t, t + 1, std::memory_order_seq_cst,
                    std::memory_order_relaxed)) {
                // Lost race
                return std::nullopt;
            }
            T result = std::move(*item);
            delete item;
            return result;
        }
        return std::nullopt;
    }

    bool is_empty() const {
        int64_t b = bottom.value.load(std::memory_order_relaxed);
        int64_t t = top.value.load(std::memory_order_relaxed);
        return b <= t;
    }

    size_t approx_size() const {
        int64_t b = bottom.value.load(std::memory_order_relaxed);
        int64_t t = top.value.load(std::memory_order_relaxed);
        return b > t ? static_cast<size_t>(b - t) : 0;
    }
};

template <concepts::Queueable T>
work_stealing_queue<T>::work_stealing_queue(size_t capacity)
    : impl_(std::make_unique<impl>(capacity)) {}

template <concepts::Queueable T>
work_stealing_queue<T>::~work_stealing_queue() = default;

template <concepts::Queueable T>
void work_stealing_queue<T>::push(T item) {
    impl_->push(std::move(item));
}

template <concepts::Queueable T>
std::optional<T> work_stealing_queue<T>::pop() noexcept {
    return impl_->try_pop();
}

template <concepts::Queueable T>
std::optional<T> work_stealing_queue<T>::steal() noexcept {
    return impl_->try_steal();
}

template <concepts::Queueable T>
bool work_stealing_queue<T>::empty() const noexcept {
    return impl_->is_empty();
}

template <concepts::Queueable T>
size_t work_stealing_queue<T>::size() const noexcept {
    return impl_->approx_size();
}

// Explicit instantiations for common types
template class work_stealing_queue<std::function<void()>>;

}  // namespace pacs::bridge::performance
