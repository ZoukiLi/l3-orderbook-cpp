#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace util {

// 固定容量的对象池。同一个池由调用方保证单线程访问。
template <class T>
class MemPool {
    // optional 把对象的存储和占用状态放在一个槽里。空槽尚未构造 T。
    using Slot = std::optional<T>;

public:
    // 启动时一次建好连续的槽位，之后容量固定。
    explicit MemPool(std::size_t capacity) : slots_(capacity) {}

    // 借出的指针始终归原来的池管理。
    MemPool(const MemPool&) = delete;
    MemPool& operator=(const MemPool&) = delete;
    MemPool(MemPool&&) = delete;
    MemPool& operator=(MemPool&&) = delete;

    // 从游标开始找空槽，检查一圈都没有空位就返回 nullptr。
    template <class... Args>
    [[nodiscard]] T* allocate(Args&&... args) {
        for (std::size_t checked = 0; checked < slots_.size(); ++checked) {
            auto& slot = slots_[next_index_];
            // 下次从后一格继续，走到数组末尾就绕回 0。
            if (++next_index_ == slots_.size()) {
                next_index_ = 0;
            }
            if (!slot.has_value()) {
                // 在已有槽位原地构造 T，把调用方的参数传给构造函数。
                return std::addressof(slot.emplace(std::forward<Args>(args)...));
            }
        }
        return nullptr;
    }

    // 归还当前借出的对象。nullptr 或不匹配的指针返回 false。
    bool deallocate(T* object) noexcept {
        if (object == nullptr || slots_.empty()) {
            return false;
        }

        // 在本项目的 Linux 环境用整数地址计算偏移，除以槽大小得到下标。
        const auto first = reinterpret_cast<std::uintptr_t>(slots_.data());
        const auto address = reinterpret_cast<std::uintptr_t>(object);
        if (address < first) {
            return false;
        }
        const auto index = (address - first) / sizeof(Slot);
        if (index >= slots_.size()) {
            return false;
        }

        // 落在某个槽里还不够，指针必须正好指向槽内当前的对象。
        auto& slot = slots_[index];
        if (!slot.has_value() || std::addressof(*slot) != object) {
            return false;
        }

        // 析构 T 并让槽重新可用，vector 继续保留这块空间。
        slot.reset();
        return true;
    }

private:
    std::vector<Slot> slots_;
    std::size_t next_index_ = 0;  // 下一次搜索的起点。
};

}  // namespace util
