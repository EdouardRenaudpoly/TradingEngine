#pragma once
#include <array>
#include <cstddef>
#include <mutex>
#include <optional>

// Mutex-based queue — identical interface to SPSCQueue<T,Capacity>.
// Exists solely for the --benchmark-compare benchmark: demonstrates the cost
// of a mutex-protected ring buffer vs the lock-free acquire/release version.
template<typename T, std::size_t Capacity>
class MutexQueue {
    static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
    static constexpr std::size_t MASK = Capacity - 1;

public:
    bool push(const T& item) noexcept {
        std::lock_guard lk(mtx_);
        std::size_t next = (head_ + 1) & MASK;
        if (next == tail_) return false;
        buffer_[head_] = item;
        head_ = next;
        return true;
    }

    std::optional<T> pop() noexcept {
        std::lock_guard lk(mtx_);
        if (tail_ == head_) return std::nullopt;
        T item = buffer_[tail_];
        tail_ = (tail_ + 1) & MASK;
        return item;
    }

    bool empty() const noexcept {
        std::lock_guard lk(mtx_);
        return tail_ == head_;
    }

private:
    std::array<T, Capacity> buffer_{};
    std::size_t             head_{0};
    std::size_t             tail_{0};
    mutable std::mutex      mtx_;
};
