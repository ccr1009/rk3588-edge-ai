# 8090 硬件解码与预处理审查报告

2026-12-14 · 本地 `feature/cpp-mot-tracking` · 未部署

## 目标与边界

第二阶段的高速视频已达到源帧率上限。本轮看 CPU 占用、单帧延迟、回绕、检测框与 ID 一致性。保留模型、分辨率、阈值、跟踪算法、渲染和 JPEG 质量。正式数据见 [BENCHMARKS §2.27](../BENCHMARKS.md)。

**建议测试配置**　以 highway_traffic.mp4 为输入，选择 `--decoder mpp --preprocess center --width 1920 --height 1080`。当前工程默认编译关闭两项硬件扩展，运行时仍默认 OpenCV、CPU、serial、off。两项 CMake 开关只作用于看板及其硬件验证程序，既有 JPEG 模块约定不变。没有改动 8080、9000、Agent、语音、云台、模型或 systemd。

## 实现

1. [H.264 读帧](../../edgevision/media/dashboard_mpp.cpp) 通过 libavformat 解封装，用 h264_mp4toannexb 将 MP4 的 AVC 包转换为 Annex B。MPP 队列满时保留未接收的包，先取出已解码帧。片尾先排空 BSF，再送 EOS，取完延迟输出后才 reset、seek 和清空 BSF。已知总帧数时检查是否匹配，异常和超时报错退出。RKNN、跟踪和回绕 ID 清空的线程归属与上版相同。
2. **CPU 转换**从 MPP 的可缓存 DRM 缓冲区获取 NV12。按水平和垂直 stride 取 UV 起点，读前后进行 DMA-BUF 同步。把交错 UV 拆成平面后，由 libswscale 转 BGR。这样避开了板端直接 NV12 转 BGR 的慢路径。此处有真实的数据搬运。1080P 输入的实际 stride 为 1920×1088，按显示高度 1080 计算 UV 起点会读错。
3. [中心采样](../../edgevision/media/dashboard_media.hpp) 对双线性插值，采样坐标为 `(x+0.5)·s−0.5`。当缩放因子为奇数整数时恰为整数。1920×1080 到 640×360 的有效区域取 `(3x+1,3y+1)`，同时将 BGR 换为 RGB，上下各填 140 行灰边。此路径是 CPU 优化，可与 OpenCV 或 MPP 配对。若输出画布为 1280×720，则缩放因子为 2，必须选择 cpu 或另行验证 rga。
4. [RGA](../../edgevision/media/dashboard_rga.cpp) 使用 librga 同步转换与缩放。OpenCV 输入从 BGR 画布走 RGA 生成模型输入。MPP 输入通过同一个 NV12 fd 分别生成 BGR 画布和 RGB 模型输入，避免再次读取整幅 BGR。读帧线程持有 MPP 帧至两次转换完成，后续线程只接收独占 cv::Mat。画布、模型有效区域按当前实现要求宽度为 16 的倍数、高度为偶数。RGA 的缩放和颜色转换有像素偏差，保留实验开关。
5. [看板主程序](../../edgevision/pipeline/edgevision_dashboard_main.cpp) 只在非默认路径追加 decoder、preprocess、mpp_read_ms、canvas_ms、rga_rgb_ms。mpp_read_ms 是主机取帧和按需送包的耗时，包含可能的回绕等待，异步解码器可提前准备帧。canvas_ms 是 MPP 帧转 BGR 画布的时间。这两者都在 capture_ms 中。rga_rgb_ms 属于 preprocess_ms。不要把分项重复加到总耗时，也不要把取帧耗时当作 VPU 纯解码耗时。

## 复现

板上已有 GCC 10.2.1、CMake 3.18.4、OpenCV 4.5.1、FFmpeg 开发库、librga 及工程自带 third_party/mpp。使用独立项目副本和空闲 RK3588。CROSS_COMPILE_RK3588 选择工程目标，编译器为板端 g++。确认 ldd 指向该副本的 MPP，旧系统库有已知兼容性问题。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release \
  -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON \
  -DDASHBOARD_MPP=ON -DDASHBOARD_RGA=ON
