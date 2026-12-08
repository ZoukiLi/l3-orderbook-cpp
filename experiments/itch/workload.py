"""生成可复现的合成 ITCH 流；也可从 Nasdaq 官方 gzip 的连续前缀提取真实股票。"""

import argparse
from collections import Counter
import hashlib
import itertools
import json
from pathlib import Path
import random
import struct
import zlib


SOURCE = "https://emi.nasdaq.com/ITCH/Nasdaq%20ITCH/01302019.NASDAQ_ITCH50.gz"


def frame(body):
    return struct.pack(">H", len(body)) + body


def header(kind, locate, ts):
    return kind.encode("ascii") + struct.pack(">HH", locate, 0) + ts.to_bytes(6, "big")


def directory(name, locate):
    # R 消息其余字段仅作目录元数据；与订单价格/数量无关。
    fields = struct.pack(">8sccIcc2scccccIc", name, b"Q", b"N", 100, b"N", b"C", b"  ",
                         b"P", b"N", b"N", b"1", b"N", 0, b"N")
    assert len(fields) == 28
    return frame(header("R", locate, 0) + fields)


def distribution(lo, hi, rng):
    # 两次抽样取较小值，使临近盘口的档位有较多订单，同时保留稀疏远端。
    return min(rng.randrange(lo, hi), rng.randrange(lo, hi))


def generate(args):
    if not (0 < args.events < 2**40 and 0 < args.live and 0 <= args.other_every):
        raise ValueError("events and live must be positive")
    rng = random.Random(args.seed)
    ids = itertools.count(1)
    active = []
    counts = Counter()
    peak = 0
    ts = 0
    with args.output.open("wb") as out:
        out.write(directory(b"AAPL    ", 14))
        if args.other_every:
            out.write(directory(b"MSFT    ", 991))
        for step in range(args.events):
            # 确保每次引用的订单都存活。开场建深度后随机成交、撤改，并限制最大存量。
            ts += 100
            if not active or (len(active) < args.live and
                              (step < args.live or rng.randrange(100) < 54)):
                kind = "F" if rng.randrange(16) == 0 else "A"
                oid = next(ids)
                side = b"B" if rng.getrandbits(1) else b"S"
                distance = distribution(0, 256, rng) * 100
                price = 1_620_000 - distance if side == b"B" else 1_620_100 + distance
                qty = rng.choice((10, 25, 50, 100, 200, 500))
                active.append((oid, side, price, qty))
                body = struct.pack(">QcI8sI", oid, side, qty, b"AAPL    ", price)
                if kind == "F":
                    body += b"TEST"
            else:
                index = rng.randrange(len(active))
                oid, side, price, qty = active[index]
                kind = rng.choices(("D", "E", "X", "U", "C"), weights=(40, 25, 15, 15, 5))[0]
                if kind == "U":
                    new_id = next(ids)
                    distance = distribution(0, 256, rng) * 100
                    price = 1_620_000 - distance if side == b"B" else 1_620_100 + distance
                    qty = rng.choice((25, 50, 100, 200))
                    body = struct.pack(">QQII", oid, new_id, qty, price)
                    active[index] = (new_id, side, price, qty)
                else:
                    removed = qty if kind == "D" or rng.getrandbits(1) else rng.randint(1, qty)
                    body = struct.pack(">Q", oid)
                    if kind != "D":
                        body += struct.pack(">I", removed)
                    if kind in ("E", "C"):
                        body += struct.pack(">Q", step + 1)
                    if kind == "C":
                        # C 的成交价可能不同于挂单价，扣量仍然针对旧订单。
                        body += struct.pack(">cI", b"Y", price + 100)
                    if qty == removed:
                        active[index] = active[-1]
                        active.pop()
                    else:
                        active[index] = (oid, side, price, qty - removed)
            out.write(frame(header(kind, 14, ts) + body))
            counts[kind] += 1
            peak = max(peak, len(active))
            if args.other_every and (step + 1) % args.other_every == 0:
                # 一对真实长度的异标的新增/删除，既可测试过滤，又能独立重放该股票。
                other_id = next(ids)
                out.write(frame(header("A", 991, ts + 1) +
                                struct.pack(">QcI8sI", other_id, b"B", 100, b"MSFT    ", 4_000_000)))
                out.write(frame(header("D", 991, ts + 2) + struct.pack(">Q", other_id)))
    report(args.output, {"source": "synthetic", "seed": args.seed, "peak_live": peak,
                         "aapl_counts": counts, "other_every": args.other_every})


