"""From llcpp-lab: python3 PATH/experiment.py FILE ITCH5_SOURCE [--cpu N]."""
import argparse
import csv
import os
from pathlib import Path
import shlex
import subprocess


def sub(text, old, new, count=1):
    if text.count(old) != count:
        raise ValueError(f"unexpected source at {old!r}")
    return text.replace(old, new)


def build(name, root, upstream, scratch, report):
    folder = scratch / name
    folder.mkdir(parents=True, exist_ok=True)
    bench = root / "order_book/benchmarks"
    v3 = root / "order_book/single_book/v3"
    driver = (bench/"common_replay.cpp").read_text()
    # 同一回放边界，额外记录本线程获得的 CPU 时间。计时器不进入逐笔循环。
    driver = sub(driver, "    const auto frames = itch::Parser(file.data(),file.size()).parse(run);",
                 "    timespec begin_cpu{}, end_cpu{};\n"
                 "    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &begin_cpu);\n"
                 "    const auto frames = itch::Parser(file.data(),file.size()).parse(run);")
    driver = sub(driver, "    if constexpr (mode == Mode::verify) run.checkpoint();",
                 "    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &end_cpu);\n"
                 "    const double cpu = (end_cpu.tv_sec-begin_cpu.tv_sec) + "
                 "(end_cpu.tv_nsec-begin_cpu.tv_nsec)*1e-9;\n"
                 "    if constexpr (mode == Mode::verify) run.checkpoint();")
    driver = sub(driver, "<< p50 << ',' << p99 << ',' << p999 << '\\n';",
                 "<< p50 << ',' << p99 << ',' << p999 << ',' << cpu << '\\n';")
    (folder/"driver.cpp").write_text(driver)
    libs = shlex.split(subprocess.check_output(["pkg-config","--libs","absl_flat_hash_map"],text=True))
    local = name.startswith("v3")
    cmd = ["clang++-20","-std=c++20","-O3","-g","-DNDEBUG","-fno-omit-frame-pointer","-mcx16",
           "-iquote",bench,"-iquote",v3,"-I",folder/"include","-I",upstream/"include","-I",root,
           folder/"driver.cpp"]
    if local:
        if name == "v3-slot":
            # 只在摘单时保存一次查到的格子，其他 add/reduce 路径沿用原源码。
            book = (v3/"order_book.hpp").read_text()
            window = (v3/"price_window.hpp").read_text()
            book = sub(book, "auto* l = &prices.live(n->order.price);",
                       "const Price price = n->order.price;\n"
                       "        const auto i = prices.slot_or_end(price);\n"
                       "        auto* l = &prices.live_at(i, price);")
            book = sub(book, "prices.release(n->order.price);", "prices.release_at(i, price);")
            window = sub(window, "    LevelData& live(Price p) {",
                "    Index slot_or_end(Price p) const { return inside(p) ? tick(p) - base_ : width_; }\n"
                "    LevelData& live_at(Index i, Price p) {\n"
                "        return i < width_ ? slots_[i] : overflow_.find(p)->second;\n    }\n"
                "    LevelData& live(Price p) {")
            window = sub(window, "void release(Price p) {\n        if (inside(p)) {\n            const auto i = tick(p) - base_;",
                         "void release(Price p) { release_at(slot_or_end(p), p); }\n"
                         "    void release_at(Index i, Price p) {\n        if (i < width_) {")
            (folder/"price_window.hpp").write_text(window)
            (folder/"order_book.hpp").write_text(book)
            (folder/"driver.cpp").write_text(sub(driver, '"../single_book/v3/order_book.hpp"', '"order_book.hpp"'))
    else:
        (folder/"include/itch").mkdir(parents=True, exist_ok=True)
        (folder/"src").mkdir(exist_ok=True)
        h, c = folder/"include/itch/order_book.hpp", folder/"src/order_book.cpp"
        h.write_text((upstream/"include/itch/order_book.hpp").read_text())
        c.write_text((upstream/"src/order_book.cpp").read_text())
        if name in ("up-hash","up-both"):
            patch = report.parent.parent/"2026-12-02/price-layout/hash.patch"
            subprocess.run(["patch","--quiet","-p1","-i",patch],cwd=folder,check=True)
        if name in ("up-pool","up-both"):
            # 沿用上游的 Order 类型；实际调用本项目的单线程 NodePool<Order>。
            header = sub(h.read_text(), '#include "itch/order_pool.hpp"',
                         '#include "itch/order_pool.hpp"\n#include "order_book/single_book/v3/node_pool.hpp"')
            h.write_text(sub(header, "OrderPool& pool", "itch::book::v3::NodePool<Order>& pool", 2))
            source = sub(c.read_text(),"OrderBook::OrderBook(OrderPool& pool",
                         "OrderBook::OrderBook(itch::book::v3::NodePool<Order>& pool")
            source = sub(source,"Order* order = ::new (pool_.allocate()) Order{",
                         "Order* order = pool_.create();\n  *order = Order{")
            c.write_text(sub(source,"pool_.release(", "pool_.destroy(",2))
            (folder/"driver.cpp").write_text(sub(driver,"using Pool = itch::OrderPool;",
                "struct Pool : itch::book::v3::NodePool<itch::Order> {\n"
                "    Pool() : NodePool(std::pmr::get_default_resource()) {}\n};"))
        cmd += ["-DCOMPARE_UPSTREAM",c,upstream/"src/order_pool.cpp"]
    subprocess.run([*cmd,*libs,"-latomic","-o",folder/"replay"],check=True)
    return folder/"replay", "linked" if local else "itch5"


