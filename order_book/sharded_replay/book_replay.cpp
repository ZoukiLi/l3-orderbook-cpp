// 固定同一份 v2 簿和输入，只替换订单节点的 memory_resource。
#include "../../util/memory/shared_order_pool.hpp"
#include "../../util/memory/union_mem_pool_hand.hpp"
#include "../market_books/v1/market_books.hpp"
#include "../single_book/v2/order_book.hpp"
#include "../../itch/mapped_file.hpp"
#include <algorithm>
#include <barrier>
#include <chrono>
#include <cstring>
#include <ctime>
#include <dlfcn.h>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <numeric>
#include <pthread.h>
#include <sstream>
#include <sys/resource.h>
#include <thread>

namespace fs = std::filesystem;
using Book = itch::book::v2::OrderBook;
using Market = itch::market::v1::MarketBooks<Book>;
using Bytes = itch::fast::Bytes;
using Clock = std::chrono::steady_clock;
using Resource = std::pmr::memory_resource;
using U64 = std::uint64_t;
constexpr unsigned epoch_size = 32768;
struct alignas(Book::node_alignment) Cell {
    std::byte bytes[Book::node_bytes];
    Cell() noexcept {} // 由订单簿在这块存储上构造真实 Node。
};
using SharedPool = pool_lab::OrderPool<Cell>;

U64 quote(const std::optional<itch::Level>& x) {
    return x ? U64(x->price) * 2654435761u ^ x->shares : 0;
}
U64 bbo(const Book& book) {
    auto q = book.best();
    return quote(q.bid) + 7 * quote(q.ask);
}
// 在独立的诊断回放中遍历价档和全部 FIFO，包含每日清空前的簿。
U64 snapshot(const Market& market, unsigned shard, unsigned n) {
    U64 hash = 0;
    auto add = [&](U64 x) { hash = (hash ^ x) * 1099511628211ull; };
    for (unsigned s = shard; s < 65536; s += n) {
        auto* book = market.book(s);
        if (!book) continue;
        add(s); add(book->size());
        for (char side : {'B', 'S'}) {
            add(side);
            for (auto level : book->levels(side)) {
                add(level.price); add(level.shares);
                for (const auto& o : book->orders_at(side, level.price)) {
                    add(o.id); add(o.shares); add(o.arrival);
                }
            }
        }
    }
    return hash;
}
struct ShardStats {
    U64 updates{}, allocs{}, frees{}, replaces{}, live{}, peak{}, block_peak{}, digest{}, snapshots{};
};
struct Meta {
    unsigned n{};
    U64 frames{}, updates{}, peak{}, upper{}, digest{};
    std::vector<ShardStats> shards;
};
fs::path part(const fs::path& dir, unsigned i) { return dir / ("shard-" + std::to_string(i) + ".bin"); }
void prepare(const char* file, const fs::path& dir, unsigned n) {
    fs::create_directories(dir);
    itch::fast::MappedFile feed(file);
    Market market;
    std::vector<std::ofstream> files(n);
    std::vector<std::vector<std::byte>> blocks(n);
    for (unsigned i = 0; i < n; ++i) {
        files[i].exceptions(std::ios::badbit | std::ios::failbit);
        files[i].open(part(dir,i), std::ios::binary);
    }
    Meta m{n, 0, 0, 0, 0, 0, std::vector<ShardStats>(n)};
    U64 live = 0, epoch = 0;
    auto flush = [&] {
        ++epoch;
        U64 upper = 0;
        for (unsigned i = 0; i < n; ++i) {
            auto& buf = blocks[i];
            const std::uint32_t len = buf.size();
            files[i].write(reinterpret_cast<const char*>(&len), sizeof(len));
            if (len) files[i].write(reinterpret_cast<const char*>(buf.data()), len);
            buf.clear();
            auto& s = m.shards[i];
            upper += s.block_peak;
            s.block_peak = s.live;
            if (epoch % 128 == 0) s.snapshots = s.snapshots * 31 + snapshot(market, i, n);
        }
        m.upper = std::max(m.upper, upper);
    };
    itch::fast::walk_frames(feed.bytes(), [&](Bytes f) {
        ++m.frames;
        auto locate = market.select(f);
        if (!locate) return;
        unsigned i = *locate % n;
        auto& s = m.shards[i];
        const auto* prev = market.book(*locate);
        auto before = prev ? prev->size() : 0;
        const Book& book = market.apply_frame(*locate, f);
        if (book.size() > before) { ++s.allocs; ++s.live; ++live; }
        if (book.size() < before) { ++s.frees; --s.live; --live; }
        if (itch::fast::message_type(f) == 'U') ++s.replaces;
        s.peak = std::max(s.peak, s.live);
        s.block_peak = std::max(s.block_peak, s.live);
        m.peak = std::max(m.peak, live);
        auto value = bbo(book);
        m.digest = m.digest * 31 + value;
        s.digest = s.digest * 31 + value;
        ++s.updates;
        auto& buf = blocks[i];
        buf.insert(buf.end(), f.data() - 2, f.data() + f.size());
        if (++m.updates % epoch_size == 0) flush();
    });
    if (m.updates % epoch_size) flush();
    std::ofstream meta(dir / "meta.txt");
    meta.exceptions(std::ios::badbit | std::ios::failbit);
    meta << n << ' ' << m.frames << ' ' << m.updates << ' ' << m.peak << ' ' << m.upper << ' ' << m.digest << '\n';
    for (unsigned i = 0; i < n; ++i) {
        files[i].close();
        const auto& s = m.shards[i];
        meta << s.updates << ' ' << s.allocs << ' ' << s.frees << ' ' << s.replaces << ' '
             << s.live << ' ' << s.peak << ' ' << s.digest << ' ' << s.snapshots * 31 + snapshot(market,i,n) << '\n';
    }
}
Meta load_meta(const fs::path& dir) {
    Meta m;
    std::ifstream in(dir / "meta.txt");
    in.exceptions(std::ios::failbit | std::ios::badbit);
    in >> m.n >> m.frames >> m.updates >> m.peak >> m.upper >> m.digest;
    if (!m.n || m.n > 64) throw std::runtime_error("invalid shard count");
    m.shards.resize(m.n);
    for (auto& s : m.shards)
        in >> s.updates >> s.allocs >> s.frees >> s.replaces >> s.live >> s.peak >> s.digest >> s.snapshots;
    return m;
}

