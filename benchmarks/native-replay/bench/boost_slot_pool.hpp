#pragma once
#include <boost/pool/simple_segregated_storage.hpp>
#include <memory>
#include <memory_resource>

// Comparator for the lane-private, fixed-capacity Boost 1.83 configuration.
namespace bench {
template<class T> class BoostSlotPool {
    std::allocator<T> alloc_;
    const std::size_t count_;
    T* slots_;
    boost::simple_segregated_storage<std::size_t> free_;
public:
    explicit BoostSlotPool(std::size_t n): count_(n),slots_(alloc_.allocate(n)) {
        if (n) free_.add_block(slots_,n*sizeof(T),sizeof(T));
    }
    ~BoostSlotPool() { alloc_.deallocate(slots_,count_); }
    BoostSlotPool(const BoostSlotPool&)=delete;
    BoostSlotPool& operator=(const BoostSlotPool&)=delete;
    T* create() {
        if (free_.empty()) throw std::bad_alloc();
        return std::construct_at(static_cast<T*>(free_.malloc()));
    }
    void destroy(T* p) noexcept { std::destroy_at(p); free_.free(p); }
    auto* resource() const noexcept { return std::pmr::get_default_resource(); }
};
}
