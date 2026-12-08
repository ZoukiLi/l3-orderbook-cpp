"""Replay one instrumented v3 binary. Run from llcpp-lab on Linux."""
import argparse
import csv
import os
from pathlib import Path
import shlex
import subprocess
import time


def build(repo, upstream):
    bench = repo / "order_book/benchmarks"
    build_dir = repo / "build/ob-common/run-order"
    build_dir.mkdir(parents=True, exist_ok=True)
    source = (bench / "common_replay.cpp").read_text()
    start = "    const auto start = Clock::now();\n    const auto frames = itch::Parser"
    end = "    if constexpr (mode == Mode::verify) run.checkpoint();"
    if source.count(start) != 1 or source.count(end) != 1:
        raise RuntimeError("check boundaries of measure()")
    source = source.replace(start, """    rusage before{}, after{};
    timespec cpu_begin{}, cpu_end{};
    const auto utc_begin = std::chrono::system_clock::now();
    getrusage(RUSAGE_THREAD, &before);
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_begin);
""" + start)
    source = source.replace(end, """    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cpu_end);
    getrusage(RUSAGE_THREAD, &after);
    const auto utc_end = std::chrono::system_clock::now();
    auto micros = [](auto time) {
        return std::chrono::duration_cast<std::chrono::microseconds>(time.time_since_epoch()).count();
    };
    const auto cpu_ns = (cpu_end.tv_sec-cpu_begin.tv_sec)*1000000000LL + cpu_end.tv_nsec-cpu_begin.tv_nsec;
    std::cerr << micros(utc_begin) << ',' << micros(utc_end) << ',' << cpu_ns << ','
              << after.ru_majflt-before.ru_majflt << ',' << after.ru_minflt-before.ru_minflt << ','
              << after.ru_nvcsw-before.ru_nvcsw << ',' << after.ru_nivcsw-before.ru_nivcsw << '\\n';
""" + end)
    driver = build_dir / "driver.cpp"
    driver.write_text(source)
    binary = build_dir / "replay"
    libs = shlex.split(subprocess.check_output(["pkg-config","--libs","absl_flat_hash_map"], text=True))
    subprocess.run(["clang++-20","-std=c++20","-O3","-g","-DNDEBUG","-fno-omit-frame-pointer",
                    "-mcx16","-iquote",bench,"-I",upstream / "include",driver,*libs,"-o",binary],
                   check=True)
    return binary


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("file", type=Path)
    parser.add_argument("upstream", type=Path)
    parser.add_argument("output", type=Path)
    parser.add_argument("--cpu", type=int, default=10)
    args = parser.parse_args()
    exe = build(Path.cwd(), args.upstream.resolve())
    os.sched_setaffinity(0, {args.cpu})
    cmd = [str(exe), str(args.file.resolve()), "linked", "1024"]
    verify = subprocess.run([*cmd, "verify", "all"], check=True, capture_output=True, text=True)
    if verify.stdout.strip().split(",")[5:8] != ["76043528577045502", "93666731741111123", "5"]:
        raise RuntimeError("verification digest mismatch")

    with args.output.open("w", newline="") as out:
        writer = csv.writer(out)
        writer.writerow("block position condition pause_s wall_s utc_start_us utc_end_us cpu_ns major_faults minor_faults voluntary_cs involuntary_cs frames updates books".split())
        # 同一程序和完整行情作为每组第一场，后两场交换立即执行和等待的顺序。
        for index, gaps in enumerate([(0,12),(12,0),(12,0),(0,12)],1):
            for pos, gap in enumerate((0,*gaps),1):
                if gap:
                    time.sleep(gap)
                result = subprocess.run([*cmd,"apply","all"],check=True,capture_output=True,text=True)
                row = result.stdout.strip().split(",")
                diag = result.stderr.strip().split(",")
                if row[1:5] != ["29156757","26748132","7380","0"] or len(diag) != 7:
                    raise ValueError((row,diag))
                condition = "lead" if pos == 1 else ("rest" if gap else "immediate")
                writer.writerow([index,pos,condition,gap,row[0],*diag,*row[1:4]])
                out.flush()
            print(f"completed block {index}", flush=True)


if __name__ == "__main__":
    main()
