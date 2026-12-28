#!/bin/bash
# ============================================================================
# /root/test_e2e.sh —— 端到端语音链路自测（全程无人）
# ============================================================================
#  做的事：板子用扬声器说「小瑞」→ 自己麦克风听到 → 唤醒
#          → 再说「温度多少」→ 走快速通道回答 → 我读日志判断对不对
#
#  这是「声学回路」的真正用法：不需要人喊，机器自己喂自己。
#
#  前置：TTS daemon 需在跑（否则每句多 3.7s 合成）
#  用法：bash test_e2e.sh
# ============================================================================
set -u

source "$(dirname "$0")/audio_devices.sh" || exit 1
WAKE_WAV=/tmp/e2e_wake.wav
ASK_WAV=/tmp/e2e_ask.wav
LOG=$(mktemp /tmp/ev-e2e.XXXXXX) || exit 1

say_to_file() {
    # --say 会顺便播报一次（无害），同时把合成结果写进 /tmp/vgw_spk.wav
    rm -f /tmp/vgw_spk.wav
    /root/voice_gateway --say "$1" >/dev/null 2>&1
    if [ -f /tmp/vgw_spk.wav ]; then
        cp /tmp/vgw_spk.wav "$2"
        return $?
    fi
    return 1
}

echo "════════ 端到端语音自测 ════════"

# ---- 0. 前置检查 ----
[ -S /tmp/tts_daemon.sock ] || { echo "✗ TTS daemon 没跑"; exit 1; }
# 回路连通性自检：这一步不过，后面全是假数字。
# 耳机插着时声音进耳机不进空气，麦克风只收到底噪，
# 端到端会"看起来失败"，其实是没有测量。
if ! bash "$(dirname "$0")/loop_check.sh"; then
    echo "✗ 声学回路不通，端到端自测无法进行"
    exit 1
fi

# 只停止本次自测创建的服务，保留原有 TTS 和 ALSA 状态。
state=$(mktemp) || exit 1
alsactl -f "$state" store "$spk" || { rm -f "$state"; exit 1; }
unit="edgevoice-e2e-$$"
cleanup() {
    systemctl stop "$unit" 2>/dev/null || true
    alsactl -f "$state" restore "$spk"
    rm -f "$state"
}
trap cleanup EXIT
trap 'exit 1' INT TERM
amixer -c "$spk" sset Speaker on >/dev/null || exit 1
amixer -c "$spk" sset PCM 176 >/dev/null || exit 1
amixer -c "$spk" sset "Output 1" 30 >/dev/null || exit 1
amixer -c "$spk" sset "Output 2" 30 >/dev/null || exit 1
# ---- 1. 预生成两段测试音频 ----
echo "[1/5] 合成测试音频..."
say_to_file "小瑞"     "$WAKE_WAV" || { echo "✗ 合成唤醒词失败"; exit 1; }
say_to_file "温度多少" "$ASK_WAV"  || { echo "✗ 合成问题失败"; exit 1; }
echo "      唤醒词 $(stat -c%s "$WAKE_WAV") 字节 / 问题 $(stat -c%s "$ASK_WAV") 字节"

# ---- 2. 启动完整链路 ----
echo "[2/5] 启动语音网关（约 55s，含 Agent 预热）..."
systemd-run --unit="$unit" --collect --working-directory=/root \
    --setenv="VGW_MIC_DEV=$VGW_MIC_DEV" --setenv="VGW_SPK_DEV=$VGW_SPK_DEV" \
    --property="StandardOutput=append:$LOG" --property=StandardError=inherit \
    /root/voice_gateway || exit 1
for i in $(seq 1 250); do
    sleep 1
    grep -q "麦克风已就绪" "$LOG" 2>/dev/null && break
done
if ! grep -q "麦克风已就绪" "$LOG" 2>/dev/null; then
    echo "✗ 网关未就绪，日志："; tail -5 "$LOG"; exit 1
fi
echo "      ✓ 麦克风已就绪"

# ---- 3. 播唤醒词 ----
echo "[3/5] 播放唤醒词「小瑞」..."
aplay -D "hw:$spk,0" "$WAKE_WAV" >/dev/null 2>&1 || exit 1
# 激活期只有 10 秒。等“我在”实际播完，再留出 2 秒回音静音窗。
for i in $(seq 1 15); do
    grep -q '已唤醒' "$LOG" && grep -q '段 1/1.*播放' "$LOG" && break
    sleep .5
done
grep -q '已唤醒' "$LOG" || { echo "✗ 未唤醒，日志 $LOG"; exit 1; }
sleep 2.2
ask_line=$(wc -l < "$LOG")

# ---- 4. 播问题 ----
echo "[4/5] 播放问题「温度多少」..."
aplay -D "hw:$spk,0" "$ASK_WAV" >/dev/null 2>&1 || exit 1
sleep 12    # 快速通道应该 1s 内答完；留足余量抓日志

# ---- 5. 判定 ----
echo "[5/5] 从日志判定结果："
echo "───────────────────────────────────────"

woke=0; answered=0
grep -q "已唤醒" "$LOG" && woke=1
# 只认提问后的数字回答与成功播放记录，兼容逐段流式和整句播报。
if tail -n "+$((ask_line+1))" "$LOG" | awk '
    /👤.*温度/ { heard=1 }
    heard && /流式段.*播放.*温度.*[0-9]/ { ok=1 }
    heard && /🤖.*温度.*[0-9]/ { reply=1 }
    reply && /段 [0-9]+\/[0-9]+.*播放/ { ok=1 }
    END { exit !ok }'; then answered=1; fi

echo "① 唤醒：$([ $woke -eq 1 ] && echo '✓ 命中' || echo '✗ 没反应')"
grep -E "👤|🔔 已唤醒|快速通道" "$LOG" | tail -4 | sed 's/^/   /'

echo "② 回答：$([ $answered -eq 1 ] && echo '✓ 已作答' || echo '✗ 无回答')"
grep -E "🤖|温度|度" "$LOG" | tail -4 | sed 's/^/   /'

echo "───────────────────────────────────────"

if [ $woke -eq 1 ] && [ $answered -eq 1 ]; then
    echo "✅ 端到端链路通了：唤醒 → 识别 → 快速通道 → 播报"
else
    echo "⚠ 链路有问题，完整日志：$LOG"
    exit 1
fi
