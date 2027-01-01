# RK3588 Edge AI

这个仓库包含两个共用 RK3588 开发板的项目。**EdgeVision** 负责把视频变成结构化检测结果。**EdgeAgent** 根据用户指令查询设备、管理服务并控制云台。两者通过 TCP 共享检测结果，也能分别运行。

| 项目 | 从哪里开始 | 如何验证 |
| --- | --- | --- |
| [EdgeVision · 边缘视觉推理系统](edgevision/README.md) | [RKNN 推理](edgevision/inference/) · [媒体处理](edgevision/media/) · [流水线](edgevision/pipeline/) · [跟踪](edgevision/tracking/) · [视觉网关](edgevision/gateway/) | [板端基准](docs/BENCHMARKS.md) · [测试](edgevision/tests/) |
| [EdgeAgent · 离线多模态追踪系统](edgeagent/README.md) | [Agent](edgeagent/agent/) · [语音](edgeagent/voice/) · [巡检](edgeagent/patrol/) · [云台](edgeagent/gimbal/) · [ESP32 固件](edgeagent/firmware/) | [工具契约](docs/tech_notes/AGENT_TOOLS.md) · [回归](edgeagent/tests/) |

| EdgeVision · 车辆检测与 BEV 看板 | EdgeAgent · 双轴云台与追踪画面 |
| --- | --- |
| ![板端视频看板](docs/images/bev_dashboard_live_720p.jpg) | ![云台实拍](edgeagent/gimbal/docs/images/gimbal_setup.jpg) |

## 先选一条路径

- **阅读代码**　[目录与旧路径对照](PROJECT_STRUCTURE.md) · [系统架构](docs/ARCHITECTURE.md) · [当前状态](docs/CURRENT_STATUS.md)
- **在电脑上验证**　从仓库根目录执行下列命令。云台自测只检查控制逻辑，未使用相机或电机。
- **在 RK3588 上运行**　先看各项目 README。程序在板端原生编译，需要板上的 SDK 和模型。模型、校准集和视频存放在本地 `data/`，不随仓库分发。

```bash
python -m unittest discover -s edgevision/tests
python edgeagent/gimbal/host/test_loopback.py
bash scripts/check_repo.sh
```

## 如何读实测数据

- **视觉部署**　COCO128 同一批图片上，FP32 与 INT8 的 mAP@0.5 分别为 0.6087、0.6002。该数据集来自训练子集，只用于比较两种部署方式。见 [§2.4](docs/BENCHMARKS.md)。
- **视频流水线实验**　板端单路 1080P 视频、源限速 30 FPS，串行与异步三轮中位吞吐量为 22.88 和 30.00 FPS，读帧到发布的 P95 分别为 44.15 和 46.97 ms。见 [§2.25](docs/BENCHMARKS.md)。实验版与已安装的基础看板分开记录。
- **设备控制**　已部署版本在正式路径上通过 34 条 Agent 回归。该轮未验收声学唤醒与播报。见 [§2.30](docs/BENCHMARKS.md)。

[共享头文件](common/) · [模型工具](models/) · [服务配置](services/) · [构建与运维](scripts/) · [学习示例](examples/) · [问题清单](docs/OPEN_ISSUES.md) · [故障复盘](docs/TROUBLESHOOTING.md)
