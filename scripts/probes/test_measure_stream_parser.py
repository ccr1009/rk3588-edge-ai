# -*- coding: utf-8 -*-
"""离线自测：拿真实形状的 agent 输出喂 RoundParser，验证断句/跳框架行是否对。
不碰板子、不碰 NPU。

★ 这个文件存在的理由：断句逻辑踩过两次静默 bug，两次都是"跑通了但数字是错的"：
   ① 分隔线 "-" 被逐字节误判成正文 → 第一句前面挂一串减号；
   ② 行首"还判不出是框架还是正文"的几个字符被吞 → "ESP32" 变 "SP32"。
   两次都不会抛异常，只会让首句时间/内容悄悄错掉。所以必须有断言。
"""
import sys
import os
import io

sys.stdout = io.TextIOWrapper(sys.stdout.buffer, encoding="utf-8", errors="replace")
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from measure_stream import RoundParser

FAILS = []


def check(name, what, got, want):
    if got != want:
        FAILS.append("%s / %s: got %r want %r" % (name, what, got, want))


# ① 路径 A：有工具调用 + 终局汇报
CASE_A = """========================================================
👤 [User]: 开发板现在运行状况怎么样
🤖 [Edge Agent 思考与决策]:
--------------------------------------------------------
需要先查一下开发板的温度与负载。
<tool_call>
<function=get_system_health>
</function>
</tool_call>

========================================================
⚙️  [Agent 决策] 触发物理硬件工具: get_system_health
🔍 [硬件感知 (Observation)] 返回: {"soc_temp_c": 52.3, "npu_core0": 24, "note": "温度正常。"}
========================================================

🤖 [Edge Agent 推进决策 / 终局汇报]:
--------------------------------------------------------
开发板现在负载很轻，温度也正常。
NPU 三核都在跑，可用内存还有 6.8G。
[perf] prefill 397 ms / 18 tok = 45 tok/s  |  generate 1613 ms / 16 tok = 9 tok/s  |  peak 2100 MB

"""

# ② 路径 B：不调工具，只有思考段（没有终局汇报）
CASE_B = """========================================================
👤 [User]: 讲个笑话
🤖 [Edge Agent 思考与决策]:
--------------------------------------------------------
有一天，一只企鹅走进酒吧，问老板有没有鱼。
老板说没有，企鹅就走了。
[perf] prefill 380 ms / 14 tok = 36 tok/s  |  generate 900 ms / 12 tok = 13 tok/s  |  peak 2100 MB

"""

# ③ 快速通道（真实样本：行首是 ESP32，最容易被吞字）
CASE_C = """⚡ [快速通道] 规则命中，跳过 LLM

🤖 [Edge Agent 推进决策 / 终局汇报]:
--------------------------------------------------------
ESP32 云台插着，但 tracker 和 bridge 两个服务没启动。
"""

# ④ 真实样本（2026-12-10 板端实跑原样）：观测 JSON 里含中文句号
CASE_D = """\n========================================================
👤 [User]: 开发板现在运行状况怎么样
🤖 [Edge Agent 思考与决策]:
--------------------------------------------------------
<tool_call>
<function=get_system_health>
</function>
</tool_call>
[perf] prefill 376 ms / 18 tok = 47 tok/s  |  generate 1387 ms / 16 tok = 11 tok/s  |  peak 2311 MB

========================================================
⚙️  [Agent 决策] 触发物理硬件工具: get_system_health
🔍 [硬件感知 (Observation)] 返回: [{"soc_temp_c": 48.076, "npu_temp_c": 49, "npu_load": "core0:70%, core1:70%, core2:70%","mem_avail_mb": 4392, "hardware_model": "Rockchip RK3588 (8GB)"}]
========================================================

🤖 [Edge Agent 推进决策 / 终局汇报]:
--------------------------------------------------------
设备健康：SOC 48.1°C（正常，未超温），NPU 三核平均负载各约 70%，可用内存 4392MB。当前 LED 处于“心跳”模式，LED 正在呼吸闪烁。

巡检守护状态未知（请先确认是否在运行或查 get_patrol_status）。
[perf] prefill 1767 ms / 171 tok = 96 tok/s  |  generate 6199 ms / 72 tok = 11 tok/s  |  peak 2312 MB
"""


def run(name, text, expect_first, expect_path):
    p = RoundParser()
    t = 100.0
    for ch in text:
        p.feed(ch, t)
        t += 0.02
    final = [s for s in p.sentences if s["section"] == "final"]
    use = final if (p.seen_final and final) else p.sentences
    print("=" * 72)
    print(name)
    print("  path=%s seen_final=%s 句数=%d 终局句数=%d" % (
        p.path, p.seen_final, len(p.sentences), len(final)))
    for k, s in enumerate(p.sentences, 1):
        print("   #%d [%s] %.2f  %s" % (k, s["section"], s["t"] - 100.0, s["text"]))
    got = use[0]["text"] if use else None
    print("  首句 = %r" % (got,))
    check(name, "首句", got, expect_first)
    check(name, "路径", p.path, expect_path)
    return got == expect_first


run("CASE A 工具链 + 终局", CASE_A,
    "开发板现在负载很轻，温度也正常。", "llm")
run("CASE B 无终局（路径 B）", CASE_B,
    "有一天，一只企鹅走进酒吧，问老板有没有鱼。", "llm")
run("CASE C 快速通道（ESP32 行首）", CASE_C,
    "ESP32 云台插着，但 tracker 和 bridge 两个服务没启动。", "fast")
run("CASE D 真实样本", CASE_D,
    "设备健康：SOC 48.1°C（正常，未超温），NPU 三核平均负载各约 70%，可用内存 4392MB。",
    "llm")

print("=" * 72)
if FAILS:
    print("失败 %d 项:" % len(FAILS))
    for f in FAILS:
        print("  · " + f)
    sys.exit(1)
print("全部通过")
