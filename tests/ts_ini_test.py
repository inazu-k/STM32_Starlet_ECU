"""試験専用.iniから要求を作り、Cの応答を独立に復号する。"""
import argparse
import configparser
import csv
from pathlib import Path
import struct
import subprocess

expected = {
    "veRPM": ("rpm", "[2]", (100, 400)),
    "veMAP": ("kPa", "[2]", (20, 80)),
    "ve": ("%", "[2x2]", (10, 20, 30, 40)),
    "lamRPM": ("rpm", "[3]", (200, 300, 500)),
    "lamMAP": ("kPa", "[2]", (30, 90)),
    "lambdaT": ("lambda", "[3x2]", (1, 1.125, 1.25, 1.5, 1.75, 2)),
    "ignRPM": ("rpm", "[2]", (150, 600)),
    "ignMAP": ("kPa", "[2]", (25, 75)),
    "advance": ("BTDC", "[2x2]", (-2, 7, 8, 9)),
}


def exchange(uart, request, length, signature):
    # 未要求のバイトが見える場合は次の要求に流用しない。遅延中のデータは検出できない。
    if uart.in_waiting:
        raise ValueError("Unexpected bytes before request")
    if uart.write(request) != len(request):
        raise TimeoutError(f"Short write: {request.hex()}")
    data = uart.read(length)
    if len(data) != length:
        raise TimeoutError(f"{request.hex()}: {len(data)}/{length} bytes")
    if uart.in_waiting:
        raise ValueError(f"Unexpected bytes after {request.hex()}")
    if request == b"ID" and data != signature:
        raise ValueError(f"Unexpected bench signature {data!r}")
    return data


def read_pass(uart, requests, signature):
    # 先頭の識別から1件ずつ送る。途中で失敗したページを返さない。
    return b"".join(exchange(uart, cmd, n, signature) for cmd, n in requests)


def read_twice(uart, passes, signature):
    first, second = passes
    result = read_pass(uart, first, signature)
    if read_pass(uart, second, signature) != result:
        raise ValueError("Readback changed between passes")
    return result


def serial_read(port, passes, signature):
    import serial  # 実ポートを指定した場合のみ必要

    with serial.Serial(port, 115200, timeout=1, write_timeout=1) as uart:
        uart.reset_input_buffer()
        return read_twice(uart, passes, signature)


def read_plan():
    if not __debug__:
        raise RuntimeError("ts_ini_test requires Python assertions")
    text = Path(__file__).with_name("ts_host.ini").read_text(encoding="ascii")
    cfg = configparser.ConfigParser(interpolation=None, strict=False)
    cfg.optionxform = str
    cfg.read_string(text)
    identity, constants = cfg["TunerStudio"], cfg["Constants"]
    query = identity["queryCommand"].strip('"').encode("ascii")
    signature = identity["signature"].strip('"').encode("ascii")
    command = constants["pageReadCommand"].strip('"')
    assert command.endswith("%2o%2c")
    prefix = command[:-6].encode("ascii")
    order = {"big": ">", "little": "<"}[constants["endianness"]]
    size, block = int(constants["pageSize"]), int(constants["blockingFactor"])
    assert constants["nPages"] == constants["page"] == "1"
    assert set(constants) == set(expected) | {
        "page", "pageSize", "blockingFactor", "pageReadCommand", "endianness", "nPages"}
    assert set(cfg["ConstantsExtensions"]) == {"readOnly"}
    extensions = text.split("[ConstantsExtensions]", 1)[1]
    assert {line.split("=")[1].strip() for line in extensions.splitlines()
            if line.strip().startswith("readOnly")} == set(expected)

    # 最大長と、F32の途中で分割する長さで全ページを再構成する。
    assert (query, signature, prefix) == (b"ID", b"Starlet HOST RO 1", b"M1")
    assert (size, block, order) == (108, 32, ">")
    passes = []
    for step in (block, 7):
        requests = [(query, len(signature))]
        for start in range(0, size, step):
            count = min(step, size - start)
            requests.append((prefix + struct.pack(order + "HH", start, count), count))
        passes.append(requests)
    return constants, order, signature, passes


def check(binary, port):
    constants, order, signature, passes = read_plan()
    size = int(constants["pageSize"])
    if port is not None:
        result = serial_read(port, passes, signature)
    else:
        stream = b"".join(request for requests in passes for request, _ in requests)
        result = subprocess.run([binary, "--stdio"], input=stream,
                                stdout=subprocess.PIPE, check=True, timeout=10).stdout
        length = len(signature) + size
        assert len(result) == 2 * length and result[:length] == result[length:]
        result = result[:length]
    page = result[len(signature):]
    assert len(page) == size and result.startswith(signature)
    pos = 0
    for name, (unit, shape, values) in expected.items():
        fields = next(csv.reader([constants[name]], skipinitialspace=True))
        assert fields[:7] == ["array", "F32", str(pos), shape, unit, "1", "0"], name
        assert struct.unpack_from(order + "f" * len(values), page, pos) == values, name
        pos += 4 * len(values)
    assert pos == size
    print("ts_ini: signature and all three maps passed")
    if port is not None:
        print("Read-only fixture check. Response freshness and persistent storage not verified.")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("binary", nargs="?", help="ホスト試験実行ファイル")
    source.add_argument("--port", help="STARLET_TS_BENCH専用のポート名（例 COM5）")
    args = parser.parse_args()
    check(args.binary, args.port)
