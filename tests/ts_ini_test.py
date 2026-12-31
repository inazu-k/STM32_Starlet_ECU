"""試験専用.iniから要求を作り、Cの応答を独立に復号する。"""
import configparser
import csv
from pathlib import Path
import struct
import subprocess
import sys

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


def check(binary):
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
    requests = bytearray()
    for step in (block, 7):
        requests.extend(query)
        for start in range(0, size, step):
            requests.extend(prefix + struct.pack(order + "HH", start, min(step, size - start)))
    result = subprocess.run([binary, "--stdio"], input=requests,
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
    check(sys.argv[1])
