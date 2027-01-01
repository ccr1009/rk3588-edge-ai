# 8090 第四阶段 · RKNN 内存与推理对照

2026-12-14 · 本地 `feature/cpp-mot-tracking` · 未部署

沿用第三阶段的 RK3588、DFL-Free 模型与高速视频。阶段目标是减少 CPU 搬运和转换开销，同时保留跟踪 ID、低分候选和 BEV 结果。测量口径、逐轮结果与已知限制见 [BENCHMARKS §2.28](../BENCHMARKS.md)。

## 改动与兼容

- [引擎接口](../../edgevision/inference/rknn_engine_dfl_free.h) 和 [RKNN 实现](../../edgevision/inference/rknn_engine_dfl_free.cpp) 保留原有初始化与推理调用。新增初始化前的 `set_io`、借用输入槽及单上下文三核掩码。检查设置核心的返回码。明确指定的内存路径不匹配时报错，避免静默切换后把基线测成优化版。
- [看板](../../edgevision/pipeline/edgevision_dashboard_main.cpp) 接受 `--npu-io float|prealloc|int8|dma` 和 `--npu-core auto|0|1|2|all`。缺省为 float、auto，原来的 serial、off、OpenCV、CPU 不变。使用指标日志或显式切到非默认路径时，stats 追加 `npu_io`、`npu_core`、`rknn_run_ms`。原 `npu_ms` 包含送入、运行、取出、解码、释放，不能再加一次 `decode_ms`。运行库调用的墙钟时间也不能解释为芯片纯算力。
- [后处理](../../edgevision/inference/postprocess_dfl_free.cpp) 对两个张量分别读取 scale 和 zero point。分类先比较有符号字节，连续布局用 NEON 每次比较 16 个 anchor，尾部走标量。对每个 anchor 的最大分数按 `(q - zp) * scale` 还原，在浮点域判断高低阈值。同分选择序号最小的类别，仅对通过筛选的框还原 64 个回归值。DFL、排序、同类 NMS 与 300 个框上限复用原逻辑。每个线程单独缓存网格和分类临时数组。
- [阈值测试](../../edgevision/tests/threshold_test.cpp) 覆盖两种布局的四种组合、正负极值、分类同分、分数恰好等于高低阈值、关闭低分和空帧清理。数值夹具仅用于单测。
- [离线测试](../../edgevision/benchmark/bench_dflfree_io.cpp) 在 `BUILD_BENCH` 和板端 OpenCV videoio 可用时编译。原 `bench_npu.cpp` 探针保留。并行模式使用三个上下文，各绑一个核，按原帧下标分片、写回和校验，未接入有时序依赖的跟踪器。
- [分组测试](../../scripts/bench_dashboard_pipeline.py) 新增 `--npu`，验证实用配置、帧序、回绕、检测、ID 和日志摘要。[持续收流](../../scripts/soak_dashboard_pipeline.py) 支持同一组 RKNN 参数，并尝试按 inode 去重采样进程 fdinfo 中可见的 DMA-BUF。内核未导出字段时不填数字。

## 内存归属

| 选项 | 输入 | 输出 |
|---|---|---|
| float | 原有 RGB，传给 inputs_set | 运行库分配浮点输出，解码后 release |
| prealloc | 预分配 RGB，传给 inputs_set | 复用两块浮点数组，is_prealloc=1 |
| int8 | 同 prealloc | 复用两块 INT8 数组，want_float=0 |
| dma | 直接写 RKNN 分配的原生有符号 RGB，按槽绑定 | 两块原生 INT8 内存，初始化时绑定，run 返回后直接解码 |

非默认路径为读帧、队列、推理各留一个输入槽。队列只有一个等待位，读线程须成功提交前一帧才能读下一帧。按全局帧号轮换，回绕不会提前复用。推理为同步调用，完成后立刻释放本帧对 RGB 的引用，渲染和编码只用 BGR 画布。扩队列或改异步 RKNN 前必须重新检查这个约束。

DMA 模式要求原生与逻辑布局、长度、量化参数相符，连续 NHWC 输入，量化可等价写成 RGB 减 128。CPU [中心采样](../../edgevision/media/dashboard_media.hpp) 同步翻转符号位，包括灰边。普通 CPU 和 [RGA](../../edgevision/media/dashboard_rga.cpp) 先写 RGB 再原位转换。使用 rknn_create_mem 返回的 fd 和映射地址，输入 pass_through=1，使用 rknn_set_io_mem 绑定。SDK 默认同步，应用不跳过缓存维护。没有将解码器的 NV12 fd 直接交给 RKNN，仍有颜色转换、预处理、绘制和 JPEG 编码。此处的零拷贝范围限于应用与 RKNN 之间的张量读写。

## 板端原生复现

工程根目录需有高速视频、模型及原工程的 third_party 依赖。先确认服务与负载允许离线测试。下面只在 RK3588 上执行，CMake 中的 CROSS_COMPILE_RK3588 用于选择板端目标。脚本会新建结果目录，请使用尚不存在的目录名。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON \
  -DBUILD_TRACKING_TESTS=ON -DBUILD_BENCH=ON -DDASHBOARD_MPP=ON -DDASHBOARD_RGA=ON