// 两种专用池都给同一个 PMR Node 提供原始存储，价档和 ID 表仍由原版 v2 管理。
class NodeResource : public Resource {
protected:
    static void check(std::size_t bytes, std::size_t alignment) {
        if (bytes != sizeof(Cell) || alignment != alignof(Cell)) throw std::bad_alloc();
    }
    bool do_is_equal(const Resource& r) const noexcept override { return this == &r; }
};
class PrivateResource final : public NodeResource {
    util_hand::UnionMemPoolByHand<Cell> pool_;
public:
    explicit PrivateResource(std::size_t cap) : pool_(cap) {}
private:
    void* do_allocate(std::size_t b, std::size_t a) override {
        check(b,a);
        auto* cell = pool_.allocate();
        if (!cell) throw std::bad_alloc();
        return cell;
    }
    void do_deallocate(void* p, std::size_t, std::size_t) override { pool_.deallocate(std::launder(static_cast<Cell*>(p))); }
};
class SharedResource final : public NodeResource {
    SharedPool::Local local_;
public:
    explicit SharedResource(SharedPool& p) : local_(p) {}
private:
    void* do_allocate(std::size_t b, std::size_t a) override {
        check(b,a);
        auto* cell = local_.try_create();
        if (!cell) throw std::bad_alloc();
        return cell;
    }
    void do_deallocate(void* p, std::size_t, std::size_t) override { local_.destroy(std::launder(static_cast<Cell*>(p))); }
};
class Upstream final : public Resource {
public:
    std::size_t held{}, peak{}, calls{};
private:
    void* do_allocate(std::size_t b,std::size_t a) override {
        auto* p = std::pmr::new_delete_resource()->allocate(b,a);
        held += b; peak = std::max(peak,held); ++calls;
        return p;
    }
    void do_deallocate(void* p,std::size_t b,std::size_t a) override {
        held -= b; std::pmr::new_delete_resource()->deallocate(p,b,a);
    }
    bool do_is_equal(const Resource& r) const noexcept override { return this == &r; }
};
// 同一个 Google 进程内只替换 Node 的 malloc/free，用于隔离全局预加载的影响。
class DirectC final : public NodeResource {
    void* (*alloc_)(std::size_t);
    void (*free_)(void*);
public:
    explicit DirectC(void* lib) : alloc_(reinterpret_cast<decltype(alloc_)>(dlsym(lib,"malloc"))),
                                  free_(reinterpret_cast<decltype(free_)>(dlsym(lib,"free"))) {
        if (!alloc_ || !free_) throw std::runtime_error("missing C allocator symbols");
    }
    const char* provider() const {
        Dl_info info{};
        if (!dladdr(reinterpret_cast<void*>(alloc_), &info)) throw std::runtime_error("missing provider");
        return info.dli_fname;
    }
private:
    void* do_allocate(std::size_t b,std::size_t a) override {
        check(b,a);
        if (void* p = alloc_(b)) return p;
        throw std::bad_alloc();
    }
    void do_deallocate(void* p,std::size_t,std::size_t) override { free_(p); }
};

