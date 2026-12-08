#pragma once
#include <memory>
#include <memory_resource>
#include <type_traits>

namespace itch::book::v3 {

// 单写者的定长订单槽。各股票共享一池；仅用尽已有槽时才向上游申请新块。
template<class Node>
class NodePool {
    union Slot {
        Node node;
        Slot* next;
        Slot() noexcept {}
    };
    static constexpr unsigned block_size = 1024;
    struct Block {
        Block* previous;
        Slot slots[block_size];
        explicit Block(Block* prev) : previous(prev) {}
    };
    static_assert(std::is_nothrow_default_constructible_v<Node> &&
                  std::is_trivially_destructible_v<Node>);
    std::pmr::polymorphic_allocator<Block> blocks_;
    Block* current_{};
    Slot* free_{};
    unsigned used_ = block_size;

public:
    explicit NodePool(std::pmr::memory_resource* r) : blocks_(r) {}
    NodePool(const NodePool&) = delete;
    ~NodePool() {
        while (current_) {
            auto* previous = current_->previous;
            blocks_.delete_object(current_);
            current_ = previous;
        }
    }
    auto* resource() const { return blocks_.resource(); }
    Node* create() {
        Slot* slot = free_;
        if (slot) free_ = slot->next;
        else {
            if (used_ == block_size) [[unlikely]] {
                current_ = blocks_.template new_object<Block>(current_);
                used_ = 0;
            }
            slot = &current_->slots[used_++];
        }
        return std::construct_at(&slot->node);
    }
    void destroy(Node* n) noexcept {
        std::destroy_at(n);
        auto* slot = reinterpret_cast<Slot*>(n);
        slot->next = free_;
        free_ = slot;
    }
};
} // namespace itch::book::v3
