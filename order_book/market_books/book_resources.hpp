#pragma once
#include <memory_resource>
#include <type_traits>

namespace itch::market {
// 资源跟市场同寿命，晚于所有单票簿销毁。允许调用方提供底层内存来源。
template<class Book, class = void>
class BookResources {
    std::pmr::unsynchronized_pool_resource fallback_;
    std::pmr::memory_resource* resource_;
public:
    explicit BookResources(std::pmr::memory_resource* r = nullptr)
        : resource_(r ? r : &fallback_) {}
    auto& get() { return *resource_; }
};

template<class Book>
class BookResources<Book, std::void_t<typename Book::NodeStorage>> {
    typename Book::NodeStorage nodes_;
public:
    explicit BookResources(std::pmr::memory_resource* r = nullptr)
        : nodes_(r ? r : std::pmr::get_default_resource()) {}
    auto& get() { return nodes_; }
};
} // namespace itch::market
