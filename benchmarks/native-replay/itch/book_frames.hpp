#pragma once
#include "itch_input.hpp"
#include <array>

namespace itch::fast {
// Wire lengths exclude the BinaryFILE prefix. Unknown message types are skipped.
inline constexpr auto frame_format = [] {
    std::array<unsigned char,256> bytes{};
    constexpr std::pair<char,unsigned char> formats[] = {
        {'S',12},{'R',39},{'H',25},{'Y',20},{'L',26},{'V',35},{'W',12},{'K',28},{'J',35},{'h',21},
        {'A',36},{'F',40},{'E',31},{'C',36},{'X',23},{'D',19},{'U',35},
        {'P',44},{'Q',40},{'B',19},{'I',50},{'N',20},{'O',48}};
    for (auto [kind,n] : formats) {
        const bool order = kind=='A'||kind=='F'||kind=='E'||kind=='C'||kind=='X'||kind=='D'||kind=='U';
        bytes[static_cast<unsigned char>(kind)] = n | (order ? 128 : 0);
    }
    return bytes;
}();
template<class Visitor>
std::uint64_t visit_order_frames(Bytes file, Visitor&& visit) {
    std::uint64_t frames{};
    const std::byte* cursor=file.data();
    const std::byte* end=cursor+file.size();
    while (cursor!=end) {
        if (end-cursor<2) throw std::runtime_error("truncated frame prefix");
        const unsigned n=input_detail::be<std::uint16_t>(cursor);
        cursor+=2;
        if (!n || n>static_cast<std::size_t>(end-cursor)) throw std::runtime_error("truncated ITCH frame");
        const unsigned format=frame_format[std::to_integer<unsigned char>(*cursor)];
        if (format && (format&127)!=n) throw std::runtime_error("invalid ITCH message length");
        if (format&128) visit(cursor,input_detail::be<std::uint16_t>(cursor+1));
        cursor+=n;
        ++frames;
    }
    return frames;
}
}
