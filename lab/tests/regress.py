#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
端侧 Agent 回归用例集 —— 一句话进，通过/失败出。

为什么需要它：
  口头说"还有很多问题"没法排序。只有把每个问题变成一条**可复现的用例**，
  才能知道"现在到底几条红的"，以及"改完之后红的是多了还是少了"。

用法（在板子上）：
  python3 /root/regress.py            # 跑全部
  python3 /root/regress.py --keep     # 跑完不自动拉起语音网关

判定：
  每轮输出的文本里出现【任一期望词】且不出现【任何禁止词】→ 通过。
  禁止词用来守"曾经修好过的坑"（例如绝不能再说 localhost）。
"""

import os
import re
import subprocess
import sys
import time

LOG = "/tmp/regress.log"
IN = "/tmp/regress_in.txt"
OUT = "/tmp/regress_result.txt"

# (输入, 期望词, 禁止词)
CASES = [
    # ---- 快速通道：必须秒回且答对 ----
    ("温度多少",                    ["温度"],                          []),
    ("灯是什么状态",                ["呼吸", "心跳", "常亮", "熄灭", "急闪"], []),
    ("现在几点",                    ["点"],                            []),
    ("语音助手日志怎么看",          ["journalctl"],                    []),   # 元问题不能被当 status
    ("看板在跑吗",                  ["运行"],                          []),
    # ---- 服务控制：回执必须带主语、区分 no-op ----
    ("关闭车辆检测",                ["本来就没在运行", "看板"],          []),
    ("打开车辆看板",                ["8090"],                          ["localhost", "127.0.0.1"]),
    ("关闭车辆看板",                ["看板"],                          []),
    ("打开推流网关",                ["推流网关", "网关"],               []),
    ("关闭推流网关",                ["推流网关", "网关"],               []),
    # ---- LED：写操作必须真的生效 ----
    ("把灯设成常亮",                ["已切换", "好了", "设好"],          []),
    ("把灯设成心跳",                ["已切换", "好了", "设好"],          []),
    # —— 下面三条由 explore.py 发现、修好后锁进回归 ——
    # 报警态是"用户态爆闪"(alarm_blink)，不是内核 trigger；曾答成"指示灯当前是alarm_blink"
    ("把灯设成报警",                ["已切换", "好了", "设好"],          []),
    ("灯是什么状态",                ["报警", "急闪"],                  ["alarm_blink"]),
    # 道谢不该触发任何硬件工具（曾连调 3 个工具、回一屏设备状态）
    ("谢谢",                        ["不客气", "嗯", "好"],            ["触发物理硬件工具"]),
    # ---- 巡检：不能拿历史当现状 ----
    ("有告警吗",                    ["告警", "正常", "巡检"],            []),
    # ---- LLM 路径：别乱调工具、别复读 ----
    # 寒暄：一个工具都不许调（曾出现"你好"→get_led_status→回答串到灯上）
    ("你好",                        ["我在", "您好", "在的"],          ["触发物理硬件工具", "control_service"]),
    # 但"寒暄+诉求"不能被寒暄分支吞掉
    ("你好，灯什么状态",            ["灯"],                            []),
    # ---- 云台（2026-12-09）：锁死"没接入"那次事故 ----
    # 2026-12-08 用户问云台，Agent 答"还没接入，需要 ESP32 通过 USB 连上"，
    # 而当时 gimbal-tracker 已经 active 1 小时 12 分。根因是代码里写死了一句
    # 2026-11-12 的旧事实。现在改成现查三处真源（lsusb / systemctl / 9101）。
    # 这两条断言是**双向**的：必须答"接入了"，且绝对不能出现"还没接入"。
    ("舵机云台接入了吗",            ["接入了", "已接入"],              ["还没接入", "控制不了"]),
    # 此时上一轮只确认了接入，追踪服务可能尚未启动。启动后的角度另行核验。
    ("云台现在什么状态",            ["尚未启动", "pan"],                ["还没接入"]),
    ("用云台追人",                  ["track", "追踪", "追"],           ["还没接入", "不支持"]),
    ("云台现在什么状态",            ["pan"],                           ["尚未启动", "还没接入"]),
    # 2026-12-09 加：问句 ≠ 祈使句。"云台现在在追什么"里有"追"字，曾被执行成
    # "把云台转向谁"（反问）。禁止词"要把云台转向谁"锁死这个语义错位。
    ("云台现在在追什么",            ["追的是", "追"],                  ["要把云台转向谁", "还没接入"]),
    # 能力边界：说"追外卖员"必须明确拒绝，且给出最接近的可行项。
    # 曾经答"要把云台转向谁"—— 含糊的拒绝等于撒谎，用户会以为是自己没说清。
    ("用云台追外卖员",              ["做不到", "只能按", "COCO"],       ["要把云台转向谁"]),
    # 2026-12-09 用户实测：说「停止舵机」被告知"云台在跑…"—— 关键词表里没有"停止"，
    # 于是掉进状态查询分支。用户让它停，它汇报了现状。禁止词锁死这个错位。
    ("停止舵机",                    ["停"],                            ["在跑", "画面里没有"]),
    # ★ 禁止词必须挡住"答成 LED/巡检" —— 上一版只查"停"字，LLM 那段话里碰巧有"停止"二字，于是假通过。
    ("别追了",                      ["云台", "停"],                    ["要把云台转向谁", "LED", "巡检"]),
    # 2026-12-09 用户实测：说「追杯子」，去调了 get_led_status，汇报变成灯的状态。
    # 根因：gimbal_topic 只匹配 {追人,追车,追那个} 这种带宾语的组合，漏了裸"追"。
    # 禁止词"heartbeat/呼吸"专门挡"答成 LED"。
    ("追杯子",                      ["杯子", "cup"],                   ["heartbeat", "呼吸", "指示灯"]),
    # 具体车型必须优先于宽泛的"车"（has_any 是子串匹配，"车"会吃掉"卡车/公交车"）
    ("追卡车",                      ["卡车", "truck"],                 ["追车。", "car"]),
    # 2026-12-09 晚 · 审计抓出的 P0 反例（每条都必须"不执行")
    # 故障报告不能被当成启动追踪
    ("云台开始抖了",                ["云台"],                          ["开始追踪", "追人", "追车"]),
    # 否定式不能执行
    ("云台别回中",                  ["云台"],                          ["回启动姿态", "回中了"]),
    # 该停必须停
    ("云台能停下吗",                ["停"],                            ["转向谁", "继续追"]),
    # 元问题不能执行
    ("复位按钮在哪",                ["云台", "复位"],                  ["回启动姿态"]),
    ("为什么视觉推理占用npu你会变慢", ["tok/s", "帧"],                   []),
    ("你有什么功能",                ["硬件", "温度", "服务", "监控"],    []),
]

# 从日志里剥掉工具调用、perf、装饰线，只留最终回答
NOISE = re.compile(
    r"^(=|--+|<tool_call>|</function>|<function=|</tool_call>|"
    r"\[perf\]|⚙️|🔍|🤖|👤|-> |🔥|💬|\[Agent\]|EdgeAgent>)"
)


def sh(cmd, timeout=180):
    try:
        return subprocess.run(cmd, shell=True, capture_output=True,
                              text=True, timeout=timeout).stdout
    except subprocess.TimeoutExpired:
        return ""


def clean(seg):
    keep = []
    for line in seg.splitlines():
        s = line.strip()
        if not s or NOISE.match(s):
            continue
        keep.append(s)
    return keep


def main():
    restore_voice = "--keep" not in sys.argv and sh("systemctl is-active voice-gateway").strip() == "active"
    if sh("systemctl is-active regress").strip() in ("active", "activating"):
        sys.exit("已有 regress 测试在运行")
    try:
        return run_tests()
    finally:
        sh("systemctl stop regress")
        sh("echo heartbeat > /sys/class/leds/work/trigger")
        if restore_voice:
            print("④ 恢复语音网关 ...")
            sh("systemctl start voice-gateway")


def run_tests():
    if os.path.exists(LOG):
        os.unlink(LOG)
    print("① 停语音网关，腾出 NPU ...")
    sh("systemctl stop voice-gateway")
    time.sleep(6)
    if sh("systemctl is-active voice-gateway").strip() == "active":
        print("   [!] 网关没停下，测试会因 NPU 不足失败")

    with open(IN, "w", encoding="utf-8") as f:
        for q, _, _ in CASES:
            f.write(q + "\n")
        f.write("exit\n")

    print("② 启动被测控制台（预热约 25s）...")
    sh("systemctl reset-failed regress 2>/dev/null")
    sh("systemd-run --unit=regress --collect --property=StandardInput=file:%s "
       "bash -c 'cd /root/rkllm_deploy && ./rkllm_embodied_agent_p0 > %s 2>&1'" % (IN, LOG))

    for _ in range(200):
        state = sh("systemctl is-active regress").strip()
        if state not in ("active", "activating"):
            break
        time.sleep(2)
    else:
        sys.exit("控制台运行超时")

    print("③ 解析结果 ...")
    raw = open(LOG, errors="replace").read()
    segs = raw.split("EdgeAgent> ")[1:]          # 每轮一个 "EdgeAgent> " 提示符
    rows, passed = [], 0

    for i, (q, expects, bans) in enumerate(CASES):
        seg = segs[i] if i < len(segs) else ""
        lines = clean(seg)
        answer = " / ".join(lines[-2:])[:56] if lines else "(无输出)"
        ok = any(e in seg for e in expects) and not any(b in seg for b in bans)
        passed += ok
        rows.append((ok, q, answer))

    total = len(CASES)
    lines = ["", "=" * 78,
             "  回归结果  %d/%d 通过（%d%%）" % (passed, total, round(100.0 * passed / total)),
             "=" * 78]
    for ok, q, ans in rows:
        lines.append("  %s  %-26s %s" % ("✓" if ok else "✗", q, ans))
    text = "\n".join(lines) + "\n"
    print(text)
    with open(OUT, "w", encoding="utf-8") as report:
        report.write(text)
    print("结果：%s   原始日志：%s" % (OUT, LOG))
    return int(passed != total)


if __name__ == "__main__":
    sys.exit(main())
