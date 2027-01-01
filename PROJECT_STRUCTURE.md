# 仓库目录与迁移对照

[首页](README.md) · [EdgeVision](edgevision/README.md) · [EdgeAgent](edgeagent/README.md) · [实测](docs/BENCHMARKS.md)

从 2027-01-01 起，项目源码按职责组织。下表适用于当前工作树。检出历史提交、复查历史日志时请使用记录当时的路径。板端绝对路径沿用原有安装布局。

| 原目录或文件 | 现在的位置 |
| --- | --- |
| `deploy/cpp/CMakeLists.txt`、`3rdparty/`、`web/` | [edgevision](edgevision/) 下的同名入口 |
| `deploy/cpp/src/`、`include/` 的 RKNN、后处理 | [edgevision/inference](edgevision/inference/) |
| MPP、RGA、`dashboard_media.hpp` | [edgevision/media](edgevision/media/) |
| 主程序、渲染、投影、流水线 | [edgevision/pipeline](edgevision/pipeline/) |
| `deploy/cpp/{src,include}/tracking/` | [edgevision/tracking](edgevision/tracking/) |
| `deploy/cpp/bench/` | [edgevision/benchmark](edgevision/benchmark/) |
| `lab/vision/` | [edgevision/gateway](edgevision/gateway/) |
| `deploy/cpp/tests/`、`tests/test_eval_tracks.py`、`lab/tests/` 中的网关检查、故障注入和 PC 查看器 | [edgevision/tests](edgevision/tests/) |
| `lab/agent/` | [edgeagent/agent](edgeagent/agent/) 与 [edgeagent/patrol](edgeagent/patrol/) |
| `led_control.hpp`、`detection_broadcast.hpp` | [common](common/) |
| `lab/voice/`、其余 `lab/tests/` | [edgeagent/voice](edgeagent/voice/) 与 [edgeagent/tests](edgeagent/tests/) |
| `esp32_gimbal/host/`、云台说明、桥接程序 | [edgeagent/gimbal](edgeagent/gimbal/) |
| `esp32_gimbal/main/`、`diag_power/`、ESP-IDF 配置与构建脚本 | [edgeagent/firmware](edgeagent/firmware/) |
| `convert/`、`simulate/` | [models](models/) |
| `lab/build/`、`lab/services/` | [scripts/build](scripts/build/) 与 [services](services/) |
| `lab/tools/`、`lab/scripts/`、`lab/docs/` | [探针](scripts/probes/) · [诊断](scripts/debug/) · [证据](docs/evidence/) |
| `learn/`、`lab/ipc/` | [examples/learn](examples/learn/) 与 [examples/ipc](examples/ipc/) |
| `bev/`、`gateway/`、`pipeline/`、`track/`、`demo/`、旧 Python 测试 | [examples/python](examples/python/) |

## 保留的目录

- [stereo3d](stereo3d/README.md) 有独立构建和子仓库同步路径。运行时检查相机是否被占用。
- [tools](tools/README.md) 是工作区工具的脱敏镜像。[lab](lab/README.md) 仅保留历史草稿与旧测试记录。
- `data/`、`outputs/`、原构建缓存、个人材料和本地测试产物沿用原来的忽略规则。旧 CMake 缓存包含绝对路径，请在新构建目录配置。
- [docs](docs/) 保存架构、性能、问题和面试笔记。[当前状态](docs/CURRENT_STATUS.md) 区分部署与实验，引用指标以 [BENCHMARKS](docs/BENCHMARKS.md) 为准。

## 共享接口与构建

视觉网关和云台追踪进程共用 `common/detection_broadcast.hpp`。消费者按固定长度收取完整帧。巡检、8088 和 Agent 共用 `common/led_control.hpp`。手工编译时要加入 `-Icommon`，Agent 路由测试还需要 `-Iedgeagent/agent`。

- [板端隔离构建及实机回归](edgevision/README.md#实机硬件回归)
- [Agent 部署和声学验收](edgeagent/README.md#板端回归)
- [服务名与安装位置](services/README.md)
