#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""追手机自检：你举着手机在画面里左右晃，它替你判定成没成。

用法（板子上）：
    /root/rknn_env/bin/python /root/phone_check.py
    /root/rknn_env/bin/python /root/phone_check.py --yes    # 不等回车

它做三件事：
  1. 把云台切到 cell phone
  2. 连 9000 采 15 秒的帧，记录每帧的 cell phone 检出与置信度
  3. 同时采 /status，看云台 pan/tilt 有没有真的跟着变
  4. 给结论：检出率 / 锁定率 / 云台是否在动

为什么不用"我看它转了没有"当判据：
  舵机会因为丢目标回位、限位钳位而转动，所以"动了"不等于"在追手机"。
  必须把检出和角度放在同一条时间线上看。
"""
import json
import socket
import struct
import sys
import time
import urllib.request

DURATION = 15.0
PHONE_CLASS = 67


def recv_frame(sock):
    buf = b""
    while len(buf) < 248:
        chunk = sock.recv(248 - len(buf))
        if not chunk:
            return None
        buf += chunk
    return buf


def ctl(cmd):
    s = socket.create_connection(("127.0.0.1", 9101), timeout=2)
    s.sendall(cmd.encode() + b"\n")
    d = b""
    s.settimeout(2)
    while True:
        x = s.recv(4096)
        if not x:
            break
        d += x
    s.close()
    return d.decode(errors="replace").strip()


def status():
    with urllib.request.urlopen("http://127.0.0.1:8080/status", timeout=2) as r:
        return json.loads(r.read())


def main():
    auto = "--yes" in sys.argv

    print("=" * 62)
    print(" 追手机自检")
    print("=" * 62)
    print()
    print(" 准备：手机举到镜头前，屏幕朝镜头、屏幕亮着，离 0.5~2 米。")
    print(" 开始后【左右慢慢移动】。")
    print()
    if not auto:
        input(" 按回车开始（15 秒）...")
        print()

    print(" 切到 cell phone：", ctl('SET CLASS cell phone'), "/", ctl('SET MODE track'))
    time.sleep(0.5)

    s = socket.create_connection(("127.0.0.1", 9000), timeout=3)
    s.settimeout(3)

    t0 = time.time()
    frames = 0
    with_phone = 0
    best_score = 0.0
    best_wh = (0, 0)
    pan_samples = []
    tilt_samples = []
    locked_n = 0
    status_n = 0

    while time.time() - t0 < DURATION:
        data = recv_frame(s)
        if data is None:
            break
        frames += 1
        fid, cnt = struct.unpack("<II", data[:8])
        hit = False
        for i in range(cnt):
            cid, score, x, y, w, h = struct.unpack(
                "<ifffff", data[8 + i * 24:32 + i * 24])
            if cid == PHONE_CLASS:
                hit = True
                if score > best_score:
                    best_score = score
                    best_wh = (int(w), int(h))
        if hit:
            with_phone += 1

        # 每 3 帧取一次状态（/status 有锁，别每帧打）
        if frames % 3 == 0:
            try:
                st = status()
                pan_samples.append(st["pan"])
                tilt_samples.append(st["tilt"])
                status_n += 1
                if st["locked"]:
                    locked_n += 1
            except Exception:
                pass

    s.close()
    elapsed = time.time() - t0

    print()
    print("=" * 62)
    print(" 结果（%.1f 秒，%d 帧）" % (elapsed, frames))
    print("=" * 62)

    if frames == 0:
        print(" ❌ 一帧都没接到 —— 9000 没在推流，先查 tracker 状态")
        return 2

    rate = 100.0 * with_phone / frames
    moved = (max(pan_samples) - min(pan_samples)) if pan_samples else 0.0
    moved_t = (max(tilt_samples) - min(tilt_samples)) if tilt_samples else 0.0
    lock_rate = 100.0 * locked_n / status_n if status_n else 0.0

    print(" cell phone 检出率 : %5.1f%%  (%d / %d 帧)" % (rate, with_phone, frames))
    print(" 最高置信度        : %5.2f   框 %dx%d" % (best_score, best_wh[0], best_wh[1]))
    print()
    print(" 云台 pan 跨度     : %5.1f 度   (采样 %d 次)" % (moved, status_n))
    print(" 云台 tilt 跨度    : %5.1f 度" % moved_t)
    print(" 锁定率            : %5.1f%%  (%d / %d 次 locked=true)"
          % (lock_rate, locked_n, status_n))

    print()
    print(" 判读：")
    ok = True
    if rate < 10:
        ok = False
        print("   ❌ 检出率太低。手机可能太暗、太远、屏幕没亮，或镜头斜对着侧面。")
        print("      先正对镜头、屏亮、离 0.5~1 米再试。")
    elif rate < 60:
        print("   ⚠️ 能检出但不连续（%.0f%%）。晃动时漏检正常。" % rate)
    else:
        print("   ✅ 检出率 %.0f%% —— 模型认得出你这台手机。" % rate)

    if ok:
        if moved < 1.0:
            print("   ⚠️ 云台几乎没动（跨度 %.1f 度）。" % moved)
            print("      要么手机一直在死区里（那就得动它），要么根本没进画面中心。")
        else:
            print("   ✅ 云台真的动了（pan 跨度 %.1f 度）。" % moved)
        if lock_rate > 0:
            print("   ✅ 锁定过 %d 次，闭环是通的。" % locked_n)

    print()
    print(" 恢复追人：", ctl('SET CLASS person'))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
