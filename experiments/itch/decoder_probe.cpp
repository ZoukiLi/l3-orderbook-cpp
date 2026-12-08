#include "../../itch/itch_input.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

using namespace itch::fast;

struct Result {
    std::uint64_t frames{}, updates{}, checksum{};
    bool operator==(const Result&) const = default;
};

// 给 objdump 留下四个独立入口。校验和读取所有业务字段，避免只比较被编译器删掉的工作。
template<bool Simd, bool Hints>
[[gnu::noinline]] Result probe(Bytes file, std::uint16_t locate) {
    Result result;
    walk_frames(file, [&](Bytes frame) {
        ++result.frames;
        decode<Simd,Hints>(frame, locate, [&](const Event& e) {
            ++result.updates;
            result.checksum += (e.id ^ e.new_id ^ e.match_id) + e.price + e.shares +
                               e.side + e.kind + e.printable;
        });
    });
    return result;
}

int main(int argc, char** argv) {
    if (argc != 5) {
        std::cerr << "usage: decoder_probe FILE SYMBOL ROUNDS FRAMES_PER_TRIAL\n";
        return 2;
    }
    try {
        std::ifstream stream(argv[1], std::ios::binary);
        std::vector<std::byte> storage(std::filesystem::file_size(argv[1]));
        if (!stream.read(reinterpret_cast<char*>(storage.data()), storage.size()))
            throw std::runtime_error("cannot read input");
        const auto locate = find_locate(storage, argv[2]);
        if (!locate) throw std::runtime_error("missing stock directory");
        const auto rounds = std::stoul(argv[3]);
        const auto minimum_frames = std::stoull(argv[4]);
        const auto control = probe<false,false>(storage, *locate);
        if (!control.updates || !rounds || !minimum_frames)
            throw std::runtime_error("benchmark requires positive counts");
        const auto passes = (minimum_frames - 1) / control.frames + 1;

        using Runner = Result (*)(Bytes, std::uint16_t);
        struct Arm { const char* name; Runner run; };
        std::array<Arm, 4> arms{{{"scalar",probe<false,false>},{"scalar_hint",probe<false,true>},
                                 {"shuffle",probe<true,false>},{"shuffle_hint",probe<true,true>}}};
        const std::size_t n = has_simd() ? arms.size() : 2;
        std::mt19937 random(42);
        std::cout << "round,arm,passes,frames_per_pass,target_updates,checksum,ns,ns_per_frame\n";
        for (unsigned round = 0; round <= rounds; ++round) {
            std::shuffle(arms.begin(), arms.begin() + n, random);
            for (std::size_t i = 0; i < n; ++i) {
                const auto start = std::chrono::steady_clock::now();
                std::uint64_t checksum = 0;
                for (std::uint64_t run = 0; run < passes; ++run) {
                    const auto result = arms[i].run(storage, *locate);
                    if (!(result == control)) throw std::runtime_error("decoder outputs differ");
                    checksum += result.checksum;
                }
                const auto elapsed = std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now() - start).count();
                // 第 0 轮仅预热，每个实际试次对应一行；分母含过滤掉的其他股票及管理消息。
                if (round) std::cout << round << ',' << arms[i].name << ',' << passes << ','
                                     << control.frames << ',' << control.updates << ',' << checksum
                                     << ',' << elapsed << ','
                                     << static_cast<double>(elapsed) / passes / control.frames << '\n';
            }
        }
    } catch (const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
}
