# lab/ — 项目源码目录

**这里是唯一的源码目录。** 板子上的同名文件都是部署副本，改板子上的不算数。

> ⚠️ **目录名叫 `lab`，但放的是生产线代码，不是练习。**
>
> `lab` 是第 1 周四开的一个名字，后来 9000 网关、Agent、语音、巡检守护
> 四个**正在开机自启的服务**都长了进来，名字就名不副实了。
> **没有改名**，原因写在第七节：板端 `/root/lab/` 是两个 systemd unit 的
> `ExecStart` 路径，仓库改名会和板子对不上，风险大于收益。
>
> 第 1~4 周的**真·练习代码**在 [`../learn/`](../learn/)，那里才是"learning lab"。

> 2026-11-02 重排：原先 72 个文件全部平铺在 `lab/` 根下，找东西靠翻。
> 现在按职责分成 8 个子目录，**顶层只剩这份 README**。

> 📖 **想先了解整个仓库的目录结构**（哪些是主线、哪些是历史遗留、哪些别动），
> 看 [`../PROJECT_STRUCTURE.md`](../PROJECT_STRUCTURE.md)。这份文件只讲 `lab/` 内部。

---

## 一、按职责找东西

| 我要改… | 去这里 |
| :--- | :--- |
| Agent 的工具、prompt、护栏 | [`agent/`](agent/) |
| 语音识别/合成/唤醒 | [`voice/`](voice/) |
| 9000 网关、8080 预览 | [`vision/`](vision/) |
| 回归测试、探针、客户端 | [`tests/`](tests/) |
| systemd unit 文件 | [`services/`](services/) |
| 编译脚本、一键上线 | [`build/`](build/) |
| 历史实验草稿（不要改） | [`drafts/`](drafts/) |
| 攻坚工具源码 | [`tools/`](tools/) |
| 一次性调试脚本 | [`scripts/`](scripts/) |

---

## 二、六个目录的详细内容

### `agent/` — 边缘智能体（3 个源文件 + 3 个诊断脚本）

| 文件 | 是什么 | 部署到板上 |
| :--- | :--- | :--- |
| `rkllm_embodied_agent.cpp` | **Agent 主体**：10 个硬件工具、sys_prompt、快速通道、护栏 | `/root/rkllm_deploy/rkllm_embodied_agent.cpp` |
| `edgevision_patrol_daemon.cpp` | **巡检守护快层**：5 s 周期采温度/NPU/视觉帧，迟滞状态机控 LED，**刻意不加载 LLM** | `/root/lab/edgevision_patrol_daemon` |
| `edgevision_agent_server.cpp` | 8088 HTTP/JSON RPC 控制面 | 单独 `g++`，见文件头注释 |
| `diag_patrol_launch.sh` | 守护启动失败诊断 | `/root/` |
| `verify_state.sh` | 验证运行态快照是否真实 | `/root/` |
| `probe_led_hardware.sh` | 探针：LED heartbeat 是否真的出光 | `/root/` |

> **这 7 个工具**（`lab/agent/rkllm_embodied_agent.cpp` 的 schema 里数得出来）：
> `get_system_health` / `get_led_status` / `control_led` / `get_vision_telemetry` /
> `get_patrol_events` / `get_patrol_status` / `control_service`

### `voice/` — 语音交互

| 文件 | 是什么 |
| :--- | :--- |
| `voice_gateway.cpp` | **语音编排**：ASR 子进程、软唤醒、半双工、TTS 分段播报、fork Agent。**无麦克风时自动降级成纯文本模式**（见下） |
| `tts_daemon.cpp` | **TTS 常驻守护**（纯 CPU 推理，不碰 ALSA/RKNN），首段合成 1 s 靠它 |
| `voice_start.sh` | 启停脚本（含 `Speaker on`、`fuser -k` 清麦克风） |

> **没有麦克风也能跑 Agent。** 网关启动时检查 `VGW_MIC_DEV`（默认 `hw:0,0`）
> 对应的 `/dev/snd/pcmC*D*c` 是否存在；不存在就跳过 ASR、不开 ASR 子进程，
> 直接进纯文本模式：stdin 一行问题 → Agent → stdout 回答，不碰 ALSA。
>
> ```bash
> # 强制文本模式（有麦克风也行）
> ./voice_gateway --no-asr
> # 只问一句，不交互（最省事，复现时用这个）
> ./voice_gateway --ask "现在板子温度多少"
> # 设备号不对时改环境变量，不要改代码
> VGW_MIC_DEV=hw:1,0 VGW_SPK_DEV=hw:0,0 ./voice_gateway
> ```
>
> 为什么值得有这条路径：`--ask` 和 `--no-asr` 都在 `asr_start()` **之前**返回，
> 整条链只需要 `.rkllm` 模型 + `librkllmrt.so`，不需要任何声卡。
> 而语音链路要 ASR/TTS 模型 + 采集设备 + 扬声器三样齐全 —— 复现门槛差一个量级。