struct Result {
    U64 updates{}, digest{}, snapshots{}, chunks{}, end_live{}, books{}, private_slots{}, upstream_bytes{}, upstream_calls{};
    U64 cpu_ns{};
    Clock::time_point start, stop;
    std::vector<unsigned> add_ns, del_ns;
    std::exception_ptr error;
};
U64 thread_cpu_ns() {
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t)) throw std::runtime_error("thread clock");
    return U64(t.tv_sec)*1'000'000'000+t.tv_nsec;
}
double p99(std::vector<unsigned>& v) {
    if (v.empty()) return 0;
    auto it = v.begin() + (v.size()-1)*99/100;
    std::nth_element(v.begin(),it,v.end());
    return *it;
}
void run(const fs::path& dir, const std::string& mode, bool audit) {
    const auto m = load_meta(dir);
    auto probe = reinterpret_cast<bool(*)()>(dlsym(RTLD_DEFAULT,"pool_percpu"));
    const bool tc = mode == "google" || mode == "node-libc" || mode == "node-google";
    if (tc != bool(probe) || (tc && !probe())) throw std::runtime_error("unexpected Google allocator mode");
    void* libc = dlopen("libc.so.6", RTLD_NOW | RTLD_LOCAL);
    if (!libc) throw std::runtime_error("missing libc");
    DirectC node_c(mode == "node-libc" ? libc : RTLD_DEFAULT);
    if ((mode == "node-libc" && !std::strstr(node_c.provider(),"libc.so")) ||
        (mode == "node-google" && !std::strstr(node_c.provider(),"libpool_google")))
        throw std::runtime_error("unexpected node allocator");
    const auto shared_cap = ((m.upper + 63)/64)*64 + 128*m.n;
    std::unique_ptr<SharedPool> shared;
    if (mode == "shared") shared = std::make_unique<SharedPool>(shared_cap);
    const auto max_peak = std::max_element(m.shards.begin(),m.shards.end(),
        [](auto& a,auto& b){ return a.peak < b.peak; })->peak;
    cpu_set_t mask;
    if (sched_getaffinity(0,sizeof(mask),&mask)) throw std::runtime_error("affinity");
    std::vector<int> cpus;
    for (int i=0;i<CPU_SETSIZE;++i) if (CPU_ISSET(i,&mask)) cpus.push_back(i);
    if (cpus.size()<m.n) throw std::runtime_error("insufficient CPUs");
    std::vector<Result> results(m.n);
    std::barrier phase(m.n);
    std::vector<std::thread> workers;
    for (unsigned i=0;i<m.n;++i) workers.emplace_back([&,i] {
        auto& r = results[i];
        try {
            cpu_set_t one; CPU_ZERO(&one); CPU_SET(cpus[i],&one);
            if (pthread_setaffinity_np(pthread_self(),sizeof(one),&one)) throw std::runtime_error("pin");
            const auto& ref = m.shards[i];
            Upstream upstream;
            std::unique_ptr<Resource> owned;
            Resource* memory = std::pmr::new_delete_resource();
            if (mode == "private" || mode == "uniform") {
                r.private_slots = std::max<U64>(1, mode == "private" ? ref.peak : max_peak);
                owned = std::make_unique<PrivateResource>(r.private_slots);
            } else if (mode == "pmr") owned = std::make_unique<std::pmr::unsynchronized_pool_resource>(&upstream);
            else if (shared) owned = std::make_unique<SharedResource>(*shared);
            else if (mode == "node-libc" || mode == "node-google") memory = &node_c;
            else if (mode != "new" && mode != "google") throw std::runtime_error("unknown mode");
            Market market({},owned ? owned.get() : memory);
            std::ifstream in(part(dir,i),std::ios::binary);
            if (!in) throw std::runtime_error("missing partition");
            std::vector<std::byte> buf;
            U64 adds=0, deletes=0;
            phase.arrive_and_wait();
            r.start=Clock::now();
            const auto cpu_start=thread_cpu_ns();
            for (;;) {
                std::uint32_t len{};
                in.read(reinterpret_cast<char*>(&len),sizeof(len));
                if (in.eof() && in.gcount()==0) break;
                if (!in || len > epoch_size*128) throw std::runtime_error("bad block header");
                buf.resize(len);
                if (len && !in.read(reinterpret_cast<char*>(buf.data()),len)) throw std::runtime_error("short block");
                auto apply = [&]<bool Sample>(Bytes f) {
                    const auto locate = itch::fast::stock_locate(f);
                    std::vector<unsigned>* times=nullptr;
                    Clock::time_point t;
                    if constexpr (Sample) {
                        auto kind=itch::fast::message_type(f);
                        if ((kind=='A'||kind=='F') && ++adds%128==0) times=&r.add_ns;
                        if (kind=='D' && ++deletes%128==0) times=&r.del_ns;
                        if (times) t=Clock::now();
                    }
                    auto value=bbo(market.apply_frame(locate,f));
                    if constexpr (Sample) if (times)
                        times->push_back(std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now()-t).count());
                    r.digest=r.digest*31+value; ++r.updates;
                };
                if (audit) itch::fast::walk_frames(buf,[&](Bytes f){apply.template operator()<true>(f);});
                else itch::fast::walk_frames(buf,[&](Bytes f){apply.template operator()<false>(f);});
                if (++r.chunks%128==0 && audit) r.snapshots=r.snapshots*31+snapshot(market,i,m.n);
                phase.arrive_and_wait();
            }
            r.stop=Clock::now();
            r.cpu_ns=thread_cpu_ns()-cpu_start;
            if (audit) r.snapshots=r.snapshots*31+snapshot(market,i,m.n);
            r.books=market.book_count();
            for (unsigned loc=i;loc<65536;loc+=m.n)
                if (auto* book=market.book(loc)) r.end_live+=book->size();
            if (r.updates!=ref.updates || r.digest!=ref.digest || r.end_live!=ref.live ||
                (audit && r.snapshots!=ref.snapshots)) throw std::runtime_error("reference mismatch");
            r.upstream_bytes=upstream.peak; r.upstream_calls=upstream.calls;
        } catch (...) { r.error=std::current_exception(); phase.arrive_and_drop(); }
    });
    for (auto& w:workers) w.join();
    std::vector<unsigned> add, del;
    auto begin=Clock::time_point::max(), end=Clock::time_point::min();
    U64 reserved=shared ? shared_cap : 0, upstream=0, calls=0, books=0, cpu=0;
    for (auto& r:results) {
        if (r.error) std::rethrow_exception(r.error);
        begin=std::min(begin,r.start); end=std::max(end,r.stop); books+=r.books;
        reserved+=r.private_slots; upstream+=r.upstream_bytes; calls+=r.upstream_calls;
        cpu+=r.cpu_ns;
        add.insert(add.end(),r.add_ns.begin(),r.add_ns.end()); del.insert(del.end(),r.del_ns.begin(),r.del_ns.end());
    }
    rusage usage{}; getrusage(RUSAGE_SELF,&usage);
    std::cout << "{\"mode\":\"" << mode << "\",\"updates\":" << m.updates << ",\"books\":" << books
              << ",\"seconds\":" << std::chrono::duration<double>(end-begin).count()
              << ",\"worker_cpu_ns_per_update\":" << double(cpu)/m.updates
              << ",\"node_bytes\":" << sizeof(Cell) << ",\"rss_kib\":" << usage.ru_maxrss
              << ",\"reserved\":" << reserved << ",\"carved\":" << (shared ? shared->carved_slots() : 0)
              << ",\"pmr_peak_bytes_sum\":" << upstream << ",\"pmr_chunk_calls\":" << calls
              << ",\"add_samples\":" << add.size() << ",\"del_samples\":" << del.size()
              << ",\"add_p99_ns\":" << p99(add) << ",\"del_p99_ns\":" << p99(del)
              << ",\"verified\":true}\n";
}
int main(int argc,char** argv) try {
    if (argc==5 && std::string_view(argv[1])=="prepare") {
        auto n=std::stoul(argv[4]);
        if (!n || n>64) throw std::invalid_argument("shards must be 1..64");
        prepare(argv[2],argv[3],n);
    } else if (argc==5 && std::string_view(argv[1])=="run" &&
               (std::string_view(argv[4])=="time" || std::string_view(argv[4])=="audit")) {
        run(argv[2],argv[3],std::string_view(argv[4])=="audit");
    } else throw std::invalid_argument("prepare FILE DIR N | run DIR MODE time|audit");
} catch(const std::exception& e) { std::cerr << e.what() << '\n'; return 1; }
