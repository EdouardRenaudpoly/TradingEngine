#pragma once
#include <array>
#include <cstddef>
#include <mutex>

// Mutex-based pool — demonstrates the cost of a kernel mutex vs a CAS-based Treiber stack.
// Uses index-based free-list (compatible with PoolAllocatable concept).
template<typename T, std::size_t Capacity>
class MutexPool {
public:
    static constexpr uint32_t EMPTY = 0xFFFFFFFFu;

    MutexPool() noexcept {
        for (std::size_t i = 0; i + 1 < Capacity; ++i)
            storage_[i].next_free_idx = i + 1;
        storage_[Capacity - 1].next_free_idx = EMPTY;
        head_idx_ = 0;
    }

    T* allocate() noexcept {
        std::lock_guard lk(mtx_);
        if (head_idx_ == EMPTY) return nullptr;
        T* node = &storage_[head_idx_];
        head_idx_ = node->next_free_idx;
        return node;
    }

    void deallocate(T* node) noexcept {
        std::lock_guard lk(mtx_);
        uint32_t idx = node - &storage_[0];
        node->next_free_idx = head_idx_;
        head_idx_ = idx;
    }

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    T* storage_base() noexcept { return &storage_[0]; }

private:
    std::array<T, Capacity> storage_;
    uint32_t   head_idx_{0};
    std::mutex mtx_;
};
