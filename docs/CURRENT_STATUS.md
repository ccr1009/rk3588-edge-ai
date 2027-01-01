# 当前状态快照(CURRENT_STATUS)

> 完整背景看项目根目录的 **`AGENTS.md`**(新对话会自动加载)。

## 一句话
RK3588 EVM3588-B 边缘AI校招项目 + Linux 应用层学习。

## 2027-01-01 · 工作树按两个项目整理

[EdgeVision](../edgevision/README.md) 集中视觉引擎、网关与跟踪实验，[EdgeAgent](../edgeagent/README.md) 集中 Agent、语音、巡检、云台及其固件。参见[旧路径对照](../PROJECT_STRUCTURE.md)。未提交的实验代码随源码迁移。未改变板端安装目录或 systemd 配置，以下历史部署状态仍对应原提交。本轮 SSH 连接超时，尚未进行板端原生编译与实机回归。

## 2026-12-29 · main 已部署到 RK3588，保持原有开机设置

板端从 `ab929e6` 导出源码，独立编译 8 个程序。C++ 测试 384/384、回归 34/34、探索和实机收流均通过，详见 [BENCHMARKS §2.30 补验](BENCHMARKS.md#230-网关设备控制与语音互斥回归2026-12-27临时验证)。已部署 8 个程序和配套配置，正式路径复测通过。按用户要求跳过语音验收，本轮未录音或播放，唤醒与播报未验证。9 个服务均保持 inactive / disabled，需要使用时按需启动。

板端备份在 `/root/edgevision-backups/20261229-173825-ab929e6/`，包含旧文件、校验清单、回滚脚本和验收结果。回滚前停止相关服务和手动实例，核对清单后在板端执行 `python3 /root/edgevision-backups/20261229-173825-ab929e6/restore.py restore`。若安装文件已被修改，先核对差异。

## 2026-12-27 · 网关、Agent 和外设控制可靠性修复（板端隔离验证，未正式部署）

- 9000 和云台共用多客户端广播。推理失败不发空检测，摄像头与监听异常会报告失败。8080、云台和摄像头看板支持稳定设备路径和正常停止。
- Agent 核对用户请求再执行写操作，启停前检查语音互斥与相机占用，启动后检查有效数据。巡检、8088 和 Agent 共用 LED 控制与回读。语音启停按设备路径选卡。
- [实测见 BENCHMARKS §2.30](BENCHMARKS.md#230-网关设备控制与语音互斥回归2026-12-27临时验证)。回归 34/34，探索 15 项和 3 项副作用检查通过。板上正式程序保持原样，9 个服务恢复为 inactive / disabled。
- 剩余验收：耳机检测为 on，回路 −2.2 dB，未达到 8 dB。拔下耳机并确认扬声器可用后，复测 `loop_check.sh` 和 `test_e2e.sh`。文本链路通过不能证明语音唤醒通过。

## 2026-12-14 · 8090 左侧车辆遮挡后续回原 ID（未部署）

- 在高速片上，黑色轿车被灰色 2 号车遮住，旧版从 13 换成 22。现在 `--tracker byte` 只对有明确遮挡证据的轨迹保留最多 1.5 秒，在同一前车另一侧经两次高分确认、匹配唯一后恢复原 ID 和颜色。普通丢失仍为 500 ms。
- 板端两版各跑 535 帧，修复后第 115 帧起重新显示 13 号。其他车辆编号、检测框、分数和匹配阶段不变。只验证了这一个真实遮挡案例，详见 [实测 §2.29](BENCHMARKS.md)。下方第四阶段的一致性数据均为此次修复前的历史基准。

## 2026-12-14 · 8090 RKNN 内存与 INT8 后处理（实验分支，未部署）

- 在下方 1080P MPP/center 组合后追加 `--npu-io dma --npu-core auto` 可复测当前单路低 CPU 配置。输入输出直接绑定 RKNN 分配的内存，未打通从解码器到显示的全链路零拷贝。普通 INT8 可选 `--npu-io int8`。省略两个参数仍用浮点输出、自动调度。
- 同条件各三轮，float → dma 的引擎 P50 为 16.19 → 15.02 ms，读帧至发布 P95 为 44.525 → 43.362 ms，平均进程 CPU 为 0.837 → 0.801 核。两者都保持源限速 30 FPS。优化版 9,000 帧的检测与跟踪摘要和上阶段一致。
- 多上下文只做离线吞吐对照，未将并发结果直接送入有先后顺序要求的跟踪器。详见 [实测 §2.28](BENCHMARKS.md) 和 [审查报告](tech_notes/CPP_NPU_PHASE4.md)。

## 2026-12-14 · 8090 本地 H.264 硬解与预处理（实验分支，未部署）

- 默认行为未变。编译打开 `DASHBOARD_MPP` 后，在 1080P 高速片上推荐 `--decoder mpp --preprocess center --pipeline async --tracker byte --width 1920 --height 1080 --quality 92`。center 是奇数整数倍缩小时的 CPU 中心采样，720P 画布请用 `--preprocess cpu`。
- 同条件三轮中位数，保持约 30 FPS，进程平均 CPU 从 1.366 降到 0.836 核，读帧到发布 P95 从 47.43 降到 44.53 ms。模型输入与 OpenCV 基准逐像素对齐，270 帧实际收流对照上版，排除顶部动态 HUD 后像素一致。
- `DASHBOARD_RGA` 可单独编译。MPP/RGA 的 CPU 负载更低，但同号空档从 6 段增到 17 段，暂不推荐作默认配置。没有人工标注，尚不能判断精度变化。未实现全链路零拷贝、RTSP 或多路并发验证。
- 板内连续收流 30 分钟，54002 帧无跳号。发布端 54003 帧，202 次回绕，检测和跟踪摘要与第二阶段一致。第 5～10 分钟与最后 5 分钟 RSS 中位数增加 4.79 MiB。
- [第三阶段技术报告和命令](tech_notes/CPP_MEDIA_PHASE3.md) · [实测与边界](BENCHMARKS.md) §2.27。

## 2026-12-13 · 8090 两阶段车辆跟踪（本地实验，未部署）

- 新增 `--tracker byte`，对 car 使用卡尔曼预测、匈牙利分配及低分续轨。低分只续已确认 ID，视频标签为 low，雷达同色，原 dets 保持高分。缺测不补画。默认仍为 serial、off，原 greedy 可用。
- 同一高速片 267 帧，greedy / byte 的同号空档 50 / 6 段，仅缺一帧的空档 26 / 2 段。额外两段视频的空档数持平。没有人工 GT，尚不能推断真实换号率。1080P q92、异步、CPU 4–7，byte 三轮约 30 FPS，延迟 P95 中位 47.24 ms。板内半小时连续接收 54001 帧，回绕卡顿仍在。
- [第二阶段审查报告](tech_notes/CPP_MOT_PHASE2.md) · [实测口径](BENCHMARKS.md) §2.26。保留实验开关，待交会和遮挡标注评估。

## 2026-12-13 · 8090 异步流水线（本地分支，未部署）

- 看板新增 `--pipeline async`。输入线程读帧和预处理，主线程运行 RKNN、greedy 跟踪与 BEV 绘制，输出线程编码 JPEG 并发布。两级队列各一个等待位，满时上游等待。默认 `--pipeline serial --tracker off`。不改变看板服务参数。
- 1080P q92、greedy、CPU 4–7、同一段 30 FPS 高速视频，三轮吞吐中位数 22.88 → 30.00 FPS。读到发布 P95 为 44.15 → 46.97 ms。未绑核异步单轮 P95 达 78.53 ms，调度条件影响很大。
- 板内连续收流 30 分钟，收到连续 54002 帧。回绕仍偶发卡顿。未测摄像头、外部网络、语音并发和跟踪精度。详见 [实测、复现和限制](BENCHMARKS.md) §2.25。

## 2026-12-12 · 8090 视频与 BEV 已接入贪心跟踪（本地，未部署）

- **画面防抖已复测**。greedy 让标签优先留在原位，平滑关联车辆的显示框。1080P 同片单帧标签位移 ≥25 px 的次数，主画面 110 → 4、雷达 205 → 8。检测和 ID 未变，显示读数可能稍滞后，漏检时不补画。未确认目标和非跟踪类别改用细框及雷达点。见 [BENCHMARKS §2.24](BENCHMARKS.md)。

- `feature/cpp-mot-tracking` 在第一阶段基础上添加 `--tracker greedy`。默认 `off`，保留原检测 JSON。HUD 与 JSON 现从第 1 帧对齐。
- 开启后，car 在排序前按画布坐标匹配。视频标签、24 个观测点以内的渐变尾迹、雷达点与网页表格共享轨迹 ID 和色位。空检测帧照常更新，回绕清状态。未确认或非 car 的 `track_id` 为空，无有效投影时不画雷达点。画面拥挤时优先保留真实点和框。
- 板端实测 720P q80 开启后 25.00 FPS、1080P q92 为 21.56 FPS（各单轮）。两种模式的看板验收各 6/6，详见 [BENCHMARKS §2.23](BENCHMARKS.md)。这是高分 IoU 基线，下一步仍需处理低分续轨、遮挡、换号评估和长稳测试。

## 2026-12-12 · 8090 车辆跟踪第一阶段（历史记录）

- `feature/cpp-mot-tracking` 从 `a77be72` 开发。板端隔离构建和测试已完成，线上服务未替换。
- 看板新增 `--conf-threshold`、`--nms-threshold`、`--low-conf-threshold`、`--max-frames`。默认显示门槛 0.25，同类 NMS 0.45，低分收集关闭。单圈显示框与原版一致。
- C++ 高分 IoU 跟踪器已通过独立单测和真实 car 框回放。当时尚未接入看板，后续进展见上节。
- [开发报告](tech_notes/CPP_MOT_PHASE1.md) · [实测与限制](BENCHMARKS.md) §2.22。未做整机服务联动回归和跟踪质量评估。

> **2026-12-11 · 语音/路由层的一批实测缺陷 + 232 条判据测试**（详见下方「12-10/11」一节）：
> ①只读咨询守卫：问「有什么进程」时模型曾连写 4 次 LED、5 轮撞上限、一个字没答
> ②ASR 同音字纠错表（真语料：抗板→看板、座机/斗击→舵机、观种/灯钟→跟踪）
> ③「关闭摄像头」分支提前 + 允许省略主语，修「关闭舵机跟踪摄像头」只停追踪不放 UVC
> ④ALSA 设备改 by-path 解析，修声卡编号漂移导致网关每 5 秒重启（和 /dev/videoNN 同一个病）
> ⑤云台 `locked` 切 hold 后不清零，导致 `mode=hold locked=true` 自相矛盾
> ⑥判据测试 134+23+50+25 = **232 条**，本地与板上各跑一遍
>
> 此前更新:**2026-12-09 · 云台接入 Agent + 多类别追踪**（详见下方「12-09 云台接入」一节）：
> ①Agent 里那句写死的「舵机云台还没接入」换成**现场探测四态**（lsusb / systemctl / 9101）
> ②tracker 新增 9101 控制面（独立线程，实测 `/stream` 拉流时 `/status` 4004ms 超时而控制面 0.7ms）
> ③追踪目标从写死 person 改成 COCO 80 类可选，加锁定迟滞 + 相机运动补偿（43 项单测）
> ④顺带修 3 个真缺陷：`/status.objects` 恒 0、`det_count` 恒 0、启动姿态两个真源
> ⑤gimbal 两个 unit 收进 `services/`（7→9 个），回归 **23/23**。
>
> 更早:**2026-11-21 凌晨 · 安全止血 + 主链路复原**（详见下方「11-20/21 收尾」一节）：
> ①板子 root 口令已换（历史里泄露的那份失效）②8 个脱敏提交终于 push 上 `origin/main`
> ③11-11 的断帧加固真正编进了板上二进制 ④顺手抓到一个**编出 x86 桩假推理**的构建缺陷（TROUBLESHOOTING 第 58 条）
> ⑤`edgevision.service` 板端回读对齐，OPEN_ISSUES #15 关闭。
>
> 再往前:**2026-10-30 晚 · 语音链路收尾**(软唤醒上线 / Agent 首轮预热 **28s→1s** / TTS 常驻实测 **5s→1s**)——详见下方 M2 小节。同日更早一次是语音链路实测结果归位(M2 小节 + `BENCHMARKS.md` 2.11 节);此前是 2026-10-28 的 Agent「报警阈值可发现性」缺陷修复;再往前是 2026-10-26 的 `rkllm_init failed`(NPU IOMMU 4 GiB 地址空间耗尽),见下方「关键运行约束」

## 2026-12-10/11 语音与路由层：从「说了没反应」到 232 条判据测试

> 起因：2026-12-10 用户实测 8 条云台指令，**4 条没执行、答成了现状**。
> 例如「关闭舵机跟踪」收到「云台现在hold模式，我只能按类别追」。
> 逐个排查后发现不是单点 bug，而是「字面子串路由」这个架构在三处同时失效。

### ① 只读咨询禁止写硬件（P0，安全）

用户只问「现在还有什么任务进程」，模型**连续执行 4 次 `control_led(heartbeat)`**，
5 轮撞上限，一个字都没回答出来。

根因：它把 `get_patrol_status` 返回的 verdict（"没有任何进程会自动根据温度切换 LED"）
当成了"我应该去把 LED 设好"。而当时的四道闸（`g_service_in_turn` / `g_gimbal_in_turn` /
`g_start_in_turn` / 灯控守卫）**全都拦不住** —— 因为它们要求"本轮在聊某个具体对象"，
而"问进程"这句里一个硬件名词都没有。

修法：新增 `g_readonly_query` + `readonly_write_guard()`，三个写工具统一拦。
判据抓**提问的性质**（要一份清单/一个数字），不枚举"用户会怎么问"。
反向用例：「把进程杀掉」含"进程"但不在只读表里，不能被误拦。

### ② ASR 同音字纠错表（真语料驱动）

ASR 把领域词识别错，Agent 整套关键词路由就全失配。板上 `journalctl` 攒的真实错法：

| ASR 给的 | 实际说的 | 板上出现次数 |
| :--- | :--- | :--- |
| 抗板 | 看板 | 3 |
| 座机 | 舵机 | 2 |
| 斗击 | 舵机 | 1 |
| 观种 / 灯钟 | 跟踪 | 2 |
| 开发榜 | 开发板 | 2 |

纠错层放在 `run_agent_turn` 第一行 —— 这是唯一收口（语音/终端/argv/测试四条通道都过），
且必须早于四个 `g_*_in_*` 标志的赋值，否则会「路由进了云台分支、守卫却是 false」。

**为什么不上 hotwords**：查证结论是 Paraformer **不支持**（官方文档：仅 transducer），
且是**静默忽略** —— 配了不报错、只是不生效。SeACo 变体在 sherpa-onnx 里没有解码通路，
升级版本也无解（CHANGELOG 里没有一条 Paraformer 热词相关）。

### ③ 「关闭 X」类指令的三个错位

| 用户说的 | 修前 | 修后 |
| :--- | :--- | :--- |
| 关闭舵机跟踪 | ✅ hold | ✅ hold |
| 关闭舵机跟踪摄像头 | ❌ hold 抢走，只停追踪不放 UVC | ✅ 关摄像头 |
| 关闭摄像头 | ❌ 进不了云台分支，掉 LLM 调 `control_led(off)` | ✅ 关摄像头 |
| 关闭gimbal-tracker | ❌ 当状态汇报 | ✅ 执行 systemctl |

三个独立原因：`hold` 分支排在关摄像头**之前**（`wants_hold` 的「关闭+追踪动词」判据同时命中）；
入口判据要求句中有「舵机/云台」而用户会省略；点了完整单元名却没人认。

### ④ ALSA 设备改 by-path（和 `/dev/videoNN` 同一个病）

重启后语音网关起不来，每 5 秒重启一次：

```
! 未找到麦克风采集设备 hw:5,0     ← card5 变成了 rockchip-hdmi0
```

声卡编号取决于 USB 枚举顺序，重启就变。这块板接了两颗**同型号 HDI Webcam**
（VID:PID 相同、无序列号），连 `/dev/snd/by-id` 都会撞车，只剩一条链接。
唯一稳定的是 by-path（USB 物理口）。

- unit 的 `VGW_MIC_DEV` / `VGW_SPK_DEV` 改 `/dev/snd/by-path/...`
- `voice_gateway.cpp` 新增 `resolve_alsa_dev()`，启动时把路径解析成 `hw:C,D`
- 顺带修扬声器：原配 `hw:1,0` 是 `rockchipdp1`（DP 音频），实际耳机口是 ES8388

实测：`ALSA 设备解析: MIC ...0:1.2:1.2 → hw:3,0 | SPK .../platform-es8388-sound → hw:2,0`

**当天同一块板还踩到摄像头版本**：`GIMBAL_CAM` 用 by-id 时解析到错的那颗，
云台报「启动成功、30fps 正常」但画面全黑、`det=0`、永远 `LOST`。
两颗摄像头 `2-1.1` 画面全黑（坏），`2-1.2` 正常。改 by-path 后立刻 `LOCKED`。

### ⑤ 云台 `locked` 状态残留

`locked` 只在 `track_mode` 分支里赋值，切到 hold/home/manual 后整段不执行，
于是永远停在 `true`：

```
mode=hold  locked=true  has_target=false     ← 自相矛盾
```

用户说「停止舵机跟踪」，得到「云台停了」；但 `locked=true` 让下游读到"仍锁着目标"，
「停了」和「还在追」两种说法都能自圆其说 —— 用户看到的就是"舵机没有正常停止"。

### ⑥ 测试：134 + 23 + 50 + 25 = 232 条

| 套件 | 条数 | 覆盖 |
| :--- | ---: | :--- |
| `test_class_route.cpp` | 134 | 云台意图（原 104 + 实测 8 条 + 反向断言 22 条） |
| `test_guard.cpp` | 23 | 只读咨询判定 + 写操作签名 |
| `test_routing.cpp` | 50 | ASR 纠错表 + 纠错前后对比 |
| `test_closing.cpp` | 25 | 「关闭 X」全部说法 |

另加 `probe_route.cpp`：把一句话的五层判据并排打出来。
以后遇到「说了没反应」，0.1 秒就能看出是哪一层挂了，不用起模型等 10 秒。

**这一轮最重要的教训**：

1. **只测自己想到的那一种说法 = 没测。** 上一轮改了「关闭舵机摄像头」这个分支，
   只验了这一句话就收工，结果「关闭舵机跟踪摄像头」「关闭摄像头」「关闭gimbal-tracker」
   三种变体全错 —— 而它们都是用户真会说的。
2. **反向断言比正向断言值钱。** 「停止看板」必须**不**进云台分支，
   这条比"「停止舵机」要能停"更能防止回归（前者错的时候用户完全看不出来）。
3. **同一个概念存两处，必然漂移。** "什么算服务"原先有四份互不同步的字面表，
   收敛成 `has_service_object()` 后，「关闭看板」不再被裸「停」字抢走。


## 2026-12-09 云台接入 Agent：修掉「写死的旧事实」+ 多类别追踪

> 起因：2026-12-08 23:30 用户问云台，Agent 答「舵机云台还没接入，需要 ESP32 通过 USB 连上」。
> 用户当场指出「实际上我已经接入了」。核查发现云台**早已接入并跑了 1 小时 12 分**。

### ① 根因：把运行时事实写成了代码常量

- 2026-11-12 云台确实没接。当天实测说「启动舵机跟随」，2B 模型调了
  `control_service(name=voice)` 把自己关掉 → 当时的正确止血是在
  [`edgeagent/agent/rkllm_embodied_agent.cpp`](../edgeagent/agent/rkllm_embodied_agent.cpp) 里写死一句
  「舵机云台还没接入」并 `return true` 短路，同时 prompt 禁止为云台调任何 `control_service`。
- 2026-11-17 云台跑通，**这句话没人回来删**。
- 修法不是再写一句新常量，而是**每次现查三处真源**：

| 真源 | 查什么 | 判据 |
| :--- | :--- | :--- |
| `lsusb` | 有没有 `303a:1001` | 物理插没插 |
| `systemctl is-active` | tracker / bridge | 服务起没起 |
| `127.0.0.1:9101`（80 ms） | 控制面应答 | 活着、能控 |

四态：`alive` / `degraded`（tracker active 但控制面不应答）/ `stopped`（tracker 没跑）/
`unplugged`（USB 也没有）。**判据的主次**：tracker 才是"能不能控"的决定项——
实测遇到过 `tracker=inactive, bridge=active`（bridge 有 `Restart=always`），
写成"至少一个在跑=degraded"会把"根本没在跑"说成"卡住了"。

### ② 新增能力

- **控制面 `9101`**（独立线程 + `select(200ms)`）：`GET STATUS` / `SET CLASS` / `SET MODE` /
  `SET ANGLES` / `HOME` / `PING`。所有写命令**写后回读**，不一致回 `ERR 5 readback_mismatch`。
  **为什么不挂 8080**：8080 的 HTTP 线程单线程阻塞，实测有 `/stream` 客户端时
  `/status` **4004 ms 超时**，而 9101 同期 **0.7 ms**。挂 8080 = 一开网页云台就失控。
- **多类别追踪**：`--target-class <名字|下标>`，COCO 80 类任选（原来写死 `person`）。
- **锁定迟滞 + 相机运动补偿**：抽成 [`gimbal_target.hpp`](../edgeagent/gimbal/host/gimbal_target.hpp)
  纯函数，43 项单测。补偿用**已知的云台转角**而不是光流（自己转了多少度是已知量，
  比估计量准且省 CPU）。对照数据：云台转 7°，补偿后 IoU **1.000**，不补偿 **0.145**。
- **Agent 工具**：`get_gimbal_status` / `control_gimbal(action, target)`；
  `control_service` 服务表新增 `gimbal` 别名（7 个别名 / 9 个 unit）。
  服务表里原来**没有舵机**才是 2026-11-12 自杀事故的根因，放进表里是根因级修法。

### ③ 顺带修掉的三个真缺陷

1. **`/status` 的 `objects` 恒为 0**：原来统计的是 `bev_objects.size()`（3D 反投影成功数），
   跑 `--no-3d` 时永远 0 —— Agent 据此会说"画面 0 个目标"而画面里有人。改为真实检出数，
   3D 数另开 `objs3d`。
2. **`det_count` 恒为 0**：`std::move(dets_in_orig)` 之后才取 `.size()`。先取再 move。
3. **启动姿态两个真源**：`--start-pan/--start-tilt` 是直接写 socket 摆过去的，
   `GimbalSerial` 内部还停在 0/0 → `/status` 报 P0 T0 而实际 P5 T-20。
   新增 `seed_state()` 摆完回灌。
4. **`g_service_in_turn` 跨轮脏值**：它原来在快速通道 `return` 之后赋值，
   而云台分支会 `return false` 交回 LLM → 那一轮保留**上一轮**的值（上句是"把灯设成心跳"），
   于是"用云台追人"先去调 `control_led` 被 guard 拒，汇报变成 LED 的内容。
   **回归第 21 条因此假通过**（碰巧命中"追"字）。修法：本轮状态无条件在函数入口重算。

### ④ 真机验收（判据全部来自设备回读，不采信 Agent 自述）

| 用例 | 结果 |
| :--- | :--- |
| 「舵机云台接入了吗」 | ✅ 含"接入了"、不含"还没接入"，快速通道 0.05 s |
| 「云台现在什么状态」 | ✅ pan/tilt 与 9101 回读一致 |
| 「用云台追人/追车」 | ✅ 设备回读 `target_class` 一致；**不走 LLM**（确定性祈使句） |
| 「云台回中」/「云台停住」 | ✅ 回启动姿态 / `mode=hold` |
| 目标类别切换 | ✅ `SET CLASS car` → 回读 `car`，车流视频 `has_target` 10/10 |
| `regress.py` | ✅ **23/23**（新增 3 条，含禁止词「还没接入」） |
| `test_target_select` | ✅ **43/43** |

### ⑤ 服务化（三处「同一件事存两处」一起收）

- `gimbal-tracker.service` 原写着 `w4_edgevision_gimbal_preview.v2`，板上跑的是 `v6_home`。
  重写后：`Requires=gimbal-bridge`、`ExecStartPre` 等 9100、`Restart=on-failure`、
  `KillSignal=SIGKILL` + `SuccessExitStatus=SIGKILL`、参数走 `/etc/default/gimbal-tracker`。
- 两个 unit 从 `edgeagent/gimbal/` 移进 [`services/`](../services)（与其他服务同一权威副本），
  `7 → 9` 个 unit，`control_service` 别名 `6 → 7`。
- 实测 systemd 托管：`tracker active / NRestarts=0`、9100+9101+8080 均在听、
  `/status` 与 9101 的 pan/tilt 一致。

### ⑥ 追手机（cell phone）—— 实测能追，但对姿态敏感

三次测量、同一台手机、同一模型：

| 手机状态 | 检出率 | 最高置信度 | 框 | 锁定率 |
| :--- | ---: | ---: | ---: | ---: |
| 没入镜 | 0% | — | — | 0% |
| 举起但偏低/斜 | 3.5%（13/367） | 0.50 | 89×70 | 0% |
| **举正对镜头、屏朝外** | **98.5%（445/452）** | **0.87** | **249×435** | **91.3%** |

自然语言链路：「用云台追手机」→ 0.05s → 设备回读 `target_class=67 / LOCK`。
自检脚本 [`phone_check.py`](../edgeagent/gimbal/host/phone_check.py)
（同时采 9000 检出与 8080 角度，把"检出"和"云台动没动"放同一条时间线 ——
"它转了"可能只是丢目标回位，不等于"在追手机"）。

**负结论（有用）**：`--min-score` 0.40 → 0.25，检出率**无变化**。
低分不是被阈值卡掉的，**别去调 min_score 救小目标**。

### ⑦ YOLO 为什么会「很多东西识别不出来」（2026-12-09）

用户反馈「bottle 一直闪、追不了 bottle」。排查结论（详见
[`tech_notes/YOLO_DETECTION_LIMITS.md`](tech_notes/YOLO_DETECTION_LIMITS.md) 与
[`BENCHMARKS.md` 2.16](BENCHMARKS.md)）：

**不是分数低，是类别错。** 同一帧快照里，一个黑色保温杯被认成 **`chair 0.77`** ——
置信度一点都不低，但类别错了，而且这个框 601 帧里出现 601 次（持续存在）。
用户看到的"闪"= 云台在追一个被误判成椅子的杯子。

**降阈值无效（负结论，能省时间）**：

| min_score | 结果 |
| :--- | :--- |
| 0.40（生产） | person + chair |
| 0.15 | person + chair（一样） |
| **0.05** | chair 693 + dining table 48 + toilet 44 + person 1 —— **仍然没有 bottle** |

压到 0.05 只是让 0.05~0.08 的误检冒出来。**模型根本没把它当 bottle。**

**数据层原因**：COCO128 里 30% 的框 <32px（官方小目标阈值），
bottle 只有 **18 个框（1.9%）**、中位 **22px**；person 有 261 个（27.7%）、中位 64px。
**差 14 倍数据量、3 倍尺度。**

**怎么做**：靠近 / 选大目标（立刻见效）；提分辨率 640→960 或换 yolov8s（**都没实测**，
按面积估约 17→38ms）；补数据微调（周级，现不值得）。**降 min_score 已证伪。**

### ⑧ 右上角 BEV 雷达「没正确显示」（2026-12-09）

用户反馈 `http://<板子IP>:8080/` 右上角雷达图不对。五个 bug 叠在一起：

| # | 问题 | 后果 |
| :-- | :--- | :--- |
| 1 | `--no-3d` 把雷达数据源一起关了（`bev_objects.push_back` 和画 3D 框在同一个 if 里） | 雷达**永远是空圈**，面板画得很完整 → 最容易被当成"雷达坏了" |
| 2 | `mount_h`/`pitch` 沿用**车载**参数（1.60m/+8°） | 画面最底部目标就报 7.7m；半米远的杯子报 **8.4m** |
| 3 | pitch 符号写反（我自己改出来的） | +40° = 抬头看天 → 地面射线全飞出地平线 → 全空 |
| 4 | `BEVProjector` 里三处写死阈值（0.5m 下限、尺寸先验默认"一辆轿车"、雷达里又一个 0.5m） | 桌面目标全被拒 / 被当成 4.5 米长的车 |
| 5 | 单个角点反投影失败让**整个目标消失** | 目标贴近相机时顶部后侧角落到相机背后 → 雷达没点、3D 框画不出 |

**修法**：拆 `--no-3d` / `--no-radar` 两个开关；`--radar-height` 可配（桌面 0.45m）；
pitch 跟随 tilt（物理角 = 2×tilt）；补全小目标尺寸；单角失败记 NaN 继续；
雷达里那个 0.5m 与投影器的 min_fwd 对齐。

**实测**：生产配置下 `objs3d` 从 **0 → 1**，雷达显示 `#1:0.3m`（保温杯实际约 0.3m，
修复前报 8.4m）。开 3D 框时 fps 仍 30.0，回归 27/27。

**口径提醒**：雷达距离只对"目标在地面上"成立。杯子在桌上、手机举着时框底不是
地面接触点，距离仍会偏大 —— 演示用"人站着 / 车在路上"。

### ⑨ 云台意图路由：关键词表三次踩坑（2026-12-09）

一天之内同一类 bug 犯了三次，每次都是**按我写代码时想到的说法写，不是按用户说法写**：

| # | 用户说 | 表现 | 根因 |
| :-- | :--- | :--- | :--- |
| 1 | 「停止舵机」 | 答了句运行状态 | `wants_hold` 表里没有"停止" |
| 2 | 「别追了」 | 答了 LED 的状态 | `gimbal_topic` 只认名词，不认否定式动词 |
| 3 | 「追杯子」 | 调 `get_led_status`，汇报变灯 | `gimbal_topic` 补了 {追人,追车,追那个} 这种**带宾语的组合**，漏了**裸"追"** |

排查过程中还发现第 4 个没人报的 bug：

**类别提取的 if-else 链顺序错了。** `{"车","汽车","轿车"} → car` 排在具体车型前面，
而 `has_any` 是子串匹配，于是「追卡车/追公交车/追自行车/追摩托车」**全被"车"字吃掉**，
统统去追 car。这类 bug 不报错，只"追错东西"，用户几乎不可能怀疑到路由表上。
**通用规则：任何 if-else 关键词链，越具体的词越靠前。**

**修法**：不是再补几个词，而是抽出 `edgeagent/agent/gimbal_intent.hpp` 做单一实现，
配 `test_class_route.cpp`（50 条断言，0.1 秒跑完）。测试**直接 include 同一份头文件**，
不在测试里抄第二份公式 —— 本项目在 3D 框坐标上吃过"两份实现必然漂移"的亏。

**验证**：`test_class_route.cpp` 50/50，`regress.py` 29/29（新增"追杯子""追卡车"）。

**排查陷阱（值得记）**：第一次部署后测试全是"走 LLM"，差点以为自己改错。
实际是**用户上一轮会话的 agent 进程还挂着**（占 2 GB IOVA），新进程 `rkllm_init`
直接 `errno 14` → 走 LLM 兜底 → 看起来像路由没生效。
判据：`ps -C rkllm_embodied_agent_p0` 有残留 + `dmesg | grep "dma map"` 有 fail。
**测路由之前先确认"跑的是新二进制、且 NPU 是空的"。**

### ⑩ 云台意图路由：一天七次，其中两次是修 bug 时引入的（2026-12-09）

**这一节要留着，因为它是全项目最典型的"同一个病反复发作"。**

| # | 用户说 | 表现 | 根因 | 谁引入 |
| :--: | :--- | :--- | :--- | :--- |
| 1 | 停止舵机 | 答了运行状态 | `wants_hold` 没有"停止" | 初版 |
| 2 | 别追了 | 答了 LED 状态 | `gimbal_topic` 只认名词 | 初版 |
| 3 | 追杯子 | 调 `get_led_status` | 补了组合词，漏了裸"追" | 修 #2 时 |
| 4 | 追卡车 | 实际去追 car | "车"排在"卡车"前，子串匹配 | 初版 |
| 5 | 追认 | 反问"要转向谁" | 没有 trap 表 | 初版 |
| 6 | **云台开始抖了** | **真的切 track，云台转起来** | `wants_start` 的"开始"是单字误命中 | **修 #5 时** |
| 7 | **云台别回中** | **真的回中（用户说别做）** | 四个 wants 函数都没做否定前置 | 初版 |

**规律**：`#3` 和 `#6` 都是**修前一个 bug 时引入的新 bug**，而且都因为
"只验了正例、没验反例"——
加 `wants_start` 时测了「启动舵机」，没测「云台开始抖了」。

### 判据从"有没有某个字"改成"结构特征"

| 判据 | 旧（错） | 新（对） |
| :--- | :--- | :--- |
| 疑问 | 全句扫 {什么,几个,吗,呢}，一票否决 | **只看句尾**语气词；停止类动作不受疑问阻断 |
| 否定 | 无 | 关键词**前面** 12 字节内有否定词 + 动作词 |
| trap | 整句否决 | **局部剔除**那一段，再看剩下还有没有"追" |
| 类别 | if-else 顺序 | **最长匹配** + 别名陷阱表（热狗/熊猫/火车/人民币） |
| start | 命中"开始"就算 | 必须与追踪动作词**共现** |
| 停止 | 要有"停住/停止" | 裸"停"直接认（收敛动作永远安全） |
| 元问题 | 云台分支没有门 | 与 service 分支共用一个 meta 门 |

### 测试：从"断言应该含什么"扩到"断言不许发生什么"

新增 [`edgeagent/gimbal/host/test_intent_negative.cpp`](../edgeagent/gimbal/host/test_intent_negative.cpp)
**83 条反例断言**。这是审计指出的根因：

> 原来的测试只断言"应该含某个词"。但这一类 bug 的危害是**执行了不该执行的动作**，
> 在"应该含某个词"的断言下**结构上测不出来** —— 因为它们确实命中了某个词，
> 只是命中的是错的那个。

`regress.py` 同步加 4 条禁止词用例（29 → 33）。

### 现状

| 项 | 结果 |
| :--- | :--- |
| `test_class_route.cpp` | **104 / 104** |
| `test_intent_negative.cpp` | **83 / 83** |
| `regress.py` | **33 / 33** |
| 板端端到端 14 条 P0 | 全部行为正确 |

### 还没解决的（诚实说）

1. **词表仍是人工维护，还会漏。** 这一节就是证据：一天七次。
   结构判据能消掉"同一类"的错，但消不掉"没想到的说法"。
2. **`is_question` 只看句尾是妥协。** 「云台什么时候开始追踪的」以"的"结尾，
   不算疑问句 → 可能被当指令。要根治得靠分句 + 词性，不是子串。
3. **没有做槽位化重构。** 设计文档（7 人天）已出，未实施。
   真要收敛，得把"意图 + 槽位 + 置信度"做成结构体，而不是 7 个返回 bool 的函数。
4. **LLM 仍会幻觉调错工具。** 这一轮只修了路由，没动 LLM 的工具权限。


### ⑫ Qwen3.5-2B 的视觉能力：能用，但不进追踪（2026-12-10）

板上**真的有**视觉编码器：`/root/models/vlm/qwen3.5-2b_vision_rk3588.rknn`
（668 MB，输入 `[1,448,448,3]` NHWC，输出 `[196,2048]`）。
2026-11-22 做过 IOMMU 实验，LLM 2.98GB + vision 668MB = 3.43 GiB < 4 GiB，**能共存**。

**但没接进追踪闭环**，原因是时间尺度不匹配：

| | 响应时间 | 输出 |
| :--- | ---: | :--- |
| YOLO（现状） | **17 ms**（30 fps） | 精确框坐标 |
| VLM | **1500~2000 ms** | 文字描述 |

差 2~3 个数量级，而且 VLM 输出不是坐标，没法驱动云台闭环。

**改成分层**：YOLO 负责实时追踪，VLM 只在用户显式问"画面里是什么"时触发。

**先做的小事**（已完成）：`get_vision_objects` 工具，直接读 9000 端口的检测帧，
返回目标列表。成本几毫秒、零 IOVA，覆盖 VLM 80% 的实用价值。

实测：问「画面里有什么」→「画面里有 1 个目标：人 (person)」。

**没做的**：VLM 实际推理（约 1 天）。链路是
`448x448 → encoder → [196,2048] int8 → 反量化成 float → RKLLMMultiModalInput`。
反量化参数要从 `rknn_tensor_attr` 的 `zp/scale` 读，不能省。

### ⑬ 仍未做（别宣称）






- **开放词汇**（"追外卖员""追穿红衣服的"）—— 需 YOLO-World/GroundingDroid 类模型 + 文本分支，
  周级工作量且抢 NPU。Agent 会**明确拒掉**并给出最接近的类别。
- **完整 MOT（ByteTrack/GMC）** —— 本次是"锁定迟滞 + 角度补偿"的轻量方案。
  `track/` 里的 numpy 原型没接主线（依赖 scipy），够不够用要先测再定。
- **近场人像**仍被 `top_cut` 拒 —— 几何约束，见 `edgeagent/gimbal/README.md` 8.7.5。

## 2026-12-03 双路 USB 摄像头连续 YOLO 检测

- 同一进程内，两条线程分别从 `/dev/video81` 和 `/dev/video83` 取帧，各自完成 OpenCV 解码、预处理、RKNN 推理和后处理。入口为 [edgevision_dual_camera.cpp](../edgevision/gateway/edgevision_dual_camera.cpp)。
- 板端使用 `--dual-yolo` 完成短测。两路各读到并推理 139 帧，分别达到 **27.72 和 27.74 检测 FPS**。完整条件与计时范围见 [BENCHMARKS §2.14](BENCHMARKS.md#214-双路-usb-摄像头连续-yolo-检测2026-12-03)。
- 两路各保存首帧检测图，已人工核对绿框落在各自画面的人物上。
- [电脑网页预览](../edgevision/gateway/edgevision_dual_preview.py)在 RK3588 本机提供两路持续更新的 JPEG。两条检测线程限频发布最新图，网页展示两路实时状态。板端地址为 `127.0.0.1:8091`，电脑通过 SSH 转发访问。实机短测中，20 FPS 预览模式下电脑每路实收约 19.5 张新图/秒，板端同期两路各约 30 检测 FPS。`--rotate-81` 可校正相机 A 的倒置画面。
- 下一步做长时间运行和单路拔插后的恢复验证。

## 2026-11-20/21 收尾：安全止血 + 主链路复原（板端实测）

> 起因：交接时发现三项「文档写着已完成、实际没落地」的状态，板子在手一次性收掉。

### ① 口令与仓库（P0，安全问题）

| 项 | 之前 | 现在 | 验证方式 |
| :--- | :--- | :--- | :--- |
| 板子 root 口令 | **2023-08-08 起从未改过**，而公开仓库历史里就是这一份 | 已更换 | `/etc/shadow` 第 3 字段 `19577 → 20777`；新口令用 paramiko 独立登录成功，旧口令失效 |
| 脱敏提交 | **ahead 8，一个都没推**，`origin/main` 上 4 个文件的 IP 与口令仍是明文 | 已推送 `960fb5f..dbe6b50` | 回读 `origin/main` 那 4 个文件，按 `scripts/check_secrets.sh` 的 8 条规则复扫，命中数均为 **0** |

> ⚠️ **历史未重写**（26 个提交仍含明文），安全性依赖「口令已换」而非「历史已清」。
> 私网 IP 公网不可路由，旧口令失效即无利用价值。若仓库要长期挂出去，再考虑 `git filter-branch`。

### ② 9000 网关复原（主链路此前是停的）

交接时实测：`edgevision` **inactive**，8080/8088/8090/9000 **全部无监听**，只有 `voice-gateway` + `tts-daemon` 在跑。

- **补编 11-11 的断帧加固**：板上源码还停在 **10-24**（`grep -c cam_read` = 0），仓库版是 11-19 加固版（4 处）。两者 diff 确认**只有加固、无其他改动**后才覆盖。
- ⚠️ **过程中抓到真缺陷（最重要的一件）**：按仓库 `build_w4_gateway.sh` 的 `g++` 命令编译，**编译零告警、启动成功、帧号一路涨**，但日志里有 `[!] x86 Stub Mode (no NPU)`、NPU 耗时 **0 ms**、恒「检出 0 目标」—— **编出来的是 x86 桩，NPU 从未被调用**。
  根因：`rknn_engine_dfl_free.cpp` 的真 RKNN 调用全在 `#ifdef ENABLE_RKNN` 内，而 build 脚本漏抄了 CMakeLists 里的 `-DENABLE_RKNN`（顺带还漏链引擎源文件）。
  已修脚本并加**编译后自动断言**（`strings | grep "x86 Stub Mode"` 命中就 `exit 1`）。详见 **TROUBLESHOOTING 第 58 条**。

**修复后实测**（`systemctl start edgevision`，2026-11-21 00:01）：

| 判据 | 桩版（错） | 现在（对） |
| :--- | :--- | :--- |
| `strings \| grep -c "x86 Stub Mode"` | 1 | **0** |
| `nm -C \| grep -c cam_read` | 0 | **1** |
| 单帧 NPU | 0 ~ 0.000292 ms | **16.7 ~ 22.6 ms** |
| 检出目标 | 恒 0 | **1**（真实画面） |
| 服务 | — | `active`、`NRestarts=0`、9000 LISTEN |

### ③ `edgevision.service` 板端对齐（OPEN_ISSUES #15 关闭）

回读板端发现**板子比仓库还旧**：`ExecStart=.../dev/video81` 写死 + `Restart=always` + 一个 `cam2.conf` drop-in 覆盖摄像头 —— 正是「同一件事存两处」的形态。

**决策：以仓库新版为准装机**（不是以板端为准）：`/etc/default/edgevision` 的 `$GATEWAY_CAM` 单一真源、`Restart=on-failure` + `StartLimit` 防止坏摄像头刷爆 journal，并把 `StartLimit*` 从 `[Service]` 挪到 `[Unit]`（systemd 247 的正确归属段）。

实测：`active`、`NRestarts=0`、日志 `正在打开摄像头: /dev/video83`（证明 `$GATEWAY_CAM` 展开正确）、**journal 零 warning**。旧 unit 备份在 `/root/edgevision.service.bak_20261120`。

### ④ 顺带的副作用（已知，非 bug）

`edgevision` 与 `voice-gateway` 有 `Conflicts=`（IOMMU 4 GiB 硬约束，见下方章节），所以**这次 start 网关把 `voice-gateway` 停掉了**。要用语音先 `systemctl start voice-gateway`（会自动停网关）。

## ⚠️ 关键运行约束:NPU IOMMU 只有 4 GiB(和物理内存是两回事)

RK3588 的 NPU 走 IOMMU,`rknpu` 给每次 `rknn_create_mem` 在 **32 位 IOVA 空间(4 GiB = 4096 MiB)** 里要一段连续地址。这个上限**与 MemTotal 7.5 GB 无关**,是硬约束。

**实测容量(2026-10-26,`_tools/quantify_iommu_by_config.sh`)**:

| 配置 | 最多能起几个 rkllm(Qwen3.5-2B,W8A8 2.98GB) |
|---|---|
| 完全干净 | **2 个**,第 3 个失败 |
| 只开 gateway(systemd `edgevision.service`) | **1 个**,第 2 个失败 |
| gateway + dashboard(8090) | **1 个**,第 2 个失败 |

一个 rkllm 实例常驻 RSS ≈ 2.17 GB、约占 **~1.95 GB IOVA**;2 × 1.95 ≈ 3.9 GiB 已逼近上限。

**超限报错长这样(完整四行)**——注意 `size` 只有 196 MB,远小于可用内存:
```
W rkllm: Warning: Your rknpu driver version is too low, please upgrade to 0.9.7   ← 软警告,与失败无因果
E RKNN: failed to allocate handle, ret: -1, errno: 14, errstr: Bad address
E RKNN: failed to malloc npu memory, size: 205799424, flags: 0x2
E rkllm: rkllm_init failed
```

**判据(一眼定性,别去升驱动)**:`dmesg | grep 'dma map'` 看 `used: N MiB`,`used + 请求 size > 4096` 即地址空间耗尽。errno 分诊:**14 = EFAULT 地址映射失败**、12 = 真 OOM、23/24 = fd 耗尽。

**正确跑法**——用包装脚本(自动让出 NPU,退出后自动恢复网关):
```bash
bash /root/run_agent.sh                    # 交互式
bash /root/run_agent.sh "查一下开发板温度"   # 单条指令
bash /root/run_agent.sh --no-restore       # 用完不自动恢复网关
```
脚本做的事:① 清残留 rkllm 实例 ② `systemctl stop edgevision.service` ③ 停 dashboard ④ 启动 Agent ⑤ 退出时 `trap` 自动 `systemctl start edgevision.service` 恢复现场。

**出问题时体检**:`bash /root/npu_doctor.sh`(六节:基础状态 / 谁在占 NPU / 残留 rkllm 实例 / systemd 自启 / 历史失败记录 / 结论与处理顺序)。

**最后手段**:`reboot`(冷重启后 IOMMU 地址空间彻底复位;`kill -9` 实测也能正常释放,不必重启)。

## 现在能干什么
- SSH 板子:`ssh root@<board-ip>`(**已配免密**;别名 `ssh rk3588`;有线。IP 与密码见本地私密记录,不入库)
- **工业级全链路服务**:`systemctl start edgevision` 手动启动后,`systemctl status edgevision` 查看
  (**5 秒崩溃自愈、3 核 NPU、真实摄像头、TCP 9000 推流**)
  - ⚠️ **2026-11-21 起:所有项目服务均为 `disabled`,不再开机自启**(用户要求)。
    这里列的是"手动启动后能干什么",不是"板子一上电就在跑"。
  - 手动启动:`systemctl start edgevision`(网关) / `voice-gateway` / `tts-daemon` / `led-heartbeat`
  - 恢复开机自启:`systemctl enable edgevision voice-gateway tts-daemon led-heartbeat`
  - **互斥提醒**:`edgevision` 与 `voice-gateway` 有 `Conflicts=`(IOMMU 4 GiB),起一个会停另一个
- **网页实时预览(带真实检测框)**:浏览器开 **`http://<board-ip>:8080`**
  - 启动:`cd /root/lab && ./w4_edgevision_preview_real /dev/video81 0.25`
  - 注意它和 9000 网关**抢同一个 `/dev/video81`**,同时跑必须错开
- **车载道路实景 3D 看板(2026-10-26 新增,8090 端口)**:浏览器开 **`http://<board-ip>:8090`**
  - 启动:`cd /root/edgevision && ./deploy/cpp/build_release/edgevision_dashboard --port 8090`
  - **读 mp4 循环(默认 `data/videos/highway_traffic.mp4`,267 帧/圈自动重头),不抢摄像头,可与 8080/9000 同时跑**
  - 每帧画 7~8 辆(box 4~11 个)真实车辆**彩色 3D 立方体线框** + 右上角**自车 BEV 雷达**(同心环 10~50m / FOV 锥 / 自车三角 / 目标方块带测距标签) + 顶部 HUD
  - 实测 **24~27 fps**(720p MJPEG q80,144KB/帧,带宽 ≈3.7MB/s),端到端验收 6/6 全绿
  - 端点:`/`(网页) `/api/stats`(JSON 结构化指标 + dets) `/snapshot`(单帧 JPEG) `/stream`(MJPEG)
- **新模型(DFL-Free)测速**:`cd /root/lab && ./bench_dflfree /root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn 200`
- **mAP 评估**:`python models/convert/eval_map.py --model data/models/yolov8n_dflfree.onnx`(PC)/ `--preds int8_preds.txt`(读板端结果)
- 跑 NPU:`cd /root/edgevision && ./deploy/cpp/build_native/edgevision_pro_rknn`
- 板端测速(板上 `/root/lab/`):`./bench_npu <model> 200` / `./bench_multicore <model> 100`
- 硬件状态:
  - 双目 UVC 摄像头:Cam 1 `/dev/video81`(已远焦对焦锐利) + Cam 2 `/dev/video83`
  - 双麦克风:ALSA `hw:5,0` 与 `hw:6,0`(16kHz S16_LE 立体声实测秒录)
  - 自检:`bash /root/check_board.sh`
  - TF 卡已挂 `/mnt/tf`(开机自动挂载)

- **ESP32-S3 SG90 云台执行器(2026-11-03 首次跑通)**:
  - 工程:`rk3588-edge-ai/edgeagent/firmware/`(ESP-IDF v6.0.1,非 Arduino),板上固件 `esp32_gimbal.bin` 211,568 B
  - **实测**:`P 45 0` → 回读 `pw_avg=2000us per_avg=20000us`(理论 2000us,逐位对得上);
    连续 ±35° 摆动 18 秒 24 条命令全部 `OK`;舵机上电即自锁
  - **接线**(已验证可用):
    ```
    舵机 红 → USB转TTL 5V      （★不能接板子 5Vin，那是输入脚）
    舵机 黑 → ESP32 GND + TTL GND（三者共地）
    舵机 橙 → ESP32 GPIO14
    ESP32 `USB` 口 → 电脑（板子自己供电 + 通信）
    ```
  - **一键构建**:`pwsh -File edgeagent/gimbal\build.ps1 -Flash`
    (自动同步到 ASCII 路径规避 cmake 中文路径崩溃 → 构建 → 回拷产物 → 按 VID/PID 找端口烧写;
    `-Doctor` 只体检环境)
  - **工具**:`host/esp32_find.py`(按 VID/PID 自动找 COM 口)、`sweep.py`、`scan_pins.py`、
    `gimbal_control.py`(纯函数)、`gimbal_tracker.py`(两种控制律)、`verify_closed_loop.py`(闭环验收)、
    `test_loopback.py`(**35 项**)、`fake_gateway.py` + `e2e_check.py`
  - **固件诊断命令**(排查用):`D`(三角波演示) `R`(回环自测读脉宽) `V`(引脚负载探测)
    `N`/`A`(300ms 方波翻转) `W`(同一信号驱动多个相邻脚)

- **视觉追踪链路端到端跑通(2026-11-03)**:
  - 链路:板子 9000 网关 → PC 控制律 → COM6 → ESP32 → 舵机
  - **实测 20 秒**:收 609 帧 / 下发 323 条控制 / **串口零错误** / 控制 16.0 Hz;
    pan 跨度 **17.0°**(91 个不同取值)、tilt 跨度 26.6°、**未顶死限位**、**方向正确**
  - ⚠️ **不是真闭环**:摄像头**固定不动**(装不到云台上),所以是「开环指哪打哪」,
    **没有**"云台转动→误差减小"的反馈通路。已加 `--mode relative|absolute` 两种控制律应对两种安装方式
  - **两个真缺陷**:① 摄像头固定时用增量式 → `dx` 恒定、pan 累加到 90° 顶死(前提不成立,非代码错);
    ② 死区把 `camera_pan` 短路(测试抓到,修后转绿)
  - 详见 `docs/BENCHMARKS.md` **2.13**、`docs/TROUBLESHOOTING.md` **第 51 条**
  - ⚠️ **仍未做**:接 RK3588 独立跑(需 CH343 驱动,板子内核**只编了 CH341**,
    CH343 open 报 `failed to submit interrupt urb: -22`);双舵机;摄像头装云台

## 进度总览

### 学习线第一阶段(第 1~4 周):【全部大满贯通关！】
- **第 1 周(系统文件IO与进程治理)**:通关 (sysfs/ioctl/fork/exec/waitpid/Mini-ps/7温区日志)
- **第 2 周(多线程与硬件并发)**:通关 (pthread/mutex/条件变量/3核物理硬绑定抢单队列)
- **第 3 周(网络与边缘推流网关)**:通关 (Socket/二进制内存直推/解决粘包/非阻塞IO/D20全链路闭环)
- **第 4 周(生产服务化与高并发)**:通关
  - D22 守护进程:掌握 `daemon(0,0)` 摆脱控制终端与会话迁移
  - D25 自愈服务:掌握 `/etc/systemd/system/edgevision.service`，实现插电自启与 5 秒崩溃自愈
    （**"插电自启"是当时做过的能力，2026-11-21 起已按用户要求 `disable`，改用 `systemctl start` 手动启动**）
  - D23 信号机制:掌握 `sigaction` 捕获 `SIGINT/SIGTERM` 优雅释放硬件显存，屏蔽 `SIGPIPE` 拔网线不死
  - D24 高并发网络:掌握 `epoll` ET(边缘触发)单线程反应堆，搞透红黑树、就绪链表与非阻塞 EAGAIN

### 阶段一交付物:【EdgeVision 工业级全链路边缘网关 V1.0】
- 源码:`/root/lab/w4_edgevision_gateway.cpp`(本地 `w4_edgevision_gateway.cpp`)
- 上位机:`D:\a研究生\项目\rk3588项目\rk3588-edge-ai\lab\pc_client_viewer.py`（**在 lab 子目录里,不在项目根**）
- 实测指标:
  - 视觉输入:真实 USB 摄像头 `/dev/video81`(720P -> 640x640 预处理)
  - 核心算力:RK3588 3个物理 NPU 核心真硬绑定并发推理(`yolov8n_rk3588_i8.rknn`)
  - 延迟与吞吐:单帧推理稳态 **35.8 ~ 36.4 ms**，上位机连续推流 **800+ 帧稳居 24.2 FPS**

### ✅ 学习线第五阶段 M1(IPC)已完成实测(2026-10-29)
- **补的是第一阶段漏掉的整块**:第 1~4 周做了 文件IO/进程/线程/Socket/epoll,
  **唯独没做进程间通信**。面试出现频率与 epoll 同级。
- **交付**:`examples/ipc/{ipc_bench.cpp, spin_cost.cpp, README.md, results_20261029.txt, spin_cost_results.txt}`
  (板端 `/root/lab/ipc/`),8 种机制 × 3 种载荷 × 延迟/吞吐/CPU 三维实测。
- **核心数字**(248B 定长帧 RTT,`taskset -c 6,7`,后台服务已停):
  `shm_spin 0.583us` < `unix_stream 5.83us` < `pipe/fifo 7.0us` < `shm_sem 8.17us` < `tcp 13.1us`
  —— **`shm_spin` 比 `shm_sem` 快 14×,两者数据结构完全相同,差值纯是系统调用成本**(最干净的对照实验)。
- **决定性对照**:吞吐 921600B(720p 灰度整帧)时**所有机制塌到同一水平**(7~8K 条/s ≈ 6.5GB/s),
  瓶颈变成内存带宽 → **换 IPC 机制省不了大帧的带宽,只能减少拷贝次数**。
- **等待策略实测**(`spin_cost.cpp`):缓冲填满时 `spin` 让生产者 **CPU 100%**(1680ms CPU / 1680ms 墙钟),
  而 `sem` 只要 **0.27ms**、`adaptive` **0.44ms**;但缓冲足够大时**四者毫无差别**(0.03~0.04ms)
  → 工程最优是先加深队列,其次才是选 adaptive(真实 futex 自适应自旋的动机,自己量出来了)。
- **踩坑 3 条**(详见 `examples/ipc/README.md` 第 3.2 节与下文):
  ① 首版 SPSC 用「单槽 + 二值 flag」在单向灌模式下丢消息 → 板上留下两个 99.6% CPU 的孤儿进程,
  把 load 顶到 3.56 导致 SSH 断连;修法 = 环形缓冲 + `PR_SET_PDEATHSIG` + 自旋超时。
  ② SysV 信号量带 `SEM_UNDO` 时,每进程补偿表上限 32767 条(`SEMVMX`),
  单向 20 万条必然溢出 → `semop` 返回 ERANGE 静默失败。
  ③ **对照组设计错误**:首版 `spin` 生产者看 `tail`(消费者一读就推进)、
  `sem` 却等处理完才 post,语义不一致 → 出现「自旋比 sem 慢 2.9 倍」的自相矛盾数据。
  修法 = 三计数器 `head`/`tclaim`/`tdone`。**数据自相矛盾就说明设计错了,别急着归因**。
- **局限**:板上 `loadavg` 长期 ~1.0 降不下来(`tx_5v_power_present` D 状态内核线程),
  绝对数值偏保守,但同轮内相对比较有效。

### ✅ 学习线第五阶段 M2(语音:ASR + TTS + 编排网关)已上板实测(2026-10-29)
- **ASR(识别)**:sherpa-onnx **v1.12.12 static**(shared 包需 `GLIBCXX_3.4.29`,板上只有 3.4.28 → 必须 static)
  + **Paraformer-zh-small int8(78 MB)**,2 线程。7 条官方 test_wavs 实测 **RTF 0.023~0.025(比实时快约 40×)**,
  含四川/天津/河南话与中英混说,识别文本全部可读。
- **VAD 断句**:`sherpa-onnx-vad-alsa-offline-asr` + `silero_vad.onnx`(threshold 0.5 / min_silence 0.5s / min_speech 0.25s),
  2 分钟真实环境音切出 **26 段**。
- **TTS(合成)**:`vits-zh-fanchen-C`(116 MB),线程消融 1/2/**4**/6 → **4 线程最优 RTF 0.564**
  (A76 只有 4 个大核,6 线程反而退到 0.679)。**闭环验证**:TTS 生成的 wav 再喂 ASR 能识别回原文,只差两个同音字。
- **常驻 TTS 服务**:`edgeagent/voice/tts_daemon.cpp`(AF_UNIX,协议 `[u32 len][utf8]` → `[i32 sr][i32 n][i16 PCM]`),
  把每次 `fork/exec` 的 **3.70 s 固定加载开销**摊掉 —— 同一句 15 字 **5.5 s → 1.8 s**。
- **编排网关**:`edgeagent/voice/voice_gateway.cpp`,麦克风`hw:0,0` → VAD+ASR 子进程 → Agent 子进程 → 分句 TTS → 重采样 48k → `aplay hw:2,0`,
  用 `pipe+dup2` 重定向、`SIGSTOP/SIGCONT` 做半双工(播报时冻 ASR 防自激)、`SIGINT/SIGTERM` 有序回收子进程。
  启停脚本 `edgeagent/voice/voice_start.sh`。
- **踩坑(板载 ES8388 三个硬约束)**:①**不支持 16 kHz**(必失败,44100/48000 才行)②**只收双声道**(单声道报
  `Channels count non available`)③**`plughw` 插件失效** → 只能手动重采样+复制声道。
  隐藏陷阱:**`PCM Volume` 150(−21 dB)实测完全听不到**,192(0 dB)才正常 → 极易误判成「链路不通」。
- **10-30 晚新增**:①**软唤醒门控已上线**——放弃 KWS(它与 ASR 抢麦克风,切换一次要重载 ASR 模型 4 s,
  喊完唤醒词还得干等),改常驻 ASR 文本匹配:关键词「小瑞」+ 5 个同音字容错(瑞/锐/晓瑞/睿/蕊),唤醒后 10 秒激活态。
  ②**Agent 首轮 prefill 预热**:`rkllm_clear_kv_cache(handle, 1, ...)` 保留 system prompt 的 KV,
  首轮 **28 s → 1 s**(代价:启动慢 24 s,挪到用户无感阶段)。③重采样已在 C++ 内实现
  (`wav_convert_to_spk`,16 kHz 单声道 → 48 kHz 双声道),不再依赖 PC 侧。④实测三段播报首段合成 **5 s → 1 s**。
  ⑤**Agent 可操作系统服务**:新增 `control_service` 工具,语音即可启停 看板(:8090)/推流(:9000)/巡检守护/语音自身;
  8090 看板已 systemd 化(`edgevision-dashboard.service`)。自我关闭用「延迟 3 秒 + `setsid()` 脱离会话」,
  保证先把话播完再退出。实测**开看板会让 decode 从 7 掉到 3 tok/s**(YOLOv8 抢 NPU)。
  ⑥**根治 IOVA 泄漏**:给 agent 装 SIGTERM handler(`sa_flags=0`,不设 `SA_RESTART`),
  主循环自然退出后执行 `rkllm_destroy()`;此前每次 kill 都要重启板子,现已验证「启→停→启」连续两轮正常。
  ⑦**perf 打点**:callback 里分离输出 prefill / generate 吞吐,实测 **prefill 90~130 tok/s、decode 10 tok/s**。
- **10-31 新增**:①**意图路由（快速通道）上线**——6 类高频问题绕开 LLM，
  直接读 sysfs / systemctl 回答:温度、LED 状态、LED 控制、服务启停、告警查询、时间。
  实测 **11 s → < 0.1 s**（服务启停 3 s，因为要等 `systemctl` 确认状态）。
  设计原则是**只匹配明确无歧义的说法**，"设备怎么样"这类一律交回 LLM——宁可慢，不可答错。
  ②**端到端自测跑通（全程无人）**：板子用扬声器说「小瑞温度多少」→ 自己麦克风听到 →
  唤醒 + 剥离唤醒词 → 快速通道 → 回「板子温度 47.153 度，正常」。
  ③**全链路服务化**：`voice-gateway.service` + 新建 `tts-daemon.service`，均 enabled、开机自启，
  不再依赖 SSH 会话。耳机开关与音量写进 `ExecStartPre`（否则重启后耳机无声）。
  - ⚠️ **「开机自启」这句在 2026-11-21 已过期**：用户要求板子不要开机自启，
    4 个服务的 `enable` 软链接已全部删除（实测 00:18:36 重启后 0 个被自动拉起）。
    **历史事实不改**（当时确实是 enabled），但**当前状态**是全部 `disabled`、需手动 `systemctl start`。
  ④**三把测试工具**：`bench_voice.sh`（语音命中率，实测 10/10）、`bench_params.sh`（参数扫描）、
  `test_e2e.sh`（端到端自测）。
  ⑤**参数扫描结论（负面但有用）**：`-O2 / -O3` × `ctx 8192 / 4096` 四组，decode **恒 7 tok/s**——
  瓶颈在 NPU 推理与内存带宽，CPU 侧编译优化无效，以后不必再试。
  ⑥**仍未解决**：ASR 在**实时链路**里识别不稳（VAD 把长句切碎成「小瑞关注」），
  而同一段音频**离线识别 100% 正确**。需调 `min_silence`（0.5 → 0.3 s）或加 `speech_pad`。
- **仍未做(别宣称语音助手成品)**:①`voice-gateway.service` 已写且 `verify` 零告警、已 enable,
  但未切换到托管(会和手动实例抢麦克风);②无外放场景的半双工验证(当前用耳机,声音不外泄所以没暴露自激);
  ③无打断(barge-in),播报期间完全不听;④上下文无主动管理,顶到 16K 上限的行为未测。
  详见 `docs/tech_notes/VOICE_ASR_PLAN.md` **第 6 节** 与 `TROUBLESHOOTING.md` **第 29~36 条**(含全部真机输出与口径)。

### ✅ 11-12 新增：8080 预览纳入 Agent 统一管控（第 5 个服务）

**问题**：8080 实时预览此前是**手动进程**（`./w4_edgevision_preview_real /dev/video83 0.25`），
Agent 完全管不到 —— 用户说"打开预览"只能得到一句"请自己敲命令"，且手动进程 `pkill` 停不掉
（SIGTERM 卡在 `pthread_join` 等 HTTP 线程，而 HTTP 线程阻塞在 `accept()`，双死锁）。

**交付三件**：
1. **`edgevision-preview.service`**（新）—— 参数走 `/etc/default/edgevision-preview`
   （`PREVIEW_CAM` / `PREVIEW_CONF`），换设备不用改 unit。
   `KillSignal=SIGKILL` + **`SuccessExitStatus=SIGKILL`** 双配置：
   前者保证一定能停（绕开死锁），后者让 `stop` 后状态是 `inactive` 而非 `failed`
   （否则 `Restart=on-failure` 会把正常停止当崩溃去重拉）。
2. **`control_service` 扩到 5 个服务**：新增 `preview`，返回 `url` +
   `endpoints{index,stream,snapshot}` 三段地址，prompt 强制要求念出完整 IP（禁止 localhost）。
3. **摄像头争用前置检查**（新逻辑）：preview 与 gateway 抢同一 V4L2 设备。
   启动前用 `fuser` 探真值（**不是 pgrep**——pgrep 猜不到"进程开的是哪个设备"），
   占着就返回 `error: camera_busy` 并说明要先停谁，**绝不静默 stop 另一个服务**
   （7×24 推流断掉用户看不见）。

**实测（2026-11-12，真机）**：
| 用例 | 结果 |
| :--- | :--- |
| "打开摄像头实时预览，然后告诉我网页地址" | ✅ 自主调 `control_service(preview,start)`，汇报 `http://<board-ip>:8080/`，HTTP 200 |
| "把摄像头预览关掉" | ✅ `success:true / inactive`，8080 归零，`/dev/video83` 释放 |
| 网关占着 cam2 时说"打开预览" | ✅ 返回 `camera_busy / held_by:服务 edgevision`，**网关保持 active 未被停** |
| unit 启停可靠性 | ✅ start/stop/restart 全正常；`kill -9` 后 5 秒自愈（PID 1917→1932） |
| 与 voice-gateway 共存 | ✅ 两者可同跑，但**单帧 35.7 → 40.9~51.8 ms（+15%~45%）**，NPU 真实争用 |

**口径提醒**：`preview` + `voice-gateway` 同跑时帧率下降是**实测现象、不是 bug**，
因为 Agent 常驻占 2 GB IOMMU、三核 NPU 共享。演示时若在意流畅度，先停语音网关。

### ✅ 11-12 续：8090 摄像头模式 + 舵机误判修复（第 6/7 个服务）

**背景**：用户要「5 项功能都能对话控制」。核查后发现两处缺口。

**① 新建 `edgevision-dashboard-cam.service`（8090 摄像头模式）**

原 8090 只跑 mp4（`ExecStart` 无 `--cam`），而程序本身**支持摄像头输入**。
新增独立 unit 走 `--video /dev/video83`（程序里 `EV_VIDEO` 同源逻辑）。
alias = `dashboard_cam`，与 mp4 模式的 `dashboard` 区分。

实测：**29.19 FPS / 34.26 ms 每帧**，`/api/stats` 里 `"video":"/dev/video83"` 证明确实在读摄像头，
比 mp4 模式（24.78 FPS / 40.35 ms）**还快**——因为省掉了 H.264 软解那 5.3 ms。

同端口 8090 与 mp4 模式互斥，unit 里写 `Conflicts=`；但 Agent 层**又拦了一道**
（`error: port_busy`），因为 `Conflicts=` 是静默 stop，用户会看到看板突然换了输入源。

**② 修「舵机」导致 Agent 自杀（严重）**

实测：说「启动舵机跟随」，模型调 `control_service(name="voice", action="start")`
→ 命中"控制权交接"分支 → `g_stop=1` 关掉自己 → 回"8 秒后语音助手自动启动"。
**一个舵机请求，把 Agent 弄死了。** 根因是服务表里没有舵机，模型只能从 5 个里挑最像的。

修法：快速通道直接把舵机答死（"还没接入，需要 ESP32 接 USB"），并加进
`g_service_in_turn` 守卫。同时 prompt 明令禁止为舵机调 `control_service`。
**关键词刻意不用裸"跟随"**——将来会有"车辆跟随"这类视觉功能，用"舵机跟随"才准确。

**③ 修「祈使句无动词」被判成 status**

实测：说「用摄像头跑车辆检测」，因无"打开/启动"字样被判 `status`，
回"摄像头看板没在运行"——用户说完指令，什么也没发生。
改法：动作判定改为 **stop → status（仅显式问句）→ 其余一律 start**。
服务类请求默认 start 更合理；真要查状态会说"在跑吗/开没开"。

**验收（8 个场景全过）**：
| 说法 | 结果 |
| :--- | :--- |
| 打开车辆检测看板 | ✅ 8090 mp4 模式，报地址 |
| 用摄像头跑车辆检测 | ✅ 8090 摄像头模式，`"video":"/dev/video83"` |
| 切到车辆视频检测（摄像头模式开着） | ✅ `port_busy`，拒绝且不停对方 |
| 关掉摄像头看板 | ✅ inactive，8090 归零 |
| 打开车辆视频检测（端口已空） | ✅ 8090 mp4 模式 |
| 打开摄像头预览 | ✅ 8080，报地址 |
| 用摄像头跑车辆检测（8080 开着） | ✅ `camera_busy`，preview 保持 active |
| 启动舵机跟随 | ✅ "舵机云台还没接入"，**Agent 未自杀、voice 未被误启** |

**服务总数**：`control_service` 现管理 **6 个 service / 7 个别名**
（dashboard、dashboard_cam、gateway、preview、patrol、voice；
其中 dashboard 与 dashboard_cam 共用 8090 端口）。

---

## 第二阶段进展(第 5~7 周):端侧推理深度剖析与模型优化 —— 核心已完成

### ✅ 1. 真实画框与后处理(所见即所得)—— 完成，且做成了网页实时预览
- `edgevision/gateway/edgevision_preview_real.cpp`:用新模型 + `dflfree::decode` 画**真实检测框**。
  原来 `w4_edgevision_preview.cpp` 里那两个 "Person 96%" / "Object 91%" 是**写死的假框**，且模型跑完 `want_float=0` 拿完就 release，检测结果从未被使用。
- 浏览器直接看:`http://<board-ip>:8080`（`/` 网页外壳、`/stream` MJPEG、`/snapshot` 单帧）
- 预处理改为 letterbox；HUD 实时显示 `NPU xx ms + Decode xx ms + FPS + obj 数`
- 离线验证工具:`edgevision/benchmark/preview_detect.cpp`

### ✅ 2. 改模型导出砍 DFL 头 —— 完成（原目标"36ms → 20ms 以内"，实际 20.58ms）
- 单帧全链路 **37.19 ms → 20.58 ms（-44.7%），48.6 FPS**（原 26.9 FPS）
- 纯推理 **37.19 → 15.95 ms（-57%）**；模型 **6.22 → 4.34 MB**
- 自研 C++ 无 DFL 解码器 **1.79 ms**，与 numpy 参考逐位一致（max|Δ| = 6.1e-05 px）
- 顺带把转换环境搬到**板子上直跑**（rknn-toolkit2 2.x 有 aarch64 wheel），不依赖 PC / WSL
- 详细数据:`docs/BENCHMARKS.md` 2.3 节

### ✅ 3. 量化精度验证 —— 补上了真 mAP（不再是"9 张 top-1"）
- COCO128（128 张带标注 / 929 个 GT / 71 类）:**FP32 mAP@0.5 = 0.6087 → INT8 = 0.6002，掉点 0.85 个百分点（-1.4%）**
- 对照实验:合成色块校准集会让 cls 分支塌缩成常数 0.5（-38.5%），换实拍增强样本恢复正常
- 工具:`models/convert/eval_map.py`（PC）+ `edgevision/benchmark/eval_dump.cpp`（板端导预测）
- 详细口径与局限:`docs/BENCHMARKS.md` 2.4 节

### ✅ 4. 把新模型接进 9000 网关（工业级闭环）—— 完成（2026-10-23）
- **真数据全面就位**：废除旧 84ch 模型与 `frame_id % 50` 伪造假框，全面接入 `RKNNEngineDflFree` 3核物理硬绑定 NPU 推理（稳态 20ms）。
- **几何还原**：预处理用标准 `letterbox` 等比缩放+灰边填充，逆变换将检测框还原回原始 1280×720 物理像素。
- **协议升级**：推流结构体升级为 248 字节定长帧（8 字节头 + 10×24 字节 BBox），上位机 Python 脚本同步对齐 COCO 80 类解析与坐标映射。
- **背压防积压**：结果队列施加容量丢旧控制，并在上位机重连瞬间清空陈旧历史帧，彻底消除断连重连瞬间 10800+ FPS 历史积压爆发与延迟雪崩。
- **实测指标**：板载 `edgevision.service` 后台平稳运行，PC 上位机稳定持续接收 **19.2 FPS** 真实检测流。

---

## 接下来要推进的重点任务

0. ✅ **摄像头 20fps 之谜已破（2026-10-24）** —— 见 `docs/tech_notes/CAMERA_FPS_ROOT_CAUSE.md`
   - **真因：代码从没设 `cap.set(CAP_PROP_FPS, 30)`**，V4L2 默认协商到 20fps
   - 改一行后两台摄像头实测 **33.33 ms/帧 = 30.0 fps，400 帧零抖动**（p95 33.50ms）
   - ⚠️ 这**推翻了 BENCHMARKS 2.5.8** 的「物理上限 20fps」结论（已在 2.5.9 标注修正）
   - 遗留：`cap.get(CAP_PROP_FPS)` 回读值会骗人（请求 25 回读 25，实测仍 20fps）
1. ✅ **图像编解码硬件加速（MPP 硬解）—— 完成（2026-10-24）**：
   - **硬解 p50 1.03ms（vs OpenCV 软解 7.76ms，7.6×）**，200/200 有效帧，9 图 PSNR 49.9~77.2dB（BENCHMARKS 2.6）
   - **关键坑**：系统预装 librockchip_mpp.so 与内核驱动版本倒挂 → put_packet 恒返回 -1012；
     用 MPP 源码编译静态库一行不改直接通（TROUBLESHOOTING 第 17 条）
   - **全链路真实闭环验证**：`edgevision_pro_rknn`（MPP硬解→CSC→letterbox→NPU→BEV投影）
     real_000.jpg 检出 `person 0.813 → dist 5.89m`，COCO 图 6 检出，分数与历史 0.8072/0.60 mAP 口径一致
   - 旧版 `zero_copy_pipeline.hpp`（假数据, fd 硬编码）已废弃铲除，`edgevision_pro_main.cpp` 全真链路重写；
   - **README 旗舰 3D BEV 实测演示图去伪存真完成(2026-10-26)**：彻底废弃旧 PC ONNX 仿真假图，用板端原生 C++ 生产程序 `edgevision_pro_rknn`（MPP 硬解 NV12 + 定点 CSC + RKNN DFL-Free INT8 + BEVProjector 几何反投影）重新在真机上跑通真实道路数据，吐出真实 3D 边界框、BEV 鸟瞰雷达与真实 HUD（NPU 19.3ms, MPP 3.3ms），覆盖更新 `docs/images/bev_demo_snapshot.png`。
   - 剩余优化项：① ~~CMAKE_BUILD_TYPE=Release~~ ✅ **已完成（2026-10-25）**，见下方专节；
     ② CSC 51~65ms 主因是 CPU 读 uncached DRM 内存（memcpy 仅 188MB/s）→ 正解 RGA 硬件转换
     （本板 RGA 2.1.0 不支持 full CSC，颜色偏差 ±13% 待量化）**← 现在这是 CPU 侧第一优先项**；
     ③ ~~MPP 硬编 JPEG（省 7.2ms）~~ ❌ **已实测否掉（负结论，见下方专节）**，不要再排期
2. **双目 3D 视觉专项** —— ✅ **双目子项目 `stereo3d` 已开工并真机跑通（2026-10-24）**：
   - **能干什么**：板上 `/root/stereo3d/build/stereo3d_demo`，双摄 1280×720 → 立体矫正 → SGBM 视差 → 深度 → Haar 人脸框内深度中位数 → 3D 坐标 (X,Y,Z)，网页 2×2 实时预览 **`http://<board-ip>:8081`**
   - **实测**：cap 16.3 / rect 5.4 / **sgbm 46.1(瓶颈)** / depth 0.6 / face 20.6 / enc 7.2 ms，全链路 **9.7~11 FPS**；合成真值自检 21 项全 PASS（1/2/3m 层深中值误差 3.94/21.99/6.14 mm）
   - **⚠️ 诚实状态**：未标定（理想平行假设 fx=1108/B=60mm），绝对距离不可信；标定工具链 `tools/calib/` 已交付并自测通过（双目 RMS 0.044px / 极线 y 差 0.029px）
   - **✅ SGBM 提速已完成（task-5）**：诊断确认 OpenCV 带 TBB 已并行（46ms 是真实成本）；6 组×200 帧消融推荐 **nd=32+block=5**（42.83→36.17ms，−15.6%，有效视差占比反升；nd 64→32 理论省一半实测只 15.6%——DP 聚合访存与 D 无关）。参数支持环境变量覆盖（STEREO_NUM_DISP/STEREO_BLOCK）。≤20ms 需降分辨率 480×270，暂不启用
   - **下一步（双目）**：真实场景标定（拍棋盘格 → stereo_calibrate.py）后换掉假设参数，绝对距离才可信
   - 测试协议：**先 `systemctl stop edgevision` 释放 `/dev/video81`，测完必须 `start` 恢复**
   - 文档:`stereo3d/docs/{BENCHMARKS,PIPELINE,LEARNING_NEXT}.md` + `stereo3d/docs/CALIB_FORMAT.md`
3. ✅ **第三阶段：Edge AI Agent 联动（首发通关）**：
   - 板端 C++ 控制面 RPC 服务 `edgeagent/agent/edgevision_agent_server.cpp`（端口 8088）上线，提供 7 温区监控、NPU 3核负载、LED 物理灯控制、9000 端口目标检测采样三大原子硬件工具；
   - PC 客户端 `edgeagent/tests/edge_agent_client.py` 成功打通，内置 ReAct 思考规划引擎（Thought -> Action -> Observation -> Final Answer），实操跑通多步自主巡检。
   - **端侧大模型 RKLLM 原生推理通关（2026-10-24）**：成功部署 `rkllm-runtime v1.3.1`，加载 **Qwen3.5-2B (W8A8, 2.8GB)**，实测调用 NPU 3核与 4个 A76 大核，跑通代数与逻辑推理，系统空闲内存稳定保持 **6.1 GB**！
   - ✅ **纯端侧原生具身智能体 (On-Device Embodied Agent) 闭环首发通关（2026-10-24）**：
     - 程序：`/root/rkllm_deploy/rkllm_embodied_agent`（源码 `edgeagent/agent/rkllm_embodied_agent.cpp`）；
     - 技术架构：无需任何 PC、云端 API 与外网，在 RK3588 单板 NPU 上完成 **大模型推理 -> 原生 Tool Calling 决策 -> 拦截调度 -> Linux sysfs 硬件交互 -> 物理数据回填 -> 终局人话汇报** 100% 本地闭环！
     - 具身能力 1 (物理硬件感知)：自然语言询问板子温度/状态，模型自主触发 `get_system_health`，实测读出 SOC: **34.23°C**、NPU: **35.15°C**、NPU负载: **65%**、可用内存: **4427MB**，并精准总结回答；
     - 具身能力 2 (物理执行器控制)：自然语言下达“把板载指示灯调成急闪报警模式”，模型自主提取参数 `mode="alarm"` 并写入 `/sys/class/leds/work/` 驱动节点，板载 LED 进入 100ms 爆闪；下达“恢复正常心跳”，模型自主调用 `mode="heartbeat"` 恢复呼吸闪烁！
     - 具身能力 3 (视觉检测联动)：原生预置 `get_vision_telemetry`，非阻塞直通本地 9000 端口 YOLOv8 目标检测流。
4. ~~**MPP 硬编 JPEG 加速**~~ ❌ **已实测否掉（2026-10-25，负结论）**：
   本板 MPP JPEG 硬编 **比 OpenCV 软编更慢 1.07~1.16×**，唯一优势是 CPU 占用降到 1/12
   （8.2% vs 99.7%）。延迟模型 `硬编 ≈ 0.35ms + 7.0e-6×像素`（软编无固定开销）——
   每像素算力打平，硬编白付 ioctl+中断往返。**从路线图划掉，CPU 侧优化改做 RGA CSC**。
   代码保留可用（PSNR 42~50dB，合格）；数据见 BENCHMARKS 2.9。

---

## 第三阶段可靠性强化(2026-10-24 晚):P0 修复 + 回归测试 + 巡检守护 + ASR 选型

### ✅ P0 工具层可靠性修复 —— 完成
- 新版 Agent:`/root/rkllm_deploy/rkllm_embodied_agent_p0`(源码 `edgeagent/agent/rkllm_embodied_agent.cpp`,板上副本 md5 ed9e2ec6ef7a7e5d13062513fce16c64,原文件保留未动)
- 修复四件事:
  1. `control_led` 白名单(heartbeat/alarm/on/off),非法值不碰 sysfs 直接报 `invalid_mode`;每步写检查+回读比对(`readback_mismatch`)
  2. **alarm 假成功根因**:板内核 5.10.110 没编 `CONFIG_LEDS_TRIGGER_TIMER`,写 trigger=timer 是 EINVAL,旧代码不查返回值 → 改用户态 100ms 爆闪(fork+execl,pid 记 `/tmp/edgevision_led_alarm.pid`)
  3. `get_vision_telemetry` 收满 248B 才算成功,离线/超时/半帧/畸形分得清,双采样比 frame_id 判新鲜(`fresh` 字段),检测框带坐标
  4. 工具轮数耗尽打未完成警告,不再装作跑完
- **连带坑**(TROUBLESHOOTING 第 20/21 条):fork 子进程继承 NPU 内存映射会钉死 NPU(`rkllm_init errno 14`),必须 fork 后立即 execl
- 冒烟证据:`docs/evidence/p0_smoke_evidence.md` + 板上 `/root/rkllm_deploy/p0_smoke/`

### ✅ 回归测试体系 —— 交付并全部通过
- **板上实测 12/12 通过(100%)**，2026-10-24 22:17，含故障注入用例（`--with-faults`：临时停 edgevision 验视觉离线，finally 自动恢复 active ✔）
- 单用例耗时 13.7~66.0s（LLM 端侧推理为主），全套 ~6.5 min；结果落 `_workbench/test_results/20261024_221738/{results.json,summary.md}`
- `edgeagent/tests/agent_regression_test.py`(876 行纯标准库)：12 用例 T01~T12，支持 `--only T03,T04` 只重跑、`--out-dir` 指定结果目录；契约解析锚中文标记
- `edgeagent/tests/bench_contention_sampler.py`：每秒采温区/NPU 三核/内存 → CSV（600 样本实测：zone0 中位 33.31°C，NPU 均值中位 14% / p90 63.5%，内存 4.41~6.65GB）
- `docs/tech_notes/AGENT_TEST_PLAN.md`：用例表 + 指标口径 + NPU 竞争实测流程 + 故障注入安全协议
- **回归过程中修掉 2 个真 bug + 1 个用例缺陷**（详见 TROUBLESHOOTING 第 22 条）：
  1. 爆闪子进程继承 stdout 管道 → 命令卡死 270s（修：exec 前 0/1/2 重定向 /dev/null；270s→21s）
  2. 模型参数值带换行 `\nalarm\n` → 打印成空值、白名单误判（修：提取后 trim）
  3. T05 用「飞行模式」测不出白名单（模型语义映射成合法值 on）→ 改「mode 原样传 flight」
- 另外补了 sys_prompt 条件决策准则（原来「有人就报警否则呼吸」会跳过视觉直接控灯）

### ✅ 快慢双系统巡检守护(快层) —— 交付并完成真实闪灯验收
- `edgeagent/patrol/edgevision_patrol_daemon.cpp`:独立 C++17,5s 周期采温度/NPU/视觉帧,状态机 NORMAL/PERSON_ALERT/THERMAL_ALERT 带迟滞,事件写 `/root/patrol/patrol_events.log` + `llm_pending.jsonl` 供慢层 LLM 消费
- 设计原则:**快层绝不加载 LLM**(NPU 竞争/时延/可靠性三理由)
- **LED alarm 假成功已修**(与 Agent 同一根因):原代码写 `trigger=timer`,本板内核没编 `CONFIG_LEDS_TRIGGER_TIMER` 必返 EINVAL 且不查返回值 → 改为用户态爆闪
- **阈值可命令行配置**:`--temp-enter/--temp-exit/--person-score` 等,默认仍是 75/70°C(不为演示写死)
- 单实例 flock 锁,防止两个守护同时抢灯
- **真实闪灯验收通过**(占空比判据):阈值压到 20°C 触发 THERMAL_ALERT,实测 LED 占空比 **49.7% vs heartbeat 基线 20.0%(+29.7pp)**,6s 内翻转 73 次;事件真实落盘
- 设计文档:`docs/tech_notes/PATROL_DAEMON_DESIGN.md`;验收证据:`docs/evidence/patrol_led_evidence.md`

### ✅ 多步演示闭环(两幕) —— 交付并全部 PASS
- `edgeagent/tests/agent_multistep_demo.py`(纯标准库):第一幕守护真实告警闪灯 + 第二幕 Agent 一条自然语言多步研判汇报
- 第一幕 PASS:占空比 49.7% vs 20.0%,事件日志与 `llm_pending.jsonl` 均真实落盘
- 第二幕 PASS:端到端 **106.5s**(三次独立测量 106.5 / 112.2 / 123.9s,差异来自每轮生成 token 数不同),工具链 **4~5 个不同工具**(`get_system_health → get_patrol_events → get_led_status → control_led`,部分轮次还调了 `get_vision_telemetry`),Observation **20~29 条**全合法 JSON,未触步数上限,输出 **1315~1350 字**中文研判
  - ⚠️ 口径说明:这里是三次演示的区间值,不是单次精确值;早期本行曾写死「4 个工具 / 20 条 / 1335 字」= 仅第一次演示那次的数据
- **演示虽判 PASS,但翻 trace 发现两个真缺陷并已修复**(详见下方「演示暴露的缺陷」)
- 文档:`docs/tech_notes/AGENT_MULTISTEP_DEMO.md`(含局限与面试讲法)

### ✅ 演示暴露的两个缺陷(2026-10-25 修复)
1. **把正在爆闪的报警灯读成「熄灭」→ 模型编造错误因果**(TROUBLESHOOTING 第 23 条)
   - 现象:守护正在爆闪(占空比 49.7%),`get_led_status` 却返回 `off/brightness 0`,Agent 据此汇报「LED 熄灭导致过热保护被抑制」
   - 根因:`get_led_current_mode()` 单点读 `trigger` 见 `none` 就读一次 `brightness`,撞上 100ms 爆闪灭相 → **周期性物理量用瞬时采样定性 = 混叠误判**
   - 修复:①优先判「爆闪进程是否存活」(`led_user_blink_alive()`,查 pid + `/proc/<pid>/cmdline` 排除僵尸/pid 复用)返回 `alarm_blink`;②兜底 12×15ms 多点采样
   - 验证:同一场景 `off` → `alarm_blink`,陈旧 pid 文件自动清理已实测
2. **`--no-led` 下模型把四种模式挨个试一遍**(4 次 control_led 全被拒)
   - 修复:①`--no-led` 追加最高优先级 sys_prompt;②拒绝返回值加 `hint` 明说「换 mode 也一样被拒」
   - 验证:control_led **4 次 → 1 次**,拒绝后立即如实汇报
3. **回归脚本收尾"假恢复"**:只写 trigger 不清爆闪子进程,且判据 `"heartbeat" in trigger` 对 `[none]` 也判真
   - 修复:先停爆闪子进程+清 pid 文件 → 亮度归位 → 切 trigger → 判据改为匹配 `[heartbeat]` 生效标记 + `blink_left==0`
4. **模型不知道「20°C 是演示阈值」+ 臆测工具实现**
   - 现象:LED 修好后汇报变成「SOC 温度长期偏高(>40°C)…存在硬件降频甚至**永久损坏**的风险」;还自说自话「若系统内部逻辑为 `0=off`,`1=heartbeat`…(推测)」
   - 根因:数据是对的、结论是错的 —— 模型缺「RK3588 多少度才算热」的领域常识,只能按"有没有告警"倒推,把演示阈值当成真实红线
   - 修复 sys_prompt:①补温度常识(正常 30~65°C / >75°C 才算过热 / 85°C 以上才需担心降频)+ 明确「阈值明显偏低(如 20°C)= 验收演示,不要判定真过热」;②禁止臆测工具内部实现(`control_led` 枚举编码、sysfs 数值含义),拿不准就说不确定
   - 修复后同一场景:「SOC 49.9°C ✅ 正常(30~65°C)」「**这些是低阈值演示事件,而非真实过热**」,臆测段落完全消失
   - **工程启示**:不是让模型更聪明,而是补上它缺的那块世界知识 —— Agent 工程最易漏也最见功力的一环

### 下一步(Agent 线)
1. ~~回归测试结果回填~~ ✅ 已回填(12/12 通过,三次全绿)
2. ~~巡检守护默认写 LED 模式用户验收~~ ✅ 已完成(占空比 49.7% 真实闪灯)
3. ~~多步演示闭环(巡检→研判→执行→汇报)~~ ✅ 已完成(两幕 PASS,三次复跑)
4. ~~ASR 板端实测(按 VOICE_ASR_PLAN 评估协议)~~ ✅ 已完成(2026-10-29:ASR RTF 0.023~0.025 / TTS 4 线程 RTF 0.564 / 常驻服务 5.5s→1.8s,见上方 M2 小节与 `BENCHMARKS.md` 2.11)
5. NPU 竞争"仅LLM/仅YOLO"对照场景补测(当前只有混合负载采样)
6. 把两幕演示固化成 systemd 服务(事件触发 Agent) —— 未开始
   - ⚠️ **注意前提已变**:2026-11-21 用户要求**不要开机自启**,所以即使将来做这条,
     也只做「事件触发拉起」,**不加开机自启**;`WantedBy` 留在 unit 里但不 `enable`。

---

## 编译优化与 MPP 硬编评估(2026-10-25): 一正一负

### ✅ CMAKE_BUILD_TYPE=Release —— 完成(此前所有 CPU 数字都是无优化跑出来的)
- **根因**:`build_native/CMakeCache.txt` 里 `CMAKE_BUILD_TYPE` 是**空的**,`flags.make` 里
  `CXX_FLAGS = -std=gnu++17` —— **一个 `-O` 都没有**。项目此前记录的全部 CPU 侧耗时
  (MJPG 软解 7.76ms / letterbox / DFL 解码 3.09ms / CSC 51~65ms)都是**悲观值**。
- **改动**(`edgevision/CMakeLists.txt`,206→222 行):默认 Release、`-O3 -DNDEBUG` + 架构标志
  自动探测 `-mcpu=cortex-a76.cortex-a55`(失败降级 `-mtune=cortex-a76`)、`option(BUILD_BENCH OFF)`
  把 bench 纳入同一口径、预留 `if(EXISTS src/mpp_jpeg_encoder.cpp)` 集成点、构建摘要打印
- **A/B 实测**(`taskset -c 6` 绑大核,6 轮交替):
  | 口径 | O0 | O3 | 变化 |
  |---|---|---|---|
  | 纯推理 `rknn_run` | 14.79~14.88 ms | 14.90~14.95 ms | **无变化(对照组,证明测量没漂)** |
  | **DFL 解码+NMS** | **3.44~3.51 ms** | **0.62~0.63 ms** | **5.5×** |
  | **全链路** | **18.91~19.06 ms** | **16.21~16.26 ms** | **−14.6%,52.6→61.7 FPS** |
- 二进制从 **206,256 B → 75,688 B(−63%)**
- **方法论收获(可讲)**:不绑核时 O0 的 p50 仍是 3.45ms 但 mean 被拖到 6.4~8.2ms、p95 冲到 17ms
  ——**调度迁移的长尾会污染均值,性能测量必须绑核**
- **生产二进制全链路补测**(同图同模型各 5 次,`taskset -c 6`),把历史「白捡 1.55×」验成真数:
  | 层 | O0 | O3 | 变化 | 判读 |
  |---|---|---|---|---|
  | MPP 硬解 | 1.250 ms | 1.322 ms | +5.8% | **对照组①** 硬件层,不该变 ✔ |
  | **NV12→RGB888 CSC** | **52.016 ms** | **33.583 ms** | **1.549×** ⭐ | 自有循环,优化直接命中 |
  | letterbox(`cv::resize`) | 1.184 ms | 1.222 ms | +3.2% | **对照组②** OpenCV 预编译库,动不了 ✔ |
  | NPU+DFL 解码 | 22.480 ms | 19.708 ms | −2.77 ms | 与 bench 的 −2.78ms 吻合 |
  | **全链路** | **76.928 ms** | **55.836 ms** | **−27.4%(1.378×)** | 13.0 → 17.9 FPS |
  → **两个"不该变"的对照组同时成立**(硬件层 + 预编译库层纹丝不动),唯一自有 CPU 热点 CSC 恰好 1.55×
  —— 排除测量漂移。**注意口径:"1.55×"是 CSC 单层,全链路是 −27.4%**,别混着说。
- 数据:`docs/BENCHMARKS.md` 2.8 节;所有结论都有 6 轮原始日志 + 5 次生产 A/B 日志

### ❌ MPP 硬编 JPEG —— 实测否掉(负结论,价值在于不写进简历当成功)
- `edgevision/{include/mpp_jpeg_encoder.h, src/mpp_jpeg_encoder.cpp, bench/bench_jpeg_encoder.cpp}`
  已实现并验证正确(NV12 输入,输出标准 baseline JPEG,9 图 Y-PSNR 42.46dB / 1280×720 49.27dB)
- **但速度输给软编**:1280×720 mean **7.24 vs 6.65 ms(1.07~1.09×)**;640×640 也是 1.13~1.20×;
  分辨率扫描 64×64~960×540 **全部档位硬编更慢**;4 路并行软编快 **1.88×**
- **唯一优势**:CPU 占用 **8.2% vs 99.7%**,每帧 CPU 时间 0.59ms vs 6.64ms
- **根因(延迟模型)**:硬编 = **0.35ms 固定开销 + 7.0e-6×像素**,软编 = 0 + 7.5e-6×像素
  → 每像素算力打平,硬编白付 ioctl+中断往返;小分辨率固定开销占比更高
- **"真走了硬件"的实证**:`fdba0000.jpege-core` 四核中断数 +3553/+703/+387/+167,其余 VPU 核 0 变化
- **结论**:单路 30fps 场景 CPU 不是瓶颈 → **从路线图划掉「MPP 硬编省 7.2ms」,改做 RGA CSC**
- 数据:`docs/BENCHMARKS.md` 2.9 节;踩坑 6 条在 `bench/mpp_jpeg_encoder_evidence.md`
  (最坑的一条:FIXQP 下 `fps_in_denom=0` 触发 `rc_frm_check_drop` 断言,直接 Segfault)

---

## 车载道路实景 3D 实时看板(2026-10-26 新增,8090 端口)

> 用户需求原话:「让板子循环读高速道路视频,浏览器里看到流畅的动态道路视频流,每帧上 7~8 辆车的 3D 彩色立方体线框紧贴车身移动,
> 右上角自车 BEV 雷达小地图实时动态闪烁」。**已 100% 真实跑通,零假数据。**

### 交付物
| 文件 | 行数 | 说明 |
|---|---|---|
| `edgevision/pipeline/edgevision_dashboard_main.cpp` | 783 | 主程序:mp4 循环 → letterbox 640 → NPU → 跨类别去重 → BEV 投影 → 3D 框 + 雷达 + HUD → MJPEG over HTTP |
| `edgevision/pipeline/bev_render.hpp` | — | 共享渲染层(header-only):`class_color` / `draw_3d_box` / `draw_2d_fallback` / `render_bev_radar` / `paste_radar` |
| `edgevision/web/dashboard.html` | 1270 | 单文件前端,零外链(唯一 `src` 取值 = `/stream`),深色 HUD + 500ms 轮询 `/api/stats` + 断流自愈 |
| `scripts/verify_bev_dashboard.py` | 997 | 端到端验收脚本,纯标准库 6 类检查(页面/stats/snapshot/stream/并发/帧变化性) |

### 实测数字(200 样本,`/api/stats` 直采;口径见 `BENCHMARKS.md` 2.10)
- **24~27 fps**(p50 **25.71** fps);单帧全链路 p50 **38.90 ms**(p95 42.03)
- 分段:**capture 5.42 + prep 7.84 + npu 16.39(dfl 0.69)+ draw 1.58 + encode 7.55**
- 每帧真实 3D 目标 **4~11 个,p50 8 个**(正好是用户要的 7~8 辆);循环 **100+ 圈**
- 端到端验收 **6/6 全绿**,其中第 6 项 **271 帧 → 271 个不同 crc32**(证明是活流不是重发同一张图)

### 三个值得讲的判断
1. **瓶颈不在 NPU**:NPU 16.39ms 只占 42%,而 CPU 侧 `prep 7.84 + encode 7.55 = 15.39ms` 占 40%,
   两者相加吃满 33.3ms 的源帧周期 → 这就是到不了 30fps 的直接原因。**下一步要提速得砍 CPU 侧,不是再压 NPU。**
2. **比单张 jpg 版快(38.90 vs 55.84ms)不是因为优化得好**:单张版在 1080p 全分辨率做 CSC(33.58ms),
   看板先 `resize` 到 720p 再算,等于把这块整个砍掉。**这是分辨率选择的收益,不能算算法优化。**
3. **跨类别去重不能塞进 `postprocess_dfl_free.cpp`**:那个 NMS 是 class-aware(不同类别互不抑制),
   导致一辆车被同时判成 truck/bus/car 输出 3 个 IoU≈0.96 的重合框。但它是**精度评估在用的公共组件**,
   COCO mAP 0.6087/0.6002 就是按它算的 → 改它会让已有指标全部失效。**去重放在看板业务层,口径隔离优先于代码复用。**
   实测丢弃率 ≈0.18 框/帧。

### 当时未实现（历史口径，本地进展见 §2.26、§2.27）
H.264 硬解(仍是 libavcodec 软解 5.42ms)/ RGA CSC / DMA-BUF 零拷贝 / 目标跟踪(`#idx` 跨帧不连续)/
RTSP / 摄像头输入(当前只吃视频文件)/ 30fps(实际 24~27,是原速的 82~90%)

---

## 2026-10-28 巡检守护运行态外化(修 Agent「什么时候报警闪烁」答错)

**问题**:问端侧 Agent「什么时候报警闪烁」,它答「只有超过 75°C 才会报警,当前 44.4°C 远低于该阈值,LED 常亮」——
同时出现了「20°C 阈值」和「75°C 才报警」两个互相否定的数字。
上板实测真相:**守护进程当时根本没在运行**,灯是上次异常退出留下的僵尸态
(`trigger=none` + `brightness=255`);而它历史配置用的是 `--temp-enter 20`,并不是 75。
「常亮」这个结论碰巧对,理由全错。

**根因**:告警阈值是守护进程的命令行参数,**属于进程内运行时状态,除它自己没人读得到**;
Agent 只有「历史事件日志」和「写死的默认值 75」两个来源,无法判断一条历史日志是正在生效还是三天前的。
再加上旧版 `get_system_health` 直接返回 `status: normal_optimal`(基于 75°C 判定)这种**结论字段**,
模型连推理都省了直接抄。

**改动(5 处代码 + 1 个 systemd 单元)**:

| 位置 | 改动 |
|---|---|
| `edgeagent/patrol/edgevision_patrol_daemon.cpp` | 每周期原子写 `/root/patrol/patrol_state.json`(pid/running/阈值/state/led/updated_at/stale_after_s);启动时自检残留僵尸态并恢复 heartbeat;退出写 `STOPPED` |
| `edgeagent/agent/rkllm_embodied_agent.cpp` | 新增工具 `get_patrol_status`(失联三条件:running + 时间戳未过期 + `kill(pid,0)==0`);删掉 `get_system_health` 的 `status` 结论字段;修复 `get_patrol_events` 丢弃 DAEMON_START 阈值的问题;重写 sys_prompt(「告警阈值 ≠ 物理过热阈值」) |
| `services/edgevision-patrol.service` | 纳入 systemd:`Restart=always` + `ExecStopPost` 恢复 heartbeat + `SuccessExitStatus=0 3`(单实例锁撞码不算失败) |
| `services/edgevision-patrol.default` | → `/etc/default/edgevision-patrol`,阈值走 `PATROL_ARGS`,验收改文件即可 |

**实测(同一块板、同一问题)**:
- 守护在跑(20°C):快照 `state=THERMAL_ALERT / led=alarm`,LED 采样 `255 0 255 0 255 0 255 0`;
  Agent 首轮主动调 `get_patrol_status`,答「**是的,现在会触发 LED 闪烁**……虽然 49°C 在物理安全范围内,但守护阈值极低(20°C)」✅
- 守护已停:快照 `running=false / reason=daemon_stopped`,Agent 答「现在不会自动报警,守护未运行」✅

**用法**:
```bash
systemctl start edgevision-patrol      # 生产阈值 75/70, 间隔 5s
systemctl status edgevision-patrol
cat /root/patrol/patrol_state.json     # 运行态一眼可见
# 验收演示要低阈值: 改 /etc/default/edgevision-patrol 的 PATROL_ARGS 后 restart
```
注意:单元已安装但**未 enable**(`systemctl is-enabled` = disabled),开机自启需手动 `systemctl enable`。
**这与 2026-11-21 的全局策略一致**:板上所有项目服务(`edgevision` / `voice-gateway` / `tts-daemon` /
`led-heartbeat` / `edgevision-patrol` / 各 dashboard、preview)**一律不 enable**,按需手动 `start`。

**同日第二轮:LED 状态查询的采样假象**。问「查看当前警告灯状态」,Agent 答「亮度 0(关闭)」+「正常呼吸闪烁」自相矛盾。
板上实测 `trigger=[heartbeat]` 占空比 **22%**(40 次采样亮 9 次)→ **单点读到 0 的概率约 78%**,灯在呼吸,读到的是灭相。
改 `get_led_status`:周期模式(`heartbeat`/`alarm`/`alarm_blink`)改回 **`brightness_duty_pct`**(20×60ms=1.2s 覆盖 1.2 个心跳周期),
静态模式(`on`/`off`)才回瞬时 `brightness`;prompt 禁止把瞬时值当开关状态、要求问「警告灯」时同时查 `get_patrol_status`。
实测修复后:heartbeat → 「亮度占用率约 25%,正常呼吸状态」✅;爆闪 → 「已触发温度告警,LED 进入报警闪烁」✅。
详见 TROUBLESHOOTING 第 23 条「**第二处**」——上一处只修了用户态爆闪,没覆盖内核 `heartbeat` 触发器。

**入口统一**:`rkllm_embodied_agent` 已改为指向 `rkllm_embodied_agent_p0` 的**软链接**,只维护一份二进制。
此前两个入口各自维护(`run_agent.sh` 调前者、交互会话跑后者),改完一个忘同步另一个,验证时因此跑了一次旧二进制。

## 2026-11-11 修复 `cap >>` 断帧即 Aborted（4 个取流点全部加固）

**现象**:`bash /root/lab/run_gimbal_tracking.sh`(纯预览)跑约 2 秒后:

```
terminate called after throwing an instance of 'cv::Exception'
  what(): OpenCV(4.5.1) ../modules/imgcodecs/src/loadsave.cpp:768:
            error: (-215:Assertion failed) !buf.empty() in function 'imdecode_'
Aborted
```

**根因**:抛异常的**不是业务代码**,是 OpenCV 的 V4L2 后端。摄像头出 MJPEG,
`cap >> bgr` 内部由 `cap_v4l.cpp` 调 `cv::imdecode` 解整包;驱动偶发交出 `bytesused==0`
的坏包(USB 带宽/AE/舵机同线束干扰)时,4.5.1 不检查长度就解 → `CV_Assert(!buf.empty())` 抛异常。
**`if (bgr.empty()) continue;` 完全无效**——异常在赋值语句内部就抛了,那行判空执行不到。

**改动**(同一套 `cam_read()`:`try/catch` + 计数 + 清空 `dst` + 连续 8 帧重开设备):

| 文件 | 说明 |
|---|---|
| `edgeagent/gimbal/host/w4_edgevision_gimbal_preview.cpp` | 崩的就是它;另加 `/status` 的 `dropped`/`reopens`/`badjpeg` 字段 + 网页面板「采集健康度」+ `imencode` 保护 |
| `edgevision/gateway/edgevision_gateway.cpp` | ⚠️ **最重要**:`edgevision.service` 7×24 常驻的 9000 网关,同一 bug 同样的设备/格式,只是没崩过 |
| `edgevision/gateway/edgevision_preview_real.cpp` | 8080 老预览,同一裸模式 |
| `edgevision/pipeline/edgevision_dashboard_main.cpp` | 8090 看板当前跑 mp4 不吃摄像头,但 `--cam` 一开就是同一颗雷,先挡上 |

**关键实现细节**:`cam_read()` 里**先 `dst.release()`**。`VideoCapture::read()` 失败时不改输出 Mat,
不清空会让上一帧冒充新帧 → "画面冻结但帧率还在涨",比崩溃更难查。

**验收**:
- 离线 harness `edgeagent/gimbal/host/test_cam_read_harness.cpp`(stub `cv::VideoCapture`,
  编程注入坏帧)6 条断言全过:异常不逃逸 / 计数准 / 坏帧后 `dst` 清空 /
  连续 8 帧触发重开 / 每 60 帧偶发 1 次不误触发重开 / 预热断帧不崩
  ```bash
  cd edgeagent/gimbal/host
  g++ -O2 -std=c++17 -Wall -Wextra -o /tmp/tcrh test_cam_read_harness.cpp && /tmp/tcrh
  ```
- 4 个源文件 `g++ -fsyntax-only -std=c++17 -Wall -Wextra` 零 error、无新增告警
  (WSL + 最小 OpenCV stub;真机编译仍需在板端做,见下)
- ⚠️ **板上二进制尚未重编**,现场仍是旧版。生效命令见 `docs/TROUBLESHOOTING.md` 第 53 条
  (★ 那里记着一个坑:两个同名 `build_preview.sh` 编的不是同一个程序,
  云台那个必须用绝对路径 `/root/esp32_gimbal/build_preview.sh`)
- ⚠️ **已知盲区(别当成"彻底修好了")**:本次修的是**会崩**的那条路径(零长度载荷)。
  同源的**静默重复帧**——载荷非零但解不出来时 `imdecode` 返回空 Mat 却不抛,
  `retrieveFrame()` 仍返回 true 并交出上一帧——**没修也修不了**,
  要等 OpenCV #30666 的修复进 5.2。表现为画面卡一下,不崩。

详见 `docs/TROUBLESHOOTING.md` **第 53 条**。

## 2026-11-16 云台硬件结论：50 元平台做不了双轴追踪（**如实记录，勿再投入**）

**排查耗时**：约 5 小时。**结论：不是软件问题，是硬件能力不足。**

**用户提供的硬件事实（一句话解释所有矛盾）**：

> 「两个舵机平台 50 块钱，接触不太好，**底座还是 360 转的**，
> 虽然两个有时都能动，但是有时又完全不动。」

**两个独立缺陷**：

| # | 缺陷 | 后果 |
|---|---|---|
| ① | **底座是 360° 连续旋转舵机** | 1500µs=停，偏离=**一直转**。控制律以为「转 30°」，实际「全速不停转」→ 缠线、`pan` 永远 `-90 SATURATED` |
| ② | **接线接触不良** | 「有时动有时不动」，同一命令像素差异在 3%~55% 之间跳 |

**软件侧已被逐一证明正常（这些才是可以对外讲的部分）**：

| 项 | 实测 |
|---|---|
| 固件 PWM | `pw_avg=2166µs / per_avg=20000µs`，50Hz **零抖动** |
| 两个引脚 | GPIO14 `1832µs`、GPIO15 `2166µs`，**都精确跟随命令** |
| 命令响应 | `P 0 ±30` → `OK 0.0 ±30.0`，10/10 轮稳定 |
| 9000 / 8080 | 均正常监听，断帧保护已加 |

**本次新增/修复（保留，与云台硬件无关）**：

- `--rotate 90/180/270`：摄像头倒装矫正（实测预处理 +2ms）。**摄像头之前是倒的，导致按画面对准方向越调越偏**，这是真实干扰源，已修。
- `test_one_axis.py` / `g.py`：单轴手动测试与角度设置工具。
- `uvc_recover.sh`：uvcvideo unbind/bind 复位（未真机验证）。

**若要重做，硬件下限**：MG90S ¥15/个（**认准 180° 定位版**，不要 270/360）+ 二轴支架 ¥20 + ≥4A 电源。

详见 `docs/TROUBLESHOOTING.md` **第 56 条**。

## 面试材料(2026-10-30 更新)

> 用户指令「停下来准备面试」。**从此不再开新功能**,所有精力转到「把已经做出来的东西讲清楚」。

### 新增
| 文件 | 内容 | 干什么用 |
|---|---|---|
| `docs/RK3588端侧AI部署-面试问答详解.docx` / `.pdf` | **19 章 252 页成书**：193 个问答 + 62 处费曼讲解，含第 16/17 章「简历逐条对应」与附录「十二句不能说错的话」 | **面试主材料，先看这份** |
| `docs/resumes/<端侧AI部署_实习简历_v13>.pdf` | 端侧AI部署版 v13（严格 1 页 A4）：每条 bullet 都是「现象→错误初判→证据→根因→修法」判断链 | 端侧算法/部署岗主力简历 |
| `docs/resumes/<Linux应用开发_实习简历_v13>.pdf` | Linux应用开发版 v13（严格 1 页 A4）：同样改为判断链写法，突出系统编程与排障 | 嵌入式 Linux / C++ 软件岗主力简历 |

### 面试材料的历史沿革
1. 最初只有 `docs/interview/`（W1~W6 六周材料 + 高频八股，179 个问答），2026-10-25 写成。
2. 2026-10-26 扩写成 `docs/interview_book/`（193 个问答 + 费曼讲解 + 16/17 章简历对应），**是旧版的超集**。
3. 2026-10-30 旧版 `docs/interview/` 已删除（内容 100% 被成书覆盖），只保留成书。

### 五条杀手故事(面试最值钱的部分)
1. 官方 5.5ms vs 实测 37ms —— 同算子位置不同差 6 倍,归因不靠猜
2. 余弦 0.9965 骗了我 —— cls 精确等于 0.5 = sigmoid(0),分类头早废了
3. **演示全绿但 Agent 在说谎** —— 分层定位「模型幻觉 vs 感知层喂错数据」
4. 模型不缺智商,缺**可观测性** —— 先被判 49°C「永久损坏风险」,补 75°C 常识后又拿它去否定守护的真实告警(守护阈值 20°C)。两次都不是幻觉,是它没法知道"当前生效阈值到底是多少"
5. **MPP 硬编走通了,但我把它从路线图划掉** —— 负结论也是结论

### 当时的投递红线（未部署实验需单独说明，见 §2.26、§2.27）
端到端 18ms / 三核 150+ FPS / 功耗 9.5W / DMA-BUF 零拷贝 / RGA 硬件 CSC /
RTSP-H.264 硬解 / 4 路 1080P / ByteTrack 进 C++ / 余弦 0.9965 当精度

### ✅ 投递前检查（2026-11-21 已清空阻塞项）

- ~~`git push` 卡凭据~~ —— **已解决**：`960fb5f..dbe6b50` 已推上 `origin/main`，指纹登录可用。
  验证：`git ls-remote --heads origin` 返回 `dbe6b50`，`git status -sb` 不再 ahead。
- ~~板子口令在公开仓库历史里仍有效~~ —— **已解决**：root 口令 2026-11-20 已更换。
- **仍然建议**：投递前再跑一次 `bash scripts/check_repo.sh`（7 项，无需板子，几十秒）。
  它覆盖凭据泄漏、248B 协议口径、.py/.sh 语法、unit 与别名一致性、文档口径、构建产物误提交。

### ✅ 身份信息脱敏（2026-12-11）

有人看了这个公开仓库，直接问「你是不是 X 学校的」——不用翻代码，README 与 demo 页面
上就写着学校名和专业。凭据泄漏会出事，身份泄漏只是被认出来，但**同一个毛病：
一次修完不等于以后不复发**，所以和密码一样进机器扫描。

- **改了什么**：`demo/` 三处看板与启动脚本的落款（原来带学校名与姓名）→ 只留 `ccr1009`；
  `docs/archive/` 里的教育背景、地缘优势、专利申请人/发明人、专业代码与届别；
  `docs/CURRENT_STATUS.md` 与 `docs/workspace/AGENTS.md` 里的简历路径与自我介绍；
  以及 `edgeagent/gimbal/`、`edgeagent/tests/` 里 12 处 `C:\Users\<本机用户名>` 硬编码路径
  （能反推本机账户，脚本里已改 `$env:USERPROFILE`）。
- **新增机器检查**：`scripts/check_secrets.sh` 增加 **`IDENTITY_RULES` 7 条**（学校、姓名、
  籍贯、导师单位、专业代码/届别、本机用户目录），与凭据规则分开扫 —— `docs/archive/` 的
  白名单只豁免凭据类，不再顺带豁免身份信息。反向测试已验证能命中。
  规则本身以 base64 存在脚本里（`--dump-identity-rules` 可还原查看）：扫描器要进公开仓库，
  把真实学校名、姓名写成规则字面量，等于自己又漏一次 —— 第一版就是这么漏的。
- **顺手修了个真 bug**：脚本原来用 `${entry%%|*}` 取正则，它从**第一个** `|` 就开始截，
  多关键词规则（如「学校全称|学校简称|英文缩写」）实际只匹配了第一个词 → 改成 `${entry%|*}`
  取模式、`${entry##*|}` 取说明。之前 `--all` 跑出来「干净」有一部分是这个 bug 造成的假阴性。
- **未处理**：git 历史里仍有两份早期简历 `docs/resume_*.docx/pdf`（含姓名、学校、学校邮箱）
  与 commit author 邮箱（`@siat` 域名）。要彻底清得 `git filter-repo` + force push，
  会改写所有 commit hash，暂不做。

