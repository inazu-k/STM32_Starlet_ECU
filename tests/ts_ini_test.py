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


def serial_read(port, requests, signature):
    import serial  # 実ポートを指定した場合のみ必要

    result = bytearray()
    with serial.Serial(port, 115200, timeout=1, write_timeout=1) as uart:
        uart.reset_input_buffer()
        for request, n in requests:
            uart.write(request)
            data = uart.read(n)
            if len(data) != n:
                raise TimeoutError(f"{request.hex()}: {len(data)}/{n} bytes")
            if request == b"ID" and data != signature:
                raise ValueError(f"Unexpected bench signature {data!r}")
            result.extend(data)
    return result


def check(binary, port):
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
    requests = []
    for step in (block, 7):
        requests.append((query, len(signature)))
        for start in range(0, size, step):
            count = min(step, size - start)
            requests.append((prefix + struct.pack(order + "HH", start, count), count))
    if port is not None:
        result = serial_read(port, requests, signature)
    else:
        stream = b"".join(request for request, _ in requests)
        result = subprocess.run([binary, "--stdio"], input=stream,
                                stdout=subprocess.PIPE, check=True, timeout=10).stdout
    page = result[len(signature):len(signature) + size]
    assert len(page) == size and result == (signature + page) * 2
    pos = 0
    for name, (unit, shape, values) in expected.items():
        fields = next(csv.reader([constants[name]], skipinitialspace=True))
        assert fields[:7] == ["array", "F32", str(pos), shape, unit, "1", "0"], name
        assert struct.unpack_from(order + "f" * len(values), page, pos) == values, name
        pos += 4 * len(values)
    assert pos == size
    print("ts_ini: signature and all three maps passed")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    source = parser.add_mutually_exclusive_group(required=True)
    source.add_argument("binary", nargs="?", help="ホスト試験実行ファイル")
    source.add_argument("--port", help="STARLET_TS_BENCH専用のポート名（例 COM5）")
    args = parser.parse_args()
    check(args.binary, args.port)
