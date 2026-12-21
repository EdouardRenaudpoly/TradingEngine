#pragma once
#include <array>
#include <cstddef>
#include <mutex>

// Mutex-based pool — identical interface to MemoryPool<T,Capacity>.
// Exists solely for the --benchmark-compare benchmark: demonstrates the cost
// of a kernel mutex vs a CAS-based Treiber stack on the allocation hot path.
template<typename T, std::size_t Capacity>
class MutexPool {
public:
    MutexPool() noexcept {
        for (std::size_t i = 0; i + 1 < Capacity; ++i)
            storage_[i].next = &storage_[i + 1];
        storage_[Capacity - 1].next = nullptr;
        head_ = &storage_[0];
    }

    T* allocate() noexcept {
        std::lock_guard lk(mtx_);
        T* node = head_;
        if (node) head_ = node->next;
        return node;
    }

    void deallocate(T* node) noexcept {
        std::lock_guard lk(mtx_);
        node->next = head_;
        head_ = node;
    }

    static constexpr std::size_t capacity() noexcept { return Capacity; }

private:
    std::array<T, Capacity> storage_;
    T*         head_{nullptr};
    std::mutex mtx_;
};
