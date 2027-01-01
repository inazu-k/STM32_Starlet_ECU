"""要求番号を含まない読出しで、タイムアウト後に旧ページを採用する条件を調べる。"""
import argparse
from collections import Counter
import csv
import itertools
import subprocess
import sys

from ts_ini_test import exchange, read_pass, read_plan, read_twice


def bench_data(binary, signature, passes):
    # 模擬USART2に実際の.iniから作った要求列を入力し、旧応答を収集する。
    stream = b"".join(cmd for commands in passes for cmd, _ in commands)
    data = subprocess.run([binary, "--stdio"], input=stream, stdout=subprocess.PIPE,
                          check=True, timeout=10).stdout
    page = data[len(signature):len(signature) + 108]
    assert len(page) == 108 and data == (signature + page) * 2
    return page


class ReplayPort:
    """送信側と回線の模擬。受信側に渡す情報はシリアルポートのバイト列だけ。"""

    def __init__(self, signature, page, cut):
        self.signature = signature
        self.old = self.current = self.snapshot = page
        self.cut = cut
        self.rx = bytearray()
        self.tail = None
        self.fault = None
        self.round = 0

    @property
    def in_waiting(self):
        return len(self.rx)

    def reset_input_buffer(self):
        self.rx.clear()

    def read(self, n):
        result = bytes(self.rx[:n])
        del self.rx[:n]
        return result

    def recover(self, fault, changed):
        assert self.tail and not self.rx
        self.fault = fault
        self.first = True
        if changed:
            # 通信上の差を1バイトだけ作る。実機のマップ値や制御には使わない。
            page = bytearray(self.old)
            page[self.cut] ^= 1
            self.current = bytes(page)
        if fault == "queued":
            self.rx.extend(self.tail)
        self.reset_input_buffer()
        if fault == "before_write":
            self.rx.extend(self.tail)

    def write(self, cmd):
        assert not self.rx
        if cmd == b"ID":
            # 識別要求が届かなければ旧ページを保持する。同じ署名だけが遅れて届く。
            if self.fault:
                self.round += 1
            if self.fault != "old_id" or self.round != 1:
                self.snapshot = self.current
            reply = self.signature
        else:
            assert cmd[:2] == b"M1" and len(cmd) == 6
            start = int.from_bytes(cmd[2:4], "big")
            end = start + int.from_bytes(cmd[4:], "big")
            assert 0 <= start < end <= len(self.old)
            reply = self.snapshot[start:end]
            if start <= self.cut < end:
                if self.fault is None:
                    self.tail = self.old[self.cut:end]
                    reply = self.old[start:self.cut]
                elif self.fault == "old_both" or (self.fault == "old_once" and self.round <= 1):
                    # 新しい応答は欠落し、同じ範囲の以前の応答が代わりに到着する。
                    reply = self.old[start:end]
        if self.fault and self.first:
            self.first = False
            if self.fault == "fifo":
                self.rx.extend(self.tail)
            elif self.fault == "tail_only":
                reply = self.tail
        self.rx.extend(reply)
        return len(cmd)


def interrupted(port, commands, signature):
    # タイムアウトした区間の部分受信は捨てる。完了済み区間は直接再送の比較用。
    prefix = bytearray()
    for i, (cmd, n) in enumerate(commands):
        try:
            prefix.extend(exchange(port, cmd, n, signature))
        except TimeoutError:
            assert i and port.tail and len(port.tail) <= n
            return bytes(prefix), commands[i:]
    raise AssertionError("timeout not injected")


def recover(port, method, first, second, partial, signature):
    # 送信側のページ、時刻、障害種別、要求番号を参照しない。
    try:
        if method == "retry":
            prefix, remaining = partial
            return prefix + read_pass(port, remaining, signature)
        if method == "double":
            return read_twice(port, (first, second), signature)
        return read_pass(port, first, signature)
    except (TimeoutError, ValueError):
        return None


def expected(method, fault, changed, boundary):
    if fault in ("before_write", "fifo"):
        return "unknown"
    if fault == "tail_only" and (method != "retry" or not boundary):
        return "unknown"
    if not changed:
        return "match"
    if method == "retry" or fault == "old_both":
        return "false_match"
    if fault in ("old_once", "old_id"):
        return "unknown" if method == "double" else "false_match"
    return "different"


def boundaries(signature, page, passes):
    class ShortWrite(ReplayPort):
        def write(self, cmd):
            return len(cmd) - 1

    class TrailingByte(ReplayPort):
        def write(self, cmd):
            sent = super().write(cmd)
            if cmd == passes[1][-1][0]:
                self.rx.append(0)
            return sent

    for transport, failure in ((ShortWrite, TimeoutError), (TrailingByte, ValueError)):
        try:
            read_twice(transport(signature, page, len(page)), passes, signature)
        except failure:
            continue
        raise AssertionError(transport.__name__)


def run(binary, output):
    _, _, signature, passes = read_plan()
    page = bench_data(binary, signature, passes)
    boundaries(signature, page, passes)
    methods = ("retry", "restart", "double")
    faults = ("lost", "queued", "before_write", "fifo", "tail_only",
              "old_id", "old_once", "old_both")
    counts = Counter()
    if output:
        output.writerow(("method", "fault", "width", "cut", "changed", "outcome"))
    for method, fault, first, cut, changed in itertools.product(
            methods, faults, (0, 1), range(len(page)), (0, 1)):
        port = ReplayPort(signature, page, cut)
        partial = interrupted(port, passes[first], signature)
        port.recover(fault, changed)
        received = recover(port, method, passes[first], passes[1-first], partial, signature)
        width = passes[first][1][1]
        if received is None:
            result = "unknown"
        elif received == signature + page:
            result = "false_match" if changed else "match"
        else:
            assert changed and received == signature + port.current
            result = "different"
        row = method, fault, width, cut, changed, result
        assert result == expected(method, fault, changed, cut % width == 0), row
        counts[method, result] += 1
        if output:
            output.writerow(row)
    assert sum(counts.values()) == 10368
    if not output:
        print("ts_resync: all checks passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", help="ts_uart_tests")
    parser.add_argument("--csv", action="store_true")
    args = parser.parse_args()
    run(args.binary, csv.writer(sys.stdout, lineterminator="\n") if args.csv else None)