### `vision/` — 视觉底座（**全项目的脊柱**）

| 文件 | 是什么 |
| :--- | :--- |
| `edgevision_gateway.cpp` | **9000 TCP 定长帧推流网关**（248 B/帧），`edgevision.service` 跑的就是它 |
| `edgevision_preview_real.cpp` | 8080 MJPEG 实时预览（检测框 + 3D 棱边 + BEV 小地图） |
| `cam_stream_server.cpp` | 8080 的另一实现（裸 V4L2，学习期） |
| `patch_gateway_dflfree.py` | 把 DFL-Free 后处理打进网关的补丁（历史工具） |

> ⚠️ **9000 网关不在 `deploy/cpp` 里。** `deploy/cpp` 的 6 个 target 没有一个是网关，
> 那些只做单张 jpg / 看板。网关源码在这里，靠 `build/build_w4_gateway.sh` 手写 g++
> 编译，并且 `#include "rknn_engine_dfl_free.h"` + `-I/root/edgevision/deploy/cpp/include`，
> **源码级依赖 `deploy/cpp`**。改网关时两边都要看。
>
> **2026-11-02 已去掉 `w4_` 前缀**（原名 `w4_edgevision_gateway.cpp`）：它第 4 周写，
> 但早已是项目主线，不是练习。改名后仓库里叫 `edgevision_gateway.cpp`。
> **板端仍叫 `w4_edgevision_gateway.cpp` / 二进制 `w4_edgevision_gateway` 不变**——
> 因为 `edgevision.service` 的 `ExecStart` 和多个排查脚本的 `pgrep -f` 依赖这个名字。
> 改代码后要用 `scp lab/vision/edgevision_gateway.cpp rk3588:/root/lab/w4_edgevision_gateway.cpp`。

### `tests/` — 自测工装与客户端

**改完代码必须跑的四个**：

| 文件 | 是什么 |
| :--- | :--- |
| `regress.py` | 回归 34 条，检查必要和禁止出现的内容 |
| `explore.py` | **探索 15 项**：撞未知边界（注入 / 矛盾 / 越权 / 假成功） |
| `loop_check.sh` | **声学回路连通性自检**：不过就退出，堵死"没测量却产出数字" |
| `test_e2e.sh` | 语音端到端自测（板子自己说给自己听） |

**其余**：

| 文件 | 是什么 |
| :--- | :--- |
| `check_gateway.py`、`gateway_fault.cpp` | 实机并发收流、短连接和故障注入 |
| `check_live.py` | 实机 LED、8088、9000、8080、8090 和退出检查 |
| `audio_devices.sh` | 声学自检与端到端脚本共用，和两个脚本放在同一目录 |
| `bench_voice.sh` | 唤醒词命中率基准 |
| `bench_params.sh` | 参数扫描（`-O2/-O3` × 上下文长度） |
| `test_kws.sh` | 唤醒词手动实测（**独占麦克风**，跑前必须停网关） |
| `agent_multistep_demo.py` | 多步演示闭环编排器（纯标准库） |
| `agent_regression_test.py` | PC 端回归测试器 |
| `bench_contention_sampler.py` | NPU 竞争实测采样器 |
| `edge_agent_client.py` | PC 端 Agent 交互客户端 |
| `pc_client_viewer.py` | PC 端 9000 推流查看器 |
| `run_agent_test.py` | 板端 Agent 测试驱动 |

### `services/` — systemd unit（6 个 .service + 4 个配置）

| 文件 | 装到板上 |
| :--- | :--- |
| `voice-gateway.service` | `/etc/systemd/system/`（**含 `Conflicts=edgevision.service`**） |
| `tts-daemon.service` | `/etc/systemd/system/` |
| `edgevision-dashboard.service` | `/etc/systemd/system/`（读 mp4，**不占摄像头**） |
| `edgevision-dashboard-cam.service` | `/etc/systemd/system/`（**8090 摄像头模式，2026-11-12 新增**，占摄像头） |
| `edgevision-dashboard-cam.default` | `/etc/default/`（`DASH_CAM` / `DASH_PORT`） |
| `edgevision-preview.service` | `/etc/systemd/system/`（**8080 预览，2026-11-12 新增**，占摄像头） |
| `edgevision-preview.default` | `/etc/default/`（`PREVIEW_CAM` / `PREVIEW_CONF`） |
| `edgevision-patrol.service` | `/etc/systemd/system/` |
| `edgevision-patrol.default` | `/etc/default/`（`PATROL_ARGS`） |
| `edgevision-cam2.conf` | `/etc/systemd/system/edgevision.service.d/cam2.conf`（drop-in，把网关从坏 cam1 切 cam2） |

