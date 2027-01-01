#!/usr/bin/env bash
# 在 RK3588 上原生构建。旧 CMake 开关名仅用于选择真实 RKNN 后端。
set -euo pipefail
[[ "$(uname -m)" == aarch64 ]] || { echo "请在 RK3588 上运行本脚本" >&2; exit 1; }
src=$(cd "$(dirname "$0")" && pwd)
out=${BUILD_DIR:-"$src/build_native"}
cmake -S "$src" -B "$out" -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON "$@"
cmake --build "$out" --target edgevision_rknn -- -j4