def report(output, metadata):
    digest = hashlib.sha256()
    with output.open("rb") as stream:
        for chunk in iter(lambda: stream.read(1 << 20), b""):
            digest.update(chunk)
    metadata.update(bytes=output.stat().st_size, sha256=digest.hexdigest())
    output.with_suffix(".json").write_text(json.dumps(metadata, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(metadata, sort_keys=True))


def extract(args):
    # 可传单个 gzip 前缀，或按字节偏移排列、无重叠无空洞的多个 HTTP range。
    decomp = zlib.decompressobj(16 + zlib.MAX_WBITS)
    raw = bytearray()
    counts = Counter()
    locate = None
    compressed = 0
    all_frames = selected = 0
    prefix_hash = hashlib.sha256()
    wanted = args.symbol.encode("ascii").ljust(8, b" ")
    first_time = last_time = None
    with args.output.open("wb") as out:
        for part in args.parts:
            with part.open("rb") as stream:
                for chunk in iter(lambda: stream.read(1 << 18), b""):
                    compressed += len(chunk)
                    prefix_hash.update(chunk)
                    raw.extend(decomp.decompress(chunk))
                    p = 0
                    while p + 2 <= len(raw):
                        n = struct.unpack_from(">H", raw, p)[0]
                        end = p + 2 + n
                        if n < 11:
                            raise ValueError("invalid message length in source")
                        if end > len(raw):
                            break
                        start = p + 2
                        code = struct.unpack_from(">H", raw, start + 1)[0]
                        kind = chr(raw[start])
                        if kind == "R" and raw[start + 11:start + 19] == wanted:
                            locate = code
                        if args.all_symbols or (locate is not None and code == locate):
                            out.write(raw[p:end])
                            last_time = int.from_bytes(raw[start + 5:start + 11], "big")
                            if first_time is None:
                                first_time = last_time
                            counts[kind] += 1
                            selected += 1
                        all_frames += 1
                        p = end
                    del raw[:p]
    if not args.all_symbols and locate is None:
        raise ValueError("symbol directory not found in prefix")
    def timestamp(nanos):
        if nanos is None:
            return None
        seconds, fraction = divmod(nanos, 1_000_000_000)
        return f"{seconds // 3600:02}:{seconds // 60 % 60:02}:{seconds % 60:02}.{fraction:09}"
    report(args.output, {"source": SOURCE, "prefix_bytes": compressed,
                         "prefix_sha256": prefix_hash.hexdigest(),
                         "symbol": "all" if args.all_symbols else args.symbol,
                         "locate": None if args.all_symbols else locate,
                         "first_feed_time": timestamp(first_time),
                         "last_feed_time": timestamp(last_time), "all_complete_frames": all_frames,
                         "selected_frames": selected, "selected_counts": counts,
                         "prefix_ends_with_partial_frame_bytes": len(raw)})


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    sub = parser.add_subparsers(dest="command", required=True)
    gen = sub.add_parser("generate", help="build a deterministic synthetic workload")
    gen.add_argument("output", type=Path)
    gen.add_argument("--events", type=int, default=120_000)
    gen.add_argument("--live", type=int, default=2048)
    gen.add_argument("--seed", type=int, default=7)
    gen.add_argument("--other-every", type=int, default=0)
    ext = sub.add_parser("extract", help="select a symbol from a genuine gzip archive prefix")
    ext.add_argument("output", type=Path)
    ext.add_argument("parts", nargs="+", type=Path)
    selection = ext.add_mutually_exclusive_group()
    selection.add_argument("--symbol", default="AAPL")
    selection.add_argument("--all-symbols", action="store_true", help="keep every complete input frame")
    args = parser.parse_args()
    (generate if args.command == "generate" else extract)(args)


if __name__ == "__main__":
    main()
