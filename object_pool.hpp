#pragma once

#include <cstddef>
#include <vector>

namespace lob {

// Fixed-capacity pool. All memory is allocated once in the constructor,
// so acquire()/release() never touch the heap on the hot path.
// The free list is a LIFO stack: recently freed objects are reused first,
// which keeps them warm in cache.
template <typename T>
class ObjectPool {
public:
    explicit ObjectPool(std::size_t capacity) : storage_(capacity) {
        free_.reserve(capacity);
        for (std::size_t i = capacity; i-- > 0;) {
            free_.push_back(&storage_[i]);
        }
    }

    ObjectPool(const ObjectPool&) = delete;
    ObjectPool& operator=(const ObjectPool&) = delete;

    T* acquire() {
        if (free_.empty()) return nullptr;
        T* p = free_.back();
        free_.pop_back();
        return p;
    }

    void release(T* p) { free_.push_back(p); }

    std::size_t capacity() const { return storage_.size(); }
    std::size_t available() const { return free_.size(); }
    std::size_t inUse() const { return storage_.size() - free_.size(); }

private:
    std::vector<T>  storage_;
    std::vector<T*> free_;
};

}  // namespace lob
