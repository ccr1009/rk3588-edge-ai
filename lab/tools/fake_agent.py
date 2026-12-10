#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""fake_agent.py —— 假的 agent，用来离线验证 measure_stream.py 的时序/断句/收尾。
输出结构 1:1 照抄 rkllm_embodied_agent_p0（含没有换行的 EdgeAgent> 提示符）。
用法: fake_agent.py [quick|llm]
"""
import sys
import time

MODE = sys.argv[1] if len(sys.argv) > 1 else "llm"


def w(s, flush=True):
    sys.stdout.write(s)
    if flush:
        sys.stdout.flush()


# 模拟 40 s 慢启动
w("========================================================\n")
w("🚀 RK3588 纯端侧原生具身智能体 (On-Device Embodied Agent)\n")
w("[Init] 加载端侧大模型并绑定 NPU 3核与 A76 大核...\n")
time.sleep(1.0)
w("\n🔥 预热中（首轮 system prompt 编码约 30s，之后每轮 10s 内）...")
time.sleep(1.0)
w(" 完成，耗时 2s（上下文已重置，可直接开始对话）\n")
w("\n========================================================\n")
w("💬 已就绪！进入纯端侧 Agent 常驻交互控制台 (秒级响应)\n")
w("========================================================\n")

buf = ""
while True:
    w("\nEdgeAgent> ")
    line = sys.stdin.readline()
    if not line:
        break
    q = line.strip()
    if q in ("exit", "quit", "q"):
        break
    if not q:
        continue

    if MODE == "quick" or q == "云台什么状态":
        # 快速通道：一次性全吐，3 秒内结束
        time.sleep(0.30)
        w("⚡ [快速通道] 规则命中，跳过 LLM\n\n")
        w("🤖 [Edge Agent 推进决策 / 终局汇报]:\n")
        w("--------------------------------------------------------\n")
        time.sleep(0.25)
        w("云台在跑，pan 5.1 度、tilt -19.9 度，")
        time.sleep(0.30)
        w("画面里没有可追的人目标，所以保持不动。\n")
        continue

    # 路径 A：思考 → 工具 → 终局
    w("\n========================================================\n")
    w("👤 [User]: %s\n" % q)
    w("🤖 [Edge Agent 思考与决策]:\n")
    w("--------------------------------------------------------\n")
    time.sleep(0.9)
    w("<tool_call>\n<function=get_system_health>\n</function>\n</tool_call>\n")
    time.sleep(0.2)
    w("\n========================================================\n")
    w("⚙️  [Agent 决策] 触发物理硬件工具: get_system_health\n")
    w('🔍 [硬件感知 (Observation)] 返回: {"soc_temp_c": 51.2, "npu": 23, "note": "偏低。"}\n')
    w("========================================================\n\n")
    time.sleep(0.3)
    w("[perf] prefill 402 ms / 21 tok = 52 tok/s  |  generate 1200 ms / 12 tok = 10 tok/s  |  peak 2101 MB\n")
    w("\n========================================================\n")
    w("🤖 [Edge Agent 推进决策 / 终局汇报]:\n")
    w("--------------------------------------------------------\n")
    time.sleep(0.6)
    w("开发板整体状态良好，负载不高。")
    time.sleep(1.2)
    w("NPU 三核里只有一核在忙，另外两核基本空闲。")
    time.sleep(1.0)
    w("最高温区 51 度，离报警线还远。")
    time.sleep(0.8)
    w("内存还剩 6.8G，够再起一路模型。")
    time.sleep(0.4)
    w("[perf] prefill 380 ms / 30 tok = 79 tok/s  |  generate 3900 ms / 38 tok = 9.7 tok/s  |  peak 2102 MB\n")

w("\n[Agent] 会话结束，NPU 上下文已优雅释放。\n")