cmake --build build --target edgevision_dashboard dashboard_media_test bench_dflfree_io \
  tracking_test threshold_test pipeline_test -j4
(cd build && ctest --output-on-failure)
taskset -c 4-7 build/dashboard_media_test data/videos/highway_traffic.mp4
taskset -c 4-7 build/bench_dflfree_io data/models/yolov8n_dflfree_rk3588_i8.rknn data/videos/highway_traffic.mp4

unshare -n bash
set -e
ip link set lo up
taskset -c 4-7 python3 scripts/bench_dashboard_pipeline.py final --npu --rounds 3 --frames 600 --warmup 100
python3 scripts/soak_dashboard_pipeline.py continuous --tracker byte --decoder mpp --preprocess center --npu-io dma --seconds 120
exit
```

隔离命名空间内的单路试跑命令如下。若需恢复第三阶段组合，移除两个 npu 参数即可。

```bash
taskset -c 4-7 build/edgevision_dashboard --port 18090 --video data/videos/highway_traffic.mp4 \
  --pipeline async --tracker byte --decoder mpp --preprocess center --width 1920 --height 1080 \
  --quality 92 --npu-io dma --npu-core auto --max-frames 600 --metrics-log trial.jsonl
```

## 兼容性与构建排查

- 板端全新目录完成 Release 构建，tracking_test、threshold_test、pipeline_test 全部通过。另用默认关闭 MPP、RGA 的配置编译看板。网关按 C++14 链接，8080 预览和云台预览按 C++17 链接，均未启动相应服务。编译详情见本机证据目录的 check.sh 和 compat.log。
- Agent/云台纯函数 test_class_route、test_guard、test_routing、test_closing 分别通过 134、23、50、25 项。开发机 `python -X utf8 -m unittest discover -s tests -p test_eval_tracks.py` 通过 4 项。
- 语音 loop_check.sh 与 test_e2e.sh 在 TTS 未运行的前置检查退出，返回码均为 1。未执行会触发服务切换和外设动作的 regress.py 与 explore.py。以上结果不能替代真实语音和云台联调。
- 用 tar 覆盖源码后增量编译，MPP + RGA + DMA 首帧返回推理失败。板端旧 dashboard_rga.cpp.o 时间为 13:42:56，解包后的新源码时间为 13:40:23，构建日志显示跳过重编。旧实现重新分配 RGB 后脱离绑定的槽。复现时应使用全新构建目录或 clean-first，尤其是上传保留原文件时间的归档时。

全新构建后，OpenCV/CPU、MPP/CPU、MPP/RGA、OpenCV/RGA、MPP/center 每组各 12 帧，组内 float 与 dma 检测字段一致。这个检查只说明同一预处理下的两种推理路径一致，RGA 与中心采样的像素差异仍存在。无效 I/O 名、核编号 3 均返回失败。默认构建、硬件构建和指定 core 0、1、2、all 的首帧检测字段相同。

INT8 与 DMA 两组各自通过 verify_bev_dashboard.py 的 6 项 HTTP 检查。单独抓取 DMA 输出，按帧号和 JPEG 长度对齐 270 帧，解码后去掉顶部 64 行动态 HUD，与上版 MPP/center 的其余像素逐帧一致，覆盖一次视频回绕。审查 MP4 只取第一个完整的 267 帧，H.264 转码供观看，像素对照用转码前的 MJPEG。

## 本机证据

`_test_results/npu_20261214/` 为忽略目录。before.tgz 保存动手前的源码，v2.tgz 对应 NEON 分组测试，candidate.tgz 为最终候选。measurements.tgz 保存初版、优化版与离线基准，playback.tar 保存原始看板收流和 HTTP 验收，acceptance.tgz 保存最终构建与收流数据。audit.py 复算摘要并对照第三阶段记录，video.py 复核解码像素并转码。首次增量编译的失败记录在 verify.log 和 qa/，干净构建使用 clean.log 与 cleanqa/。

## 审查结论

单路优先节省 CPU 时建议试用 dma auto。引擎 P50 从 16.19 降至 15.02 ms，读帧至发布 P95 从 44.525 降至 43.362 ms。追求本轮最低 P95 可试 int8 all，不过使用三核对其它服务的影响尚未测量。仅做浮点预分配收益很小。离线三个上下文同时工作时中位吞吐为 181.999 FPS，单帧 P50 比单核高 1.237 ms。看板保持 30 FPS 源限速和单线程有序推理。

DMA 两分钟收流连续接收 3,602 帧，排空后发布 3,603 帧，无客户端跳号。对照时按全局帧号匹配前一阶段的连续记录，因为 dropped_cross_class 是跨回绕累计值。后续仍需验证更长时间的内存趋势、多服务争用和其它模型布局。保持现行默认配置，等待技术审查。
