#!/bin/bash
# ============================================================================
#  voice_start.sh —— 语音网关启停脚本
# ============================================================================
#  用法：
#    bash /root/voice_start.sh                 停止 gateway，独占 NPU 启动（Agent 响应快）
#    bash /root/voice_start.sh --keep-gateway  保留 gateway 启动（NPU 争用，响应慢）
#    bash /root/voice_start.sh --stop          只停止手动实例，按需恢复先前的 gateway
#    bash /root/voice_start.sh --status        查看运行状态
#
#  为什么默认要停 gateway：
#    实测 gateway(:9000) 占着 NPU 时，Agent 单次回复要 39 秒；独占后降到 5 秒左右。
# ============================================================================

set -u

VGW=/root/voice_gateway
LOG=/tmp/vgw.log
ASR_LOG=/tmp/vgw_agent.log
TTS_DAEMON=/root/tts_daemon
TTS_LOG=/tmp/tts_daemon.log
TTS_SOCK=/tmp/tts_daemon.sock

# 只记录本脚本启动的实例。按命令行子串清理会连带杀掉独立控制台和 systemd 的 TTS。
STATE=/run/edgevision-voice-manual
mkdir -p "$STATE" || exit 1
exec 9>"$STATE/lock"
flock -n 9 || { echo "另一次启停尚未结束"; exit 1; }

# 与 systemd 保持一致。只清理本项目子进程，不按声卡编号强杀占用者。
export VGW_MIC_DEV="${VGW_MIC_DEV:-/dev/snd/by-path/platform-fc880000.usb-usb-0:1.2:1.2}"
export VGW_SPK_DEV="${VGW_SPK_DEV:-/dev/snd/by-path/platform-es8388-sound}"
card_number() {
    case "$1" in
        hw:*) local n="${1#hw:}"; echo "${n%%,*}" ;;
        *) local p; p=$(readlink -e "$1") || return 1; echo "${p##*controlC}" ;;
    esac
}
mic_card=$(card_number "$VGW_MIC_DEV")
spk_card=$(card_number "$VGW_SPK_DEV")

stop_owned() {
    local file="$STATE/$1.pid" exe="$2" pid
    [ -f "$file" ] || return 0
    read -r pid < "$file" || return 1
    [[ "$pid" =~ ^[1-9][0-9]*$ ]] || return 1
    if [ "$(readlink "/proc/$pid/exe")" = "$exe" ]; then
        kill -TERM "$pid" || return 1
        for _ in $(seq 1 30); do
            [ "$(readlink "/proc/$pid/exe")" = "$exe" ] || break
            sleep 1
        done
        if [ "$(readlink "/proc/$pid/exe")" = "$exe" ]; then
            echo "进程 $pid 未退出，停止后续操作"
            return 1
        fi
    fi
    rm -f "$file"
}

stop_children() {
    stop_owned voice "$VGW" && stop_owned tts "$TTS_DAEMON"
}

restore_gateway() {
    if [ -f "$STATE/restore" ]; then
        systemctl start edgevision.service || return 1
        rm -f "$STATE/restore"
    fi
}

# 启动常驻 TTS 服务：省掉每次合成前 3.75 秒的 ONNX session 构建
start_tts_daemon() {
    if [ ! -x "$TTS_DAEMON" ]; then
        echo "    (未找到 $TTS_DAEMON，语音播报将走 fork/exec 降级路径)"
        return
    fi
    if [ -S "$TTS_SOCK" ] || pgrep -x tts_daemon >/dev/null; then
        echo "    保留已有 TTS 实例"
        return
    fi
    nohup "$TTS_DAEMON" > "$TTS_LOG" 2>&1 < /dev/null 9>&- &
    echo $! > "$STATE/tts.pid"
    local i
    for i in $(seq 1 20); do
        [ -S "$TTS_SOCK" ] && break
        sleep 1
    done
    if [ -S "$TTS_SOCK" ]; then
        echo "    ✓ TTS daemon 就绪（socket=$TTS_SOCK）"
    else
        echo "    ! TTS daemon 未就绪，将走降级路径（每段多 3.7s）"
        tail -3 "$TTS_LOG" 2>/dev/null | sed 's/^/      /'
    fi
}