def production_pairs(root, data, output):
    # 使用上次发布构建的同一对二进制，不插入线程计时。紧邻 A/B 并交换先后。
    build_dir = root/"build/ob-common"
    groups = [("v3","common_replay","linked"),("itch5","upstream_replay","itch5")]
    with (output/"production-pairs.csv").open("w",newline="") as f:
        wr = csv.writer(f)
        wr.writerow("round position variant wall_s frames updates books live hash depth_hash checkpoints recenters rss_kib p50 p99 p999".split())
        for rep in range(4):
            for pos,(name,exe,book) in enumerate(groups[::1 if rep % 2 == 0 else -1],1):
                row = subprocess.check_output([build_dir/exe,data,book,"1024","apply","all"],text=True).strip().split(",")
                if row[1:5]!=["29156757","26748132","7380","0"] or row[8]!="23457":
                    raise ValueError((name,row))
                wr.writerow([rep+1,pos,name,*row])
                f.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file",type=Path)
    parser.add_argument("upstream",type=Path)
    parser.add_argument("--cpu",type=int,default=10)
    parser.add_argument("--output",type=Path)
    parser.add_argument("--production-only",action="store_true")
    args = parser.parse_args()
    root = Path.cwd()
    report = Path(__file__).resolve().parent
    scratch = root/"build/ob-common/probe-apply"
    output = args.output or scratch
    output.mkdir(parents=True,exist_ok=True)
    if args.production_only:
        os.sched_setaffinity(0,{args.cpu})
        production_pairs(root,args.file.resolve(),output)
        return
    variants = ["itch5","up-hash","v3","up-pool","v3-slot","up-both"]
    bins = {name:build(name,root,args.upstream.resolve(),scratch,report) for name in variants}
    os.sched_setaffinity(0,{args.cpu})
    with (output/"runs.csv").open("w",newline="") as stream:
        wr = csv.writer(stream)
        wr.writerow("round position variant mode wall_s frames updates books live hash depth_hash checkpoints recenters rss_kib p50 p99 p999 thread_cpu_s".split())
        def run(rep,pos,name,mode):
            binary,book = bins[name]
            row = subprocess.check_output([binary,args.file.resolve(),book,"1024",mode,"all"],text=True).strip().split(",")
            if len(row)!=14 or row[1:5]!=["29156757","26748132","7380","0"] or row[8]!="23457":
                raise ValueError((name,row))
            if mode=="verify" and row[5:8]!=["76043528577045502","93666731741111123","5"]:
                raise ValueError((name,row))
            wr.writerow([rep,pos,name,mode,*row])
            stream.flush()
        for pos,name in enumerate(variants,1):
            run(0,pos,name,"verify")
        # 平衡的六组交叉顺序；六个位置各占一次，前一场是哪一组也轮换。
        for rep in range(6):
            for pos,offset in enumerate([0,1,5,2,4,3],1):
                run(rep+1,pos,variants[(offset+rep)%6],"apply")
            print("completed round",rep+1,flush=True)


if __name__ == "__main__":
    main()
