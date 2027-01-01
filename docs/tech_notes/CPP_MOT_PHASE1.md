# 8090 车辆跟踪第一阶段开发报告

2026-12-12 · 本地 `feature/cpp-mot-tracking` · 基点 `a77be72` · 待技术审查

**本轮验证了两个前提**。看板可以在保持原有检测结果的同时拿到低分候选。独立 C++ 跟踪器可以消费真实车框并分配帧内唯一 ID。**当前看板还没有跨帧 ID 或 BEV 同色联动**。原版和新版的性能测量都没有运行跟踪器。分轮数据、哈希与采样局限见 [BENCHMARKS §2.22](../BENCHMARKS.md)。

## 1. 方案核查与工作区

- 本地 HEAD 与方案基点一致。从 main 创建指定分支，未暂存、提交、推送或合并。初始未跟踪的 `EdgeVision-Next.md`、`curiosity-lab.html`、`docs/paper/` 原样保留。未变动模型、旧 Python 原型、服务配置和 248 B 协议。
- 当前入口为 `edgevision/pipeline/edgevision_dashboard_main.cpp`。CMake 依赖 OpenCV core/imgproc/imgcodecs/videoio。板端有 OpenCV video 模块，当前看板未显式链接它，未来使用 KalmanFilter 时要补齐。MP4 路径使用 VideoCapture 和 imencode。启动时 MPP 报 `client 12 driver is not ready`，未阻塞这条路径，未验证 MPP 硬解。
- 主循环先推理、去重、筛交通类、逆 letterbox、裁剪，宽或高 ≤2 像素的框退出。投影完成后按距离排序。将来应在排序前绑定 `det_index`，避免车辆远近变化导致换号。当前雷达消费类别和 3D 框，仍按原方式绘制。快照中可见密集目标的距离标签重叠，后续加 ID 时需考虑避让。
- `frame_id` 跨圈累计。当前 HUD 比 JSON 小 1，因 HUD 在计数递增前绘制。本轮保留原行为。检测 JSON 只列有 3D 定位的前 12 项，且无 xyxy。HTTP 会漏采，后续跟踪日志要从主循环导出。
- 板端原生编译，单独临时目录解包原版和新版，复用已有模型、视频、MPP。未替换 `/root/edgevision` 下的程序。原服务绑定所有网卡，实验用独立网络命名空间限制在回环接口。未占摄像头，未操作 systemd 服务。

## 2. 改动与接口

路径相对 `edgevision/`。

| 文件 | 实际改动 |
|---|---|
| `inference/postprocess_dfl_free.h`、`inference/postprocess_dfl_free.cpp` | 新增 Thresholds、decode_split。保留原两种 decode 签名。 |
| `inference/rknn_engine_dfl_free.h`、`inference/rknn_engine_dfl_free.cpp` | 新增实例级 set_thresholds、last_low_detections。run_inference 的原签名及主输出保留。 |
| `pipeline/edgevision_dashboard_main.cpp` | 增加阈值、发布帧数参数及校验。开启低分时在退出日志输出计数。HTTP 字段未变。 |
| `tracking/{types,tracker}.hpp`、`tracking/tracker.cpp` | 输入、状态、映射和独立的高分 IoU 贪心基线。未链接到其他业务程序。 |
| `CMakeLists.txt`、`tests/{tracking,threshold}_test.cpp` | 可选 CTest 目标。默认关闭，Release 下保留断言检查。 |

### 置信度链路

模型输出 `[1,64,8400]` 和已过 sigmoid 的 `[1,80,8400]`。每个 anchor 取最高类别概率，同分保留先遇到的类别。原引擎把 0.25、0.45 固定传给解码器。原逻辑在 DFL softmax 前跳过低于 0.25 的候选。单改看板拿不到这些候选。

| 参数 | 默认 | 含义 |
|---|---|---|
| `--conf-threshold H` | 0.25 | [0,1]，分数 ≥ H 进入原链路。直接下降 H 会改变显示。 |
| `--nms-threshold I` | 0.45 | [0,1]，同类 IoU > I 才抑制。看板跨类去重仍用 IoU > 0.65。 |
| `--low-conf-threshold L` | 关闭 | 0 ≤ L < H，单独收集 [L,H) 供后续跟踪使用，不参与显示。 |
| `--max-frames N` | 不限 | 正整数，发布 N 帧后正常退出。有限帧模式提前结束返回非零。 |

同一次推理，高低分分别排序后合并做同类 NMS，高分优先，共用 300 个保留名额。`reserve(256)` 只预留内存。分开排序可保留原版同分高分框的取舍。低分结果仍在模型坐标系，需在下一次推理前消费。下一阶段要处理与高分框的跨类重复，变换至同一画布后再取 car。

### 独立跟踪器

每路一个 `Tracker`。调用方传入 car 的 `Candidate{det_index, xyxy, score}`，每个成功读取的帧都调用 `update(seq, t_ms, candidates)`。返回按 det_index 排序的 Match，含可空 ID 和匹配阶段。默认 high=0.25，接入时要与 H 同步。相同帧内索引重复或框非法会抛出异常，调用方应记录并清状态。