status() {
    echo "voice_gateway : $(pgrep -cx voice_gateway) 个进程"
    echo "Agent 进程    : $(pgrep -cf '^/root/rkllm_deploy/rkllm_embodied_agent') 个"
    echo "ASR 进程      : $(pgrep -cf '^.*/sherpa-onnx-vad-alsa-offline-asr ') 个"
    echo "edgevision    : $(systemctl is-active edgevision.service)"
    local m
    m=$(fuser "/dev/snd/pcmC${mic_card}D0c" 2>/dev/null)
    echo "麦克风占用    : ${m:-空闲}"
    if [ -f "$LOG" ]; then
        echo "--- 日志最后 5 行 ---"
        tail -5 "$LOG"
    fi
}

case "${1:-}" in
    --stop)
        stop_children || exit 1
        restore_gateway || exit 1
        status
        exit 0
        ;;
    --status)
        status
        exit 0
        ;;
esac

if systemctl is-active --quiet voice-gateway; then
    echo "语音网关已由 systemd 托管。"; exit 1
fi
[[ "$mic_card" =~ ^[0-9]+$ && "$spk_card" =~ ^[0-9]+$ ]] || { echo "请检查声卡路径"; exit 1; }
if [ ! -x "$VGW" ]; then
    echo "找不到可执行文件 $VGW"
    exit 1
fi

KEEP=0
[ "${1:-}" = "--keep-gateway" ] && KEEP=1

stop_children || exit 1
if pgrep -x voice_gateway >/dev/null || fuser "/dev/snd/pcmC${mic_card}D0c" >/dev/null 2>&1; then
    echo "语音进程或麦克风已被其他实例占用"
    exit 1
fi
if [ "$KEEP" -eq 0 ] && systemctl is-active --quiet edgevision; then
    systemctl stop edgevision.service || exit 1
    touch "$STATE/restore"
    echo "[1/3] 已停 edgevision.service"
else
    echo "[1/3] 保持 edgevision.service 原有状态"
fi


# ES8388 的耳机输出开关会在音频设备重开时被驱动重置成 off ——
# 不打开的话 aplay 照常返回成功、日志显示播放完成，但耳机一点声音都没有。
# 这个坑排查了很久（见 TROUBLESHOOTING 第 37 条），放这里一劳永逸。
amixer -c "$spk_card" cset numid=16 on >/dev/null 2>&1
# 板载扬声器通路同样默认 off，而且它比 numid=16 更隐蔽：
# 只开 numid=16 时声音全走耳机口，板载喇叭一点不出声，
# aplay 依旧返回 0（TROUBLESHOOTING 第 49 条）。
amixer -c "$spk_card" sset Speaker on >/dev/null 2>&1
# 音量：PCM 上限是 192（0 dB），写 200 会被钳到满档，实测非常吵。
# 160 ≈ −13.5 dB，配 Output 28 在室内是正常说话的音量。
# 嫌小/嫌大直接改这两行，或用 amixer 现场调（见 README）。
amixer -c "$spk_card" sset PCM 160 >/dev/null 2>&1
amixer -c "$spk_card" sset "Output 1" 28 >/dev/null 2>&1
amixer -c "$spk_card" sset "Output 2" 28 >/dev/null 2>&1

echo "[2.5] 启动 TTS 常驻服务（加载模型约 4 秒）..."
start_tts_daemon

rm -f "$LOG" "$ASR_LOG"
nohup "$VGW" > "$LOG" 2>&1 < /dev/null 9>&- &
pid=$!
echo "$pid" > "$STATE/voice.pid"
echo "[3/3] 等待麦克风就绪..."
for _ in $(seq 1 250); do
    kill -0 "$pid" 2>/dev/null || break
    grep -q '麦克风已就绪' "$LOG" && break
    sleep 1
done
if ! kill -0 "$pid" 2>/dev/null || ! grep -q '麦克风已就绪' "$LOG"; then
    tail -10 "$LOG"
    stop_children && restore_gateway
    exit 1
fi

echo
echo "──────────────────────────────────────────────"
echo " 说话即可，它会把语音送进 Agent 并语音回答"
echo " 实时日志: tail -f $LOG"
echo " 止状态  : bash /root/voice_start.sh --status"
echo " 停止    : bash /root/voice_start.sh --stop"
echo "──────────────────────────────────────────────"
