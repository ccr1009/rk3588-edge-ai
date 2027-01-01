#!/bin/bash
# build_patrol_daemon.sh — 板上原生编译巡检守护快层
# 为什么原生编译: 交叉编译有 glibc 风险(PC 端 2.35 vs 板子 Debian11 2.31), 一律板上 g++ 编译。
# 只依赖 pthread/std, 不链接 RKLLM —— 快层绝不加载大模型。
set -eu
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
OUT="${OUT_DIR:-$ROOT/edgeagent/build}"
mkdir -p "$OUT"
g++ -O2 -std=c++17 -Wall -Wextra -I"$ROOT/common" \
    "$ROOT/edgeagent/patrol/edgevision_patrol_daemon.cpp" -lpthread -o "$OUT/edgevision_patrol_daemon"
echo "[build] $OUT/edgevision_patrol_daemon"