cmake --build build --target edgevision_dashboard dashboard_media_test tracking_test threshold_test pipeline_test -j4
(cd build && ctest --output-on-failure)
ldd build/edgevision_dashboard | grep -E 'mpp|rga|avformat|avcodec|swscale'
taskset -c 4-7 ./build/dashboard_media_test data/videos/highway_traffic.mp4
unshare -n bash
set -e
ip link set lo up
taskset -c 4-7 python3 scripts/bench_dashboard_pipeline.py perf --media --rounds 3 --frames 600 --warmup 100
python3 scripts/soak_dashboard_pipeline.py continuous --tracker byte --decoder mpp --preprocess center --seconds 1800
exit
```

每次指定新目录。硬件验证程序依赖真实板卡和 MP4，仅在两项扩展和 BUILD_TRACKING_TESTS 全开时构建，需单独执行。针对 16:9 素材，核对一圈及再次读到的前 3 帧，统计有效区域全通道绝对差，检查灰边与输出时序。RGA 阈值只排查明显错误，视觉和检测效果仍须另测。

**采集跟踪证据**　进入同样的独立网络后执行。使用同一片的候选比较仅适用于候选完全相同的组合。不同后端改变了检测框时，按同帧 IoU ≥ 0.5 一对一配对作参考一致性检查，不能以原检测替代人工真值。

```bash
mkdir quality
for mode in opencv-cpu mpp-cpu opencv-rga mpp-rga; do
  taskset -c 4-7 ./build/edgevision_dashboard --port 18090 --video data/videos/highway_traffic.mp4 \
    --pipeline async --tracker byte --width 1920 --height 1080 --quality 92 \
    --decoder "${mode%-*}" --preprocess "${mode#*-}" --max-frames 535 \
    --metrics-log "quality/$mode.jsonl" --track-log "quality/$mode.tracks"
done
python3 scripts/eval_tracks.py --frames 267 quality/{opencv-cpu,mpp-cpu}.tracks
```

## 验收与遗留问题

- MPP + center 与原 OpenCV + CPU 的检测和跟踪结果一致，进程 CPU 占用减少 38.8%，读帧到发布的 P95 降低 6.1%。同条件测试均约 30 FPS。MPP + RGA 的 CPU 占用更低，但跟踪空档增多，保留为可选实验。
- 首轮连续测试在约 600 秒结束，未生成完整汇总，原因未确认。第二次让板端独立写入日志，连续 1800 秒，收流 54002 帧，期间无跳号。排空后发布 54003 帧，逐帧对照和完整摘要均与上一阶段的高速片结果一致。
- 长稳测试中进程 RSS 中位数从 110.65 增至 115.44 MiB。约第 1605 秒采样时出现阶跃，原因未定。建议在更长时间、多种分辨率的测试中跟踪缓冲池、RSS 和 DMA 内存，不能据半小时结果排除长期增长。
- 所有测试均在板端临时目录内完成，未替换线上程序。当前仍需人工标注判定 RGA 输出差异是否影响实际车辆精度。

## 限制

- 实验后端限定本地视频。MPP 主要验证逐行扫描的 H.264 MP4、8 位 4:2:0、有限范围或未标明范围、线性 NV12 和固定分辨率。帧率沿用源平均帧率或 --source-fps，未实现按可变 PTS 播放。未验证 H.265、流媒体、摄像头、多路抢占、VPU 内核异常恢复或完整 DMA-BUF 零拷贝。
- 显式要求的后端不可用、几何不符或解码错误会返回失败。请保留默认回退命令 `--decoder opencv --preprocess cpu`。硬件版启动时仍出现 MPP 的 `client 12 driver is not ready` 日志，不能仅凭启动日志断言失败或成功，需以实际解码、排空、像素及帧数核验为准。
- 本机证据在忽略目录 `_test_results/hw_20261214/`。before.tgz 保存本轮修改前的 edgevision 和既有基准脚本。first/ 是四种组合的逐帧轨迹，perf/ 是交错性能测试，qa/ 为独立验收，long/ 为首轮中断的记录，continuous/ 单独存放重测。
