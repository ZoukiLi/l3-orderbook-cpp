#pragma once
#include <chrono>
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <stdexcept>
namespace latency {
using Clock = std::chrono::steady_clock;
inline auto now() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
// One pseudorandom candidate byte per 2048 input bytes; messages are views into the same mapping.
struct Sample { std::int64_t sent{}, begin{}, end{}; std::uint16_t candidate{}; char type{}; };
inline std::unique_ptr<Sample[]> samples;
inline std::size_t blocks{};
inline const std::byte* base{};
inline void init(const std::byte* input, std::size_t bytes, std::uint64_t seed) {
    base=input; blocks=(bytes+2047)/2048; samples=std::make_unique<Sample[]>(blocks);
    for (std::size_t i=0;i<blocks;++i) {
        auto z=(seed+=0x9e3779b97f4a7c15ULL);
        z=(z^(z>>30))*0xbf58476d1ce4e5b9ULL;
        z=(z^(z>>27))*0x94d049bb133111ebULL;
        samples[i].candidate=(z^(z>>31))&2047;
    }
}
inline Sample* sample(const std::byte* p) {
    auto offset=static_cast<std::size_t>(p-base);
    auto& s=samples[offset>>11];
    return (offset&2047)==s.candidate ? &s : nullptr;
}
inline void route(const std::byte* p) { if (auto* s=sample(p)) s->sent=now(); }
inline void save(const char* path, bool direct) {
    auto* f=std::fopen(path,"w"); if (!f) throw std::runtime_error("opening samples");
    for (std::size_t i=0;i<blocks;++i) {
        auto& s=samples[i];
        if (!s.end && !s.sent) continue;
        if (!s.begin || s.end<s.begin || (!direct && (!s.sent || s.sent>s.begin)))
            throw std::logic_error("missing dispatch or route");
        std::fprintf(f,"%zu,%c,%lld,%lld\n",i*2048+s.candidate,s.type,
                     (long long)(s.end-s.begin),(long long)(s.end-(direct?s.begin:s.sent)));
    }
    if (std::fclose(f)) throw std::runtime_error("writing samples");
}
}
