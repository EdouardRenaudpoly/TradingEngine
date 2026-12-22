#pragma once
#include <array>
#include <atomic>
#include <concepts>
#include <cstddef>

template<typename T>
concept PoolAllocatable = requires(T t) {
    { t.next_free_idx } -> std::convertible_to<uint32_t&>;
};

// Lock-free free list over a fixed array. The head is an {epoch, index} pair so that
// a CAS fails if the slot was popped and pushed back in between (ABA).
template<typename T, std::size_t Capacity>
    requires PoolAllocatable<T>
class MemoryPoolVersioned {
public:
    struct TaggedPtr {
        uint32_t epoch : 16;
        uint32_t idx : 16;

        bool operator==(const TaggedPtr& other) const noexcept {
            return epoch == other.epoch && idx == other.idx;
        }
    };

    static constexpr uint32_t EMPTY = (1u << 16) - 1;
    static_assert(Capacity < 65536, "Capacity must be less than 65536 to fit in 16-bit index");

    MemoryPoolVersioned() noexcept {
        for (std::size_t i = 0; i + 1 < Capacity; ++i) {
            storage_[i].next_free_idx = i + 1;
        }
        storage_[Capacity - 1].next_free_idx = EMPTY;
        head_.store({0, 0}, std::memory_order_relaxed);
    }

    T* allocate() noexcept {
        TaggedPtr old = head_.load(std::memory_order_acquire);

        while (old.idx != EMPTY) [[likely]] {
            T* node = &storage_[old.idx];
            uint32_t next_idx = node->next_free_idx;
            TaggedPtr new_head{(uint16_t)(old.epoch + 1), (uint16_t)next_idx};

            if (head_.compare_exchange_weak(old, new_head,
                    std::memory_order_release,
                    std::memory_order_acquire)) {
                return node;
            }
        }
        return nullptr;
    }

    void deallocate(T* node) noexcept {
        uint32_t idx = node - &storage_[0];
        TaggedPtr old = head_.load(std::memory_order_relaxed);

        while (true) {
            node->next_free_idx = old.idx;
            if (head_.compare_exchange_weak(old,
                    {(uint16_t)(old.epoch + 1), (uint16_t)idx},
                    std::memory_order_release,
                    std::memory_order_relaxed))
                break;
        }
    }

    static constexpr std::size_t capacity() noexcept { return Capacity; }

    T* storage_base() noexcept { return &storage_[0]; }

private:
    alignas(64) std::atomic<TaggedPtr> head_;
    alignas(64) std::array<T, Capacity> storage_;
};
