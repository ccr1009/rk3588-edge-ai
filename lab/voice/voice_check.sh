#!/bin/bash
# /root/voice_check.sh —— 语音链路自查：一眼看出"为什么喊了没反应"
#
# 为什么要有这个脚本：
#   语音链路的失败点太多（服务没起 / 麦克风设备号变了 / 扬声器设备号变了 /
#   ASR 没识别到 / 唤醒词不在表里 / Agent 没就绪），
#   每个失败点日志里都长得不一样，但用户看到的都是"喊了没反应"。
#   这个脚本按链路顺序逐段报告，直接指出卡在哪一环。
set -u

echo "================================================================"
echo " 语音链路自查 ($(date '+%H:%M:%S'))"
echo "================================================================"
echo

# ── 1. 服务 ─────────────────────────────────────────────────────
echo "[1] 服务状态"
for s in tts-daemon voice-gateway gimbal-bridge gimbal-tracker; do
    st=$(systemctl is-active "$s" 2>/dev/null || echo unknown)
    case "$st" in
        active) echo "    ✓ $s" ;;
        *)      echo "    ✗ $s = $st" ;;
    esac
done
echo

# ── 2. 声卡 ─────────────────────────────────────────────────────
echo "[2] 声卡设备"
MIC=$(grep -oP 'VGW_MIC_DEV=\K.*' /etc/systemd/system/voice-gateway.service 2>/dev/null | head -1)
SPK=$(grep -oP 'VGW_SPK_DEV=\K.*' /etc/systemd/system/voice-gateway.service 2>/dev/null | head -1)
echo "    配置: MIC=$MIC  SPK=$SPK"

# 配置的编号在 /proc/asound/cards 里对应哪张卡
# /proc/asound/cards 的格式：
#    5 [USB            ]: USB-Audio - HDI Webcam USB
#     ^  ^方括号里是卡名^   ^驱动名
# awk 的 $1 是编号，方括号里的卡名要单独抽（$2 是 "[USB"，$3 是 "]"）
miccard=${MIC#hw:}; miccard=${miccard%%,*}
spkcard=${SPK#hw:}; spkcard=${spkcard%%,*}
cardname() {
    awk -v c="$1" '
        $1 == c {
            # 抓 "[" 和 "]" 之间的内容
            if (match($0, /\[[^]]*\]/)) {
                n = substr($0, RSTART + 1, RLENGTH - 2)
                gsub(/ +$/, "", n)     # 去掉方括号内的补齐空格
                print n
                exit
            }
        }' /proc/asound/cards 2>/dev/null
}
micname=$(cardname "$miccard")
spkname=$(cardname "$spkcard")
echo "    实际: MIC card $miccard = ${micname:-不存在}   SPK card $spkcard = ${spkname:-不存在}"

if [ -n "$micname" ] && [ -n "$spkname" ]; then
    echo "    ✓ 设备号有效"
else
    echo "    ✗ 设备号失效 —— 声卡重新枚举了，改 unit 里的 VGW_MIC_DEV / VGW_SPK_DEV"
    echo "      当前所有卡："
    cat /proc/asound/cards | grep -E "^ *[0-9]" | sed 's/^/        /'
fi
echo

# ── 3. 谁在用麦克风 ─────────────────────────────────────────────
echo "[3] 麦克风占用（正常：ASR 子进程持着）"
fuser -v "/dev/snd/pcmC${miccard}D0c" 2>&1 | tail -2 | sed 's/^/    /'
echo

# ── 4. Agent 就绪 ───────────────────────────────────────────────
echo "[4] Agent 子进程"
if pgrep -f 'rkllm_embodied_agen' > /dev/null 2>&1; then
    echo "    ✓ 在跑：$(ps -eo pid,cmd | grep '[r]kllm_embodied' | awk '{print $1}' | head -1)"
else
    echo "    ✗ 没在跑（网关会降级成'只识别+回显'）"
fi
journalctl -u voice-gateway -n 200 --no-pager 2>/dev/null | grep -E "Agent 子进程就绪|Agent 就绪超时" | tail -1 | sed 's/^/    /'
echo

# ── 5. 最近识别到的语音 ─────────────────────────────────────────
echo "[5] 最近 5 条识别结果（能出现这条 = 麦克风和 ASR 都正常）"
journalctl -u voice-gateway -n 200 --no-pager 2>/dev/null | grep -oP '👤 \[\d+\] \K.*' | tail -5 | sed 's/^/    /'
echo

# ── 6. 唤醒词 ───────────────────────────────────────────────────
echo "[6] 唤醒词表"
echo "    小瑞 / 小锐 / 晓瑞 / 小睿 / 小蕊"
echo "    ⚠️  同音字要说得接近；「小翠」「小飞」这类会被忽略（日志显示'未唤醒，忽略'）"
echo

echo "================================================================"
echo " 怎么用"
echo "================================================================"
echo "  1. 对着摄像头（它是麦克风），先说唤醒词，再说问题："
echo "       小瑞，开发板现在运行状况怎么样"
echo "  2. 唤醒后有 10 秒激活期，10 秒内可以连着问，不用说唤醒词"
echo "  3. 看日志：journalctl -u voice-gateway -f"
echo
echo "  启动/停止："
echo "    systemctl start voice-gateway     # 启动（会先停 9000 网关，抢 NPU）"
echo "    systemctl stop  voice-gateway     # 停止"
echo "    bash /root/voice_start.sh --status  # 老脚本，也能看状态"
