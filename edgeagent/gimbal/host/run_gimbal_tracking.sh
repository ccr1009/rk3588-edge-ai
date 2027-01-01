#!/bin/bash
# 一键运行：一体化云台追踪 + 网页预览（手动方式，**绕开 systemd**）
#
# ★ 2026-12-09 重写。旧版有三处过期：
#   ① 默认 CAM=/dev/video81 —— 那颗摄像头 2026-11-11 起硬件损坏（抓帧恒 0 字节），
#      现行是 /dev/video83；
#   ② 默认 GIMBAL=/dev/ttyUSB0 —— 那条路根本不通（内核只编了 CH341 没编 CH343，
#      原生 USB CDC 又缺 CONFIG_USB_ACM）。现行走 `--bridge 127.0.0.1:9100`；
#   ③ 会 `--no-tilt` 关掉 tilt —— 双轴 2026-11-22 就跑通了，关掉等于退化。
#
# ★ 什么时候还用它：想在**不装 systemd** 的情况下临时起一个（调试、换参数试跑）。
#   日常请用： systemctl start gimbal-bridge gimbal-tracker
#   两者只能有一个在跑 —— 都抢 /dev/video83 和 8080/9000。
#
# 用法：
#   bash run_gimbal_tracking.sh                       # 追人（默认）
#   bash run_gimbal_tracking.sh --target-class car    # 追车
#   bash run_gimbal_tracking.sh ""                    # 纯预览（不驱动云台）
#   bash run_gimbal_tracking.sh --target-class car --ctl-port 0   # 关控制面
set -u

CAM="${CAM_DEV:-/dev/video83}"
BRIDGE="${BRIDGE_ADDR:-127.0.0.1:9100}"
EXTRA="$*"

echo "=============================================================="
echo " 一体化云台追踪 + 网页预览（手动模式）"
echo "=============================================================="
echo

# ---- 1. 抢摄像头前先确认没有别人在用 ----
#
# UVC 单进程独占。而且新实例 open() 有时**照样成功**、只是永远 DQBUF 不到帧 ——
# 表现就是满屏 select() timeout，看着像"摄像头坏了"，其实是被别的进程吃掉了。
# 所以每种占用者都要点名 + 给出一句"该停谁"。
echo "[1/3] 确认 $CAM 没被占用"
for svc in gimbal-tracker edgevision edgevision-preview edgevision-dashboard-cam; do
    if systemctl is-active --quiet "$svc" 2>/dev/null; then
        echo "      [!] $svc 正在跑，它可能占着 $CAM"
        echo "          先停: systemctl stop $svc"
        echo "          （本脚本不会替你停 —— 悄悄顶掉别人的推流是本项目明令禁止的）"
        exit 2
    fi
done
if pgrep -f 'w4_edgevision_gimbal_preview' >/dev/null 2>&1; then
    echo "      [!] 已有 w4_edgevision_gimbal_preview 在跑："
    pgrep -af 'w4_edgevision_gimbal_preview' | sed 's/^/          /'
    echo "          先 pkill -9 -f w4_edgevision_gimbal_preview"
    exit 2
fi
if command -v fuser >/dev/null 2>&1; then
    USERS=$(fuser "$CAM" 2>/dev/null || true)
    LIVE=""
    for pid in $USERS; do kill -0 "$pid" 2>/dev/null && LIVE="$LIVE $pid"; done
    if [ -n "$LIVE" ]; then
        echo "      [!] $CAM 仍被占用:$LIVE（不是本项目进程）"
        echo "          排查: fuser -v $CAM ；必要时 bash /root/esp32_gimbal/uvc_recover.sh"
        exit 2
    fi
fi
echo "      $CAM 空闲 ✓"

# ---- 2. 确认桥接在监听 ----
#
# 为什么不直接 --gimbal /dev/ttyUSB0：
#   板上内核只编了 CH341、没编 CH343，且 CONFIG_USB_ACM 没开 —— 两条系统串口路都不通。
#   pyusb 在用户态直驱 USB CDC 是唯一可用的通路（见 gimbal-bridge.service 的注释）。
echo
echo "[2/3] 检查云台桥接 $BRIDGE"
if ss -ltn 2>/dev/null | grep -q "127.0.0.1:9100"; then
    echo "      桥接在监听 ✓（gimbal-bridge.service）"
    GIMBAL_ARG="--bridge $BRIDGE"
else
    echo "      [!] 9100 没在监听 —— 云台会不可控，退化成纯预览"
    echo "          起桥接: systemctl start gimbal-bridge"
    GIMBAL_ARG=""
fi

# ---- 3. 启动 ----
echo
echo "[3/3] 启动"
echo "      网页: http://<板子IP>:8080/"
echo "      检测流: tcp://<板子IP>:9000"
echo "      控制面: tcp://127.0.0.1:9101（Agent 用的就是这个）"
echo
cd /root/lab || exit 1

if [ -n "$GIMBAL_ARG" ]; then
    exec ./w4_edgevision_gimbal_preview "$CAM" $GIMBAL_ARG $EXTRA
else
    exec ./w4_edgevision_gimbal_preview "$CAM" $EXTRA
fi
