"""验证回放程序。传入 AAPL 历史样本时，额外逐事件与 Python 参考状态核对。"""
from collections import Counter
from hashlib import sha256
from pathlib import Path
from struct import pack
from subprocess import run
import sys
from tempfile import TemporaryDirectory


def replay(binary, filename, *options):
    return run([binary, filename, "AAPL", *options], check=True,
               capture_output=True, text=True).stdout.splitlines()


def frames(data):
    pos = 0
    while pos < len(data):
        size = int.from_bytes(data[pos:pos + 2], "big")
        message = data[pos + 2:pos + 2 + size]
        assert len(message) == size
        yield message
        pos += 2 + size


def real_sample(binary, filename):
    data = Path(filename).read_bytes()
    assert sha256(data).hexdigest() == "e9fefbc6fb53c431dd8765fd2e4cace972b3d82aa3aa03980d1a061b59fbc846"
    trace = replay(binary, filename, "--trace", "--order", "42165", "--level", "B", "1620000")
    orders = {}  # Python 字典保留加入顺序；每步从所有存活订单重新分组。
    updates = 0
    for frame, msg in enumerate(frames(data), 1):
        kind = chr(msg[0])
        if kind not in "AEDX":
            continue
        oid = int.from_bytes(msg[11:19], "big")
        if kind == "A":
            assert oid not in orders
            orders[oid] = (chr(msg[19]), int.from_bytes(msg[32:36], "big"),
                           int.from_bytes(msg[20:24], "big"))
        elif kind == "D":
            del orders[oid]
        else:
            side, price, qty = orders[oid]
            remaining = qty - int.from_bytes(msg[19:23], "big")
            assert remaining >= 0
            if remaining:
                orders[oid] = (side, price, remaining)
            else:
                del orders[oid]

        levels = {"B": Counter(), "S": Counter()}
        queue = []
        for key, (side, price, qty) in orders.items():
            levels[side][price] += qty
            if (side, price) == ("B", 1620000):
                queue.append(f"{key}x{qty}")
        fields = dict(s.split("=", 1) for s in trace[updates].split())
        updates += 1
        expected = {"update": str(updates), "frame": str(frame), "type": kind, "id": str(oid),
                    "live_orders": str(len(orders)), "level[B@1620000]": str(levels["B"][1620000]),
                    "queue": ",".join(queue) or "-", "order[42165]": "absent"}
        if 42165 in orders:
            side, price, qty = orders[42165]
            expected["order[42165]"] = f"{side}@{price}x{qty}"
        for field, side, best in [("bid", "B", max), ("ask", "S", min)]:
            if levels[side]:
                price = best(levels[side])
                expected[field] = f"{price}x{levels[side][price]}"
        assert fields == expected, (updates, expected, fields)
    assert updates == 170 and len(trace) == updates + 2
    assert trace[-2] == "AAPL frames=230 book_updates=170"
    assert "live_orders=41 bid=1620000x10 ask=1625800x2000" in trace[-1]


def directed(binary, directory):
    # 补样本未出现的 F/C/U：故意让订单号与到达先后相反，覆盖同价替单及成交清零。
    common = pack(">HH6s", 14, 0, bytes(6))
    directory_frame = b"R" + common + b"AAPL    " + bytes(20)
    first = pack(">QcI8sI", 90, b"S", 12, b"AAPL    ", 100)
    second = pack(">QcI8sI", 10, b"S", 5, b"AAPL    ", 100)
    messages = [directory_frame, b"F" + common + first + b"ABCD", b"A" + common + second,
                b"U" + common + pack(">QQII", 90, 80, 9, 100),
                b"C" + common + pack(">QIQcI", 10, 5, 1, b"Y", 99),
                b"E" + common + pack(">QIQ", 80, 9, 2)]
    filename = directory / "directed.itch"
    filename.write_bytes(b"".join(pack(">H", len(msg)) + msg for msg in messages))
    results = replay(binary, filename, "--trace", "--level", "S", "100", "--order", "90")
    assert [line.split("queue=")[1] for line in results[:5]] == [
        "90x12", "90x12,10x5", "10x5,80x9", "80x9", "-"]
    assert "new_id=80" in results[2] and "order[90]=absent" in results[2]
    assert "ask=100x9" in results[3] and results[4].endswith("live_orders=0 order[90]=absent level[S@100]=0 queue=-")
    assert replay(binary, filename, "--at", "0")[-1] == "live_orders=0"
    assert replay(binary, filename, "--at", "3", "--order", "80")[-1].endswith("order[80]=S@100x9")
    assert run([binary, filename, "AAPL", "--at", "6"], capture_output=True).returncode != 0


if __name__ == "__main__":
    if len(sys.argv) not in (2, 3):
        sys.exit("usage: itch_reference_queries.py REPLAY [AAPL_SAMPLE.itch]")
    binary = sys.argv[1]
    with TemporaryDirectory() as tmp:
        directed(binary, Path(tmp))
    print("PASS: replace/FIFO/execution and point-in-time queries")
    if len(sys.argv) == 3:
        real_sample(binary, sys.argv[2])
        print("PASS: 170 real post-update states")
