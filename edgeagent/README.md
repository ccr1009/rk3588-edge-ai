# EdgeAgent · 离线多模态智能追踪系统

[仓库首页](../README.md) / [工具契约](../docs/tech_notes/AGENT_TOOLS.md) / [云台实拍与标定](gimbal/README.md)

用户可以通过文字或语音查询设备状态、切换追踪目标和控制服务。语音网关把识别文本交给 Agent。明确的控制指令可以走规则通道，复杂查询由板端 Qwen3.5-2B 调用工具。巡检和云台控制各自运行，逐帧跟踪无需等待大模型生成回答。

| 模块 | 职责与源码 |
| --- | --- |
| `agent/` | [RKLLM、意图路由与工具调用](agent/rkllm_embodied_agent.cpp) · [8088 控制接口](agent/edgevision_agent_server.cpp) |
| `voice/` | [语音网关](voice/voice_gateway.cpp) · [常驻 TTS](voice/tts_daemon.cpp) |
| `patrol/` | [巡检状态机](patrol/edgevision_patrol_daemon.cpp) · [共享 LED 控制](../common/led_control.hpp) |
| `gimbal/` | [追踪进程](gimbal/host/w4_edgevision_gimbal_preview.cpp) · [目标选择](gimbal/host/gimbal_target.hpp) · [USB 桥接](gimbal/host/gimbal_bridge.py) |
| `firmware/` | [ESP32-S3 固件](firmware/main/) · [ESP-IDF 构建入口](firmware/build.ps1) |
| `tests/` | [行为回归](tests/regress.py) · [边界探测](tests/explore.py) · [声学回路](tests/loop_check.sh) · [端到端语音](tests/test_e2e.sh) |

## 独立验证

电脑上从仓库根目录运行 `python edgeagent/gimbal/host/test_loopback.py`。测试覆盖协议和控制律，不能代替真实舵机响应测量。

板端从仓库根目录编译以下两个不依赖大模型的程序，输出到 `edgeagent/build/`。构建不会启动服务。

```bash
bash scripts/build/build_agent_server.sh
bash scripts/build/build_patrol_daemon.sh
```

[部署脚本](../scripts/build/deploy.sh) 在电脑上通过 SSH 同步并在 RK3588 原生编译。目标 `agent` 更新 Agent，目标 `gateway` 仅更新语音网关。脚本默认用 SSH 别名 `rk3588`，需要板上已有 RKLLM SDK 和模型。它会替换对应程序，只有传入 `--restart` 才重启服务。视觉网关参见 [EdgeVision](../edgevision/README.md)。

## 板端回归

在空闲板上确认测试脚本和服务指向同一版本。脚本会操作 LED、云台和服务，结束后核对服务状态。声学检查要求麦克风空闲、TTS 就绪、扬声器可被麦克风听到。以下命令在板端仓库根目录执行，失败即停止。

```bash
cd edgeagent/tests
python3 regress.py && python3 explore.py && bash loop_check.sh -v && bash test_e2e.sh
```

`audio_devices.sh` 要和声学脚本放在一起。回路未达阈值时，不能用文本回归结果推算唤醒率。最近一次正式部署的验证边界见 [实测 §2.30](../docs/BENCHMARKS.md)。

## 运行约束

云台桥接监听 9100，控制面监听 9101。Agent 可以从 9000 获取检测结果。云台追踪进程也能自己取帧并提供检测流，同一端口只启动一个生产者。语音、看板与视觉服务的互斥关系见 [服务配置](../services/README.md)。
