#pragma once

#include "../../../itch/itch_input.hpp"
#include "../book_resources.hpp"
#include <bitset>
#include <concepts>
#include <memory>
#include <memory_resource>
#include <string>
#include <utility>
#include <vector>

namespace itch::market::v1 {

// 一个实例对应一个交易日。空关注列表订阅全市场，单线程按输入顺序更新。
template<class Book>
class MarketBooks {
public:
    explicit MarketBooks(std::vector<std::string> symbols = {},
                         std::pmr::memory_resource* node_resource = nullptr)
        : all_(symbols.empty()), pending_(std::move(symbols)),
          resources_(node_resource), books_(65536) {}

    // R 消息把代码翻译为当日 locate；订单更新只检查整数索引。
    std::optional<std::uint16_t> select(fast::Bytes frame) {
        const auto kind = fast::message_type(frame);
        const auto locate = fast::stock_locate(frame);
        if (kind == 'R' && !pending_.empty()) {
            if (std::erase(pending_, fast::directory_symbol(frame))) selected_.set(locate);
        }
        if (!fast::is_book_type(kind) || (!all_ && !selected_[locate])) return {};
        return locate;
    }

    // 已选择的消息交给对应的单票簿。首次新增成功后才登记这本簿。
    Book& apply(std::uint16_t locate, const fast::Event& e) {
        auto& book = books_[locate];
        if (!book) {
            if (e.kind != 'A' && e.kind != 'F') throw std::out_of_range("no book for order");
            auto first = make_book();
            first->add(e.id, e.side, e.price, e.shares);
            book = std::move(first);
            ++count_;
        } else {
            switch (e.kind) {
            case 'A': case 'F': book->add(e.id, e.side, e.price, e.shares); break;
            case 'E': case 'C': case 'X': book->reduce(e.id, e.shares); break;
            case 'D': book->erase(e.id); break;
            case 'U': book->replace(e.id, e.new_id, e.price, e.shares); break;
            default: throw std::invalid_argument("expected order event");
            }
        }
        return *book;
    }

    Book& apply_frame(std::uint16_t locate, fast::Bytes frame) {
        fast::Event e;
        fast::decode_into(frame, e);
        return apply(locate, e);
    }

    const Book* book(std::uint16_t locate) const { return books_[locate].get(); }
    std::size_t book_count() const { return count_; }
    void check_subscription() const {
        if (!pending_.empty()) throw std::runtime_error("missing stock directory: " + pending_.front());
    }

private:
    std::unique_ptr<Book> make_book() {
        if constexpr (std::constructible_from<Book, decltype(resources_.get())>)
            return std::make_unique<Book>(resources_.get());
        else
            return std::make_unique<Book>();
    }

    bool all_;
    std::vector<std::string> pending_;
    std::bitset<65536> selected_;
    BookResources<Book> resources_;
    std::vector<std::unique_ptr<Book>> books_;
    std::size_t count_ = 0;
};

} // namespace itch::market::v1
