#!/bin/sh
# /root/vgw_mixer_init.sh —— 语音网关启动前初始化 ES8388 音频通路
#
# 为什么单独一个脚本，而不是写在 unit 的 ExecStartPre 里：
#   systemd 的 unit 文件会**先**做一遍自己的转义处理（`\"`、`\$`、`\\`...），
#   内联 awk 里的引号几乎必踩，journal 会报 "Ignoring unknown escape sequences"。
#   放进脚本里就绕开了这一层，还能单独手工跑、单独看输出。
#
# 为什么按卡名找编号，而不是写死 -c 2：
#   声卡编号取决于驱动 probe 顺序，跟 /dev/videoNN 一样会变。
#   2026-12-10 实测这块板子：
#     card 1 = rockchipes8388  ← 真正的音频 codec
#     card 2 = rockchiphdmiin  ← HDMI 输入，没有 Speaker 控件
#   而 unit 里写的是 `-c 2` → `amixer sset Speaker` 返回 1
#   → 那一行没有 `-` 前缀 → 整个 unit 中止启动 → 每 5 秒重启一次（NRestarts=693）
#
# 为什么全程 `exit 0`：
#   这是"尽力而为"的硬件初始化。找不到声卡就跳过，让主程序自己用
#   VGW_SPK_DEV 环境变量指定的设备去播。**绝不能因为初始化失败拦住启动。**
#
# 手工验证：
#   sh /root/vgw_mixer_init.sh; echo "exit=$?"
#   amixer -c 1 sget Speaker      # 应该看到 [on]

C=""
if [ -r /proc/asound/cards ]; then
    C=$(awk '/rockchipes8388/ { gsub(/[^0-9]/, "", $1); print $1; exit }' /proc/asound/cards)
fi

# 找不到 ES8388 就静默退出（换板子/换 USB 声卡是正常情况）
[ -n "$C" ] || exit 0

amixer -c "$C" cset numid=16 on            >/dev/null 2>&1
amixer -c "$C" sset Speaker on             >/dev/null 2>&1
amixer -c "$C" sset PCM 160                >/dev/null 2>&1
amixer -c "$C" sset "Output 1" 28          >/dev/null 2>&1
amixer -c "$C" sset "Output 2" 28          >/dev/null 2>&1

exit 0
