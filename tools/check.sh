#!/usr/bin/env bash
# ホスト試験を単独で実行できるよう、Armのビルドとは別ディレクトリを使う。
set -euo pipefail
cd "$(dirname "$0")/.."
if (( $# > 1 )) || [[ $# == 1 && $1 != --firmware ]]; then
    echo "Usage: bash tools/check.sh [--firmware]" >&2
    exit 2
fi

cmake -S tests -B build/check-host -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/check-host
ctest --test-dir build/check-host --no-tests=error --output-on-failure

if (( $# == 0 )); then
    exit 0
fi

sdk="${STM32CUBE_F4_PATH:-$HOME/STM32CubeF4-v1.28.2}"
if [[ ! -d "$sdk/Drivers" ]]; then
    echo "Set STM32CUBE_F4_PATH to the STM32CubeF4 v1.28.2 SDK root. See Docs_design/Codex_Cloud.md" >&2
    exit 1
fi
for config in OFF ON TS ON-TS; do
    bench=OFF
    ts=OFF
    case "$config" in
        ON) bench=ON ;;
        TS) ts=ON ;;
        ON-TS) bench=ON; ts=ON ;;
    esac
    out="build/check-arm-$config"
    cmake -S . -B "$out" -G Ninja -DCMAKE_BUILD_TYPE=Debug \
        -DSTM32CUBE_F4_PATH:PATH="$sdk" -DSTARLET_SYNC_BENCH="$bench" -DSTARLET_TS_BENCH="$ts"
    cmake --build "$out"
done