> **为什么 preview 也用 unit**：2026-11-12 之前它是手动进程，`pkill` 停不掉
> （SIGTERM 卡在 `pthread_join`，HTTP 线程阻塞在 `accept()`，双死锁），
> 而且 Agent 完全管不到。unit 里 `KillSignal=SIGKILL` + `SuccessExitStatus=SIGKILL`
> 两行配合，既不卡死、`stop` 后状态也正确（`inactive` 而非 `failed`）。

### `build/` — 编译与上线（6 个）

| 文件 | 干什么 |
| :--- | :--- |
| `deploy.sh` | **一条命令上线**：同步 → 板上编译 → 可选重启。只覆盖 Agent 与语音网关两个源文件 |
| `build_embodied_agent.sh` | 板上编译并启动 Agent |
| `build_patrol_daemon.sh` | 板上编译巡检守护 |
| `build_w4_gateway.sh` | 板上编译 9000 网关 |
| `build_preview.sh` | 板上编译 8080 预览 |
| `build_and_run_agent.sh` | 编译并运行 `test_tools2`（旧测试） |

> ⚠️ **`deploy.sh` 覆盖不全**：它只管 Agent 和语音网关。改网关（9000）、巡检守护、
> TTS、预览页**它不管**，得用对应的 `build_*.sh`。这是当前的真实缺口。

### `drafts/` — 历史实验草稿（31 个，**不要改**）

10-20 ~ 10-27 攻坚期的一次性脚本。**结论已固化进 `docs/`**，留着只为查历史：

- `_p0_*`（7 个）：Agent 工具层 P0 修复期，结论在 `docs/p0_smoke_evidence.md`
- `_p6_*`（3 个）：task-6 编译/冒烟
- `bench_mjpg_decode*.cpp`、`bench_cam_fps*.cpp`：MPP 硬解与摄像头帧率攻坚
- `check_*.cpp` / `find_nonzero.cpp` / `inspect_anchor.cpp` / `probe_scores.cpp` / `test_*.cpp`：INT8 量化与后处理调试
- `w4_d23_signal.cpp` / `w4_d24_epoll.cpp`：第 4 周学习练习（信号 / epoll）
- `w4_edgevision_preview.cpp`：8080 预览的旧版本
- `*.from_board`：从板子回拉的临时副本

### `tools/` — 攻坚工具源码（51 个）｜`scripts/` — 一次性脚本（26 + 15 个）

见各自目录的 README。都是从板端 `/root/lab/` 抢救回来的。

---

## 三、改了代码怎么上线

```bash
cd rk3588-edge-ai/lab/build
./deploy.sh agent            # 同步 + 编译，不重启
./deploy.sh agent --restart  # 同步 + 编译 + 重启语音网关（会等 70s 就绪）
./deploy.sh gateway          # 语音网关同理
```

`deploy.sh` 会**先编译再替换**：编译失败就保留旧二进制，不会把板子弄成不能跑。
它用 `dirname "$0"` 自己定位，**从任何目录调用都行**。

Agent 的两个本地头 `gimbal_intent.hpp`、`led_control.hpp` 随源码一起上传，板上临时目录编译成功后才替换。手工编译 8088 和巡检守护时也要带上 `led_control.hpp`。旧入口 `deploy_now.sh` 转调 `deploy.sh agent`。

`deploy.sh gateway` 仅更新语音网关。另行编译 9000 和云台时，先把 `deploy/cpp/include/detection_broadcast.hpp` 放到板上对应 include 目录。服务文件、环境文件和测试脚本需要分别同步。换 USB 口后检查 `/dev/v4l/by-path/` 和 `/dev/snd/by-path/`，相机与麦克风的接口号不同。


---

## 四、改完必须做的两件事

```bash
python3 /root/regress.py     # 34 条已知行为，必须全绿
python3 /root/explore.py     # 15 项边界探测，看有没有新发现
```

两个脚本会真实启停服务、控制灯和云台。请在空闲板上运行，结束后核对云台、桥接和看板的状态。仅当语音网关原本运行时才自动恢复，传入 `--keep` 则保持停用。失败返回非零。

