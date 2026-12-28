#!/bin/bash
# 一条命令上线：同步源码 → 板上编译 → （可选）重启服务
#
# 用法：
#   ./deploy.sh agent             # 只同步+编译 Agent
#   ./deploy.sh agent --restart   # 编译后重启语音网关（会等约 70s 就绪）
#   ./deploy.sh gateway           # 语音网关
#   ./deploy.sh gateway --restart
#
# 设计原则：**先编译成功再替换**。编译失败时旧二进制原样保留，
# 板子不会变成"改坏了不能跑"的状态——这是踩过 IOVA 泄漏、重启三次换来的习惯。

set -uo pipefail

HOST="${HOST:-rk3588}"
SSH="ssh -o LogLevel=ERROR $HOST"      # 屏蔽 KEX 警告，只留有用输出
SCP="scp -q -o LogLevel=ERROR"
# 本脚本在 lab/build/ 下，源码分在 lab/agent/ 与 lab/voice/
# 用 dirname 反推 lab/ 根，无论从哪里调用都不受当前目录影响
LAB="$(cd "$(dirname "$0")/.." && pwd)"

TARGET="${1:-}"
RESTART=0
[ "${2:-}" = "--restart" ] && RESTART=1

case "$TARGET" in
  agent)
    SRC="$LAB/agent/rkllm_embodied_agent.cpp"
    # ★ 头文件必须一起同步（2026-12-10 踩到）。
    #   原来只 scp 一个 .cpp，而 agent 的逻辑有相当一部分在 include 的头文件里
    #   （gimbal_intent.hpp / 其他本地头）。改了头文件却只传 .cpp，
    #   板上编译**仍然用旧头**，编出来的二进制是"看起来更新了、行为没变"——
    #   比编译失败更难查：文件时间变了，人以为已经生效。
    HEADERS=("$LAB/agent/gimbal_intent.hpp" "$LAB/agent/led_control.hpp")
    REMOTE_DIR="/root/rkllm_deploy"
    REMOTE_SRC="$REMOTE_DIR/rkllm_embodied_agent.cpp"
    BIN="$REMOTE_DIR/rkllm_embodied_agent_p0"
    CXXFLAGS="-O2 -std=c++17"
    LINK="-L. -lrkllmrt -Wl,-rpath=."
    UNIT="voice-gateway"
    ;;
  gateway)
    SRC="$LAB/voice/voice_gateway.cpp"
    HEADERS=()
    REMOTE_DIR="/root"
    REMOTE_SRC="/root/voice_gateway.cpp"
    BIN="/root/voice_gateway"
    CXXFLAGS="-O2 -std=c++17 -Wall -Wextra"
    LINK="-lpthread -lutil"
    UNIT="voice-gateway"
    ;;
  *)
    echo "用法: $0 {agent|gateway} [--restart]"; exit 2
    ;;
esac

[ -f "$SRC" ] || { echo "✗ 找不到源码: $SRC"; exit 1; }

# 每次编译用独立目录。新头与源码放在一起，RKLLM SDK 仍取自板上原目录。
stage=$($SSH "mktemp -d '$REMOTE_DIR/.build.XXXXXXXX'") || exit 1
[[ "$stage" == "$REMOTE_DIR"/.build.???????? ]] || exit 1
cleanup() {
  $SSH "cd '$stage' && rm -f source.cpp build.bin gimbal_intent.hpp led_control.hpp && rmdir '$stage'" || true
}
trap cleanup EXIT
echo "→ 上传并在板上编译 $(basename "$SRC")"
$SCP "$SRC" "$HOST:$stage/source.cpp" || exit 1
for h in "${HEADERS[@]}"; do
  $SCP "$h" "$HOST:$stage/" || exit 1
done

# 检查本次编译的退出码。不能凭旧目录中是否有可执行文件判断成功。
if ! $SSH "cd '$REMOTE_DIR' && g++ $CXXFLAGS -I. '$stage/source.cpp' $LINK -o '$stage/build.bin'" 2>&1 | sed -n '1,20p'; then
  echo "✗ 编译失败，旧源码、头文件和二进制均未替换"
  exit 1
fi
$SSH "bash -se -- '$stage' '$REMOTE_SRC' '$BIN'" <<'REMOTE' || exit 1
stage=$1
src=$2
bin=$3
for h in "$stage"/*.hpp; do
  if [ -f "$h" ]; then mv -f "$h" "$(dirname "$src")/"; fi
done
mv -f "$stage/source.cpp" "$src"
mv -f "$stage/build.bin" "$bin"
echo "✓ 已替换 $(basename "$bin") ($(stat -c%s "$bin") 字节)"
REMOTE

if [ "$RESTART" = "1" ]; then
  echo "→ 重启 $UNIT（就绪约需 70s）"
  $SSH "systemctl restart $UNIT" || exit 1
  invocation=$($SSH "systemctl show -p InvocationID --value $UNIT") || exit 1
  [ -n "$invocation" ] || exit 1
  for i in $(seq 1 45); do
    sleep 2
    if $SSH "journalctl _SYSTEMD_INVOCATION_ID=$invocation --no-pager -n 40 2>/dev/null | grep -q '麦克风已就绪'"; then
      echo "✓ $UNIT 已就绪"; break
    fi
    if [ "$i" = "45" ]; then echo "✗ 等待超时，查: ssh $HOST 'journalctl -u $UNIT -n 30'"; exit 1; fi
  done
fi

echo "→ 提醒：跑一次自测（约 2~3 分钟，会自动腾让 NPU）"
echo "   ssh $HOST 'python3 /root/regress.py && python3 /root/explore.py'"