高分框按 IoU 降序一对一分配，默认门槛 0.30，同分按轨迹创建顺序、检测索引决胜。连续两帧命中确认，首次失配的未确认轨迹丢弃。已确认轨迹失配后进入 Lost，距最后观测超过 500 ms 删除。只记录最近 24 个实测底边中心点。显式 `reset(epoch)` 处理切源和回绕，序号非递增或时间倒退时自动换段。当前低分框不建轨也不续轨，Stage::Low 预留。

## 3. 板端复现

在隔离副本根目录执行，目录下需有原工程的 `data/` 和 `third_party/mpp/`。原版构建去掉测试开关，只指定 edgevision_dashboard。该工程里的 CROSS_COMPILE_RK3588 选择真实 NPU 分支，实际编译器为板端 /usr/bin/c++。

```bash
B=build
cmake -S edgevision -B "$B" -DCMAKE_BUILD_TYPE=Release \
    -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON
cmake --build "$B" --target edgevision_dashboard tracking_test threshold_test -j4
(cd "$B" && ctest --output-on-failure)
cmake --build "$B" -j4
ldd "$B/tracking_test"

cmake -S edgevision -B cpu -DCMAKE_BUILD_TYPE=Debug \
    -DCROSS_COMPILE_RK3588=OFF -DBUILD_TRACKING_TESTS=ON \
    -DCMAKE_CXX_FLAGS='-Wall -Wextra -fsanitize=address,undefined -fno-omit-frame-pointer'
cmake --build cpu --target tracking_test threshold_test -j4
(cd cpu && ctest --output-on-failure)
```

以下命令在板端同一实验 shell 中运行。独立网络空间需要相应权限。

```bash
unshare -n bash
ip link set lo up
V=data/videos/highway_traffic.mp4
M=data/models/yolov8n_dflfree_rk3588_i8.rknn
sha256sum "$V" "$M"
EXE=./build/edgevision_dashboard
"$EXE" --port 18090 --video "$V" --model "$M" > dashboard.log 2>&1 &
pid=$!
sleep 2
python3 scripts/verify_bev_dashboard.py --host 127.0.0.1 --port 18090 --seconds 10 --min-fps 8
kill -INT "$pid"
wait "$pid"
"$EXE" --port 18090 --video "$V" --model "$M" --max-frames 267 \
    --conf-threshold 0.25 --nms-threshold 0.45 --low-conf-threshold 0.10
exit
```

本地原始记录在仓库上一级的 `_workbench/test_results/evmot.lltbEX2l/`。工具随记录保存，未入公开仓库。复测三轮可在全新板端实验目录把 `sample.py` 放在原版和新版目录的上一层，在各自独立网络空间内执行 `python3 ../sample.py orig` 或 `python3 ../sample.py default`。每轮建立新目录，避免覆盖旧数据。

| 记录 | 内容 |
|---|---|
| `base/orig{1,2,3}/`、`next/default{1,2,3}/` | 逐次观测 stats.jsonl、summary.json、dashboard.log、snapshot.jpg。运行 compare.py 对齐同帧。 |
| `base/solo.log`、`next/solo.log`、`verification.log` | 单独验收、非法参数与限定帧数日志。 |
| `trace.py`、`trace_run.sh`、`replay.cpp`、`trace.log`、`trace_*/` | 只在临时源码副本插桩，导出框、cmp、离线回放。插桩运行不计入性能。 |
| `compat.sh`、`asan.sh`、`environment.log`、`next/{build,cpu}/Testing/Temporary/LastTest.log` | 兼容构建命令、依赖、路由和单测记录。 |

## 4. 验证结果与审查项

- 原版和新版均通过看板 6/6 验收。11 组非法 CLI 输入被拒绝。原版、新版默认和额外收集低分三份单圈检测记录一致。真实 car 回放同帧无重复 ID。详见 [分轮实测和统计边界](../BENCHMARKS.md) §2.22。
- 两个测试目标在 Release 及 Debug + ASan/UBSan 分别通过 2/2。覆盖阈值等号、同类与异类重叠、同分和 300 上限、空帧、顺序互换、短遮挡、过期、回绕、低分孤框、重复索引、尾迹长度。单测数值夹具未用于性能或质量统计。ldd 确认 tracking_test 不依赖 RKNN 或 OpenCV。
- 8080 预览、9000 网关、云台预览仅做隔离编译链接。Agent/云台纯函数测试 134+23+50+25 全过。未运行涉及摄像头、真实舵机或系统服务启停的整机回归。`regress.py` 和 `explore.py` 会改动服务与外设状态，本轮未执行。`loop_check.sh`、`test_e2e.sh` 因未运行 TTS daemon 均在前置检查返回 1。未启动 TTS 或调节音量。
- 审查后再统一帧号与源时间，接入 car 和 BEV，保留 off 契约。尚未实现 Kalman、匈牙利分配、低分续轨、跟踪日志、跨帧质量评估和长稳测试。当前无 ByteTrack 或换号改善结论。