语音测试需要 TTS 常驻、麦克风空闲、板载扬声器能被麦克风听到。先运行 `bash loop_check.sh -v`，再运行 `bash test_e2e.sh`。自检低于 8 dB 时不能计算唤醒率。

### 实机硬件回归

从板端源码根目录执行，先按 [BENCHMARKS §2.30](../docs/BENCHMARKS.md) 准备本地测试二进制。使用真实相机、NPU 和 LED，网络命名空间只隔离端口。先检查设备空闲、工作灯为心跳模式。测试会短暂闪灯。

```bash
source lab/services/edgevision.default
export EV_MODEL=/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn
export EV_WEB=/root/edgevision/deploy/cpp/web/dashboard.html
unshare -n bash -ec 'ip link set lo up; python3 lab/tests/check_gateway.py ./gateway ./fault "$1"' bash "$GATEWAY_CAM"
unshare -n bash -ec 'ip link set lo up; python3 lab/tests/check_live.py "$1"' bash "$GATEWAY_CAM"
```


---

## 五、板子上的目录（**和仓库结构不同**）

| 板上路径 | 内容 |
| :--- | :--- |
| `/root/rkllm_deploy/` | Agent 二进制 + 2.98 GB 模型 + `rkllm.h` + 运行库 |
| `/root/voice_gateway` + `.cpp` | 语音网关二进制与源码副本 |
| `/root/tts_daemon` + `.cpp` | TTS 常驻服务 |
| `/root/lab/` | 网关/守护二进制、大量历史探针（243 个文件） |
| `/root/edgevision/` | 视觉引擎 `deploy/cpp/build_release/`、`data/videos/highway_traffic.mp4` |
| `/root/asr/` | 全部模型：Paraformer、VITS、KWS、VAD、两版 runtime |
| `/root/patrol/` | `patrol_events.log` / `llm_pending.jsonl` / `patrol_state.json` |

短名入口是**软链接**，全指向正本：

```bash
bp.sh -> bench_params.sh      bv.sh -> bench_voice.sh      te.sh -> test_e2e.sh
tk.sh -> test_kws.sh          vs.sh -> voice_start.sh
```

> 2026-10-31 之前它们是实体副本，各自漂移过。`vs.sh` 停在 10-29 版，
> 缺 `amixer -c 2 cset numid=16 on`——用它启动网关**完全没声音，日志却显示播放完成**，
> 正好掉回"假成功"那个坑。改成软链接后就再也漂不了。

---

## 六、源码与部署的漂移检查

```bash
# 本地算规范化 md5（去掉 \r），板上直接算
for f in agent/rkllm_embodied_agent.cpp voice/voice_gateway.cpp tests/regress.py tests/explore.py; do
  printf "%-38s %s\n" "$f" "$(tr -d '\r' < $f | md5sum | cut -c1-8)"
done
ssh rk3588 'md5sum /root/rkllm_deploy/rkllm_embodied_agent.cpp /root/voice_gateway.cpp'
```

md5 不一致 = 有人在板上直接改了代码，或者本地改了没部署。**以本地为准**。

---

## 七、这个目录的已知问题

1. **`lab/` 这名字名不副实**：9000 网关、Agent、语音、巡检守护四个**在跑的服务**都在这里，
   而 `deploy/cpp`（听名字才是"正式代码"）反而不含网关。**暂时不改名**——`lab/` 在全仓被
   引用 116 次，改名收益不抵成本。
2. ~~**`w4_` 前缀会误导**~~ **已在 2026-11-02 修掉**：`w4_edgevision_gateway.cpp` →
   `edgevision_gateway.cpp`，`w4_edgevision_preview_real.cpp` → `edgevision_preview_real.cpp`。
   板端文件名保持 `w4_` 不变（unit 与 pgrep 依赖）。
   注意 `drafts/` 里还有 `w4_d23_signal.cpp`、`w4_d24_epoll.cpp`、`w4_edgevision_preview.cpp`
   ——**那几个是真的第 4 周练习与旧版本**，前缀是对的。
3. **`deploy.sh` 覆盖不全**：只同步 Agent 与语音网关，其余各有自己的 build 脚本。
4. **248 B 帧协议常量重复 3 份**：`agent/rkllm_embodied_agent.cpp`（约 539~554 行）、
   `esp32_gimbal/host/gimbal_control.py`（16~22 行）、`agent/edgevision_patrol_daemon.cpp`
   （约 275~281 行）各写了一遍，没有共享头文件。改协议要同时改三处。
