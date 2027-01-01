#!/usr/bin/env bash
# 只在 RK3588 的独立构建目录生成实机回归所需的程序。不会写入系统服务路径。
set -euo pipefail
[[ "$(uname -m)" == aarch64 ]] || { echo "请在 RK3588 上运行" >&2; exit 1; }
cd "$(dirname "$0")/../.."
root=$PWD
out="$root/build/board-tests"
mkdir -p "$out"
flags=(-O2 -std=c++17 -pthread -Icommon -Iedgevision/inference -Iedgevision/pipeline
       -Iedgevision/3rdparty/rknn_api/include -Iedgeagent/agent -Iedgeagent/gimbal/host)
opencv=$(pkg-config --cflags --libs opencv4)
read -ra libs <<< "$opencv"
libs+=(-lrknnrt)
gw=(edgevision/gateway/edgevision_gateway.cpp edgevision/inference/{rknn_engine_dfl_free,postprocess_dfl_free}.cpp)
post=edgevision/inference/postprocess_dfl_free.cpp
g++ "${flags[@]}" -DENABLE_RKNN "${gw[@]}" "${libs[@]}" -o "$out/gateway"
g++ "${flags[@]}" -DENABLE_RKNN "${gw[@]}" edgevision/tests/gateway_fault.cpp \
    -Wl,--wrap=rknn_run,--wrap=rknn_init "${libs[@]}" -o "$out/fault"
g++ "${flags[@]}" edgeagent/agent/edgevision_agent_server.cpp -o "$out/rpc"
g++ "${flags[@]}" edgevision/gateway/edgevision_preview_real.cpp "$post" "${libs[@]}" -o "$out/preview"
g++ "${flags[@]}" edgeagent/gimbal/host/w4_edgevision_gimbal_preview.cpp "$post" "${libs[@]}" -o "$out/gimbal"
for source in edgeagent/tests/test_{closing,guard,routing}.cpp edgeagent/gimbal/host/test_{intent_negative,class_route,target_select}.cpp; do
    binary="$out/$(basename "$source" .cpp)"
    g++ "${flags[@]}" "$source" -o "$binary"
    "$binary"
done
cmake -S edgevision -B "$out/build" -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON \
    -DBUILD_TRACKING_TESTS=ON "$@"
cmake --build "$out/build" --target edgevision_dashboard tracking_test threshold_test pipeline_test -- -j4
(cd "$out/build" && ctest --output-on-failure)
echo "实机回归程序位于 $out，不会自动启动摄像头或安装程序"
