# 8090 车辆跟踪第二阶段开发报告

2026-12-13 · 本地 `feature/cpp-mot-tracking` · 待技术审查

## 审查结论

建议保留 `--tracker byte` 实验开关。RK3588 原生构建、两阶段关联、真实收流和逐帧记录已打通。高速视频里的同号空档减少，另外两段视频没有观察到空档减少。没有人工逐车轨迹标注，不能宣称真实换号率、遮挡恢复率或 MOT 准确率改善。详见 [三组同候选对照与性能](../BENCHMARKS.md) §2.26。

## 实现范围

- 保留已有 DFL-Free 模型和原始高分路径，未增加网络。NMS 先保留高分，低分不挤掉高分。byte 自动取低阈值 L = min(0.10, H/2)，默认 H = 0.25。可用 `--low-conf-threshold` 指定 0 ≤ L < H。低分 car 若与高分检测 IoU > 0.65，继续沿用跨类去重规则过滤。仅 car 参与关联。
- [Motion](../../edgevision/tracking/motion.cpp) 分别用四个二状态恒速卡尔曼滤波器估计框中心、宽和高及其速度。使用源时间差而非机器处理时间。采用分块协方差的纯 C++ 实现，独立测试无 OpenCV、RKNN 依赖。初始位置、速度、观测噪声和过程噪声按框高缩放，未做专门标定。
- [关联](../../edgevision/tracking/associate.cpp) 按 IoU 门控，较短边做行，矩形匈牙利分配使用虚拟列表示未匹配。优先匹配尽可能多的合法边，再最大化总 IoU。未使用外观特征或重识别模型。
- [Tracker](../../edgevision/tracking/tracker.cpp) 先用高分框匹配 active/lost 预测位置（IoU ≥ 0.30），再用低分框匹配上一帧仍 active 且未匹配的车辆（IoU ≥ 0.20）。剩余高分框可确认暂定轨迹或新建轨迹。连续两次高分命中才发布 ID。低分不能建轨、确认暂定轨迹或复活 lost。失配不绘制，最后一次实测之后超过 500 ms 删除。回绕清空轨迹、运动状态与显示缓存。
- [看板](../../edgevision/pipeline/edgevision_dashboard_main.cpp) 保留默认 serial、off 与原 greedy。byte 的低分匹配在视频标为 `low`，同一 ID 与颜色进入有效 BEV 投影。原 `dets`、`objects_total`、`objects_3d` 仍只统计高分检测，`active_tracks` 包括低分续轨，另增 `low_matches` 和 `low_tracks`。因此画面中确认数可多于高分框数。网页检测表仍显示高分目标。标签保持原有采样和平滑，跨高低分状态立即刷新，精确分数以日志为准。
- `--track-log` 只允许跟踪开启时使用，独占创建 JSONL。候选框是裁剪后的显示画布坐标。每帧记录 frame_id、epoch、seq、t_ms、阈值、耗时、car 框与分数、匹配阶段和可空 ID。排序前序列化，随原有有界队列交给发布线程写。写入慢会阻塞上游，写入或刷新异常返回失败。日志会持续增长，长时间运行请设置帧数上限并预留空间。未启用该参数时不生成该日志。

## 板端复现

使用工程的板端临时副本，依赖与数据准备见 [第一阶段](CPP_MOT_PHASE1.md)。以下命令在工程根目录、确认板端空闲后执行。使用独立网络命名空间，测试端口 18090，不修改 systemd。脚本名和端口可与服务部署路径分离。

```bash
cmake -S edgevision -B build -DCMAKE_BUILD_TYPE=Release -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON
cmake --build build --target edgevision_dashboard tracking_test threshold_test pipeline_test -j4
(cd build && ctest --output-on-failure)
unshare -n bash
set -e
ip link set lo up
mkdir results
common=(--port 18090 --video data/videos/highway_traffic.mp4 --pipeline async --width 1920 --height 1080 --quality 92)
for mode in off greedy high byte; do
  opts=(--tracker "$mode")
  if [ "$mode" = high ]; then opts=(--tracker byte --byte-high-only); fi
  if [ "$mode" = greedy ]; then opts+=(--low-conf-threshold 0.10); fi
  if [ "$mode" != off ]; then opts+=(--track-log "results/$mode.tracks"); fi
  taskset -c 4-7 ./build/edgevision_dashboard "${common[@]}" "${opts[@]}" --max-frames 535 --metrics-log "results/$mode.jsonl"
done
python3 scripts/eval_tracks.py --frames 267 results/{greedy,high,byte}.tracks
python3 scripts/eval_tracks.py results/{greedy,high,byte}.tracks
for pair in '1 off greedy byte' '2 greedy byte off' '3 byte off greedy'; do
  read -r round modes <<< "$pair"
  for mode in $modes; do
    taskset -c 4-7 ./build/edgevision_dashboard "${common[@]}" --tracker "$mode" --max-frames 1600 --metrics-log "results/$mode$round.jsonl"
  done
done
python3 scripts/soak_dashboard_pipeline.py results/long --tracker byte --seconds 1800
exit
```

`--byte-high-only` 保留相同低分候选和预测，禁用低分续轨，供消融测试。greedy 仅在同候选质量对照时额外收集低分。独立测速保持各模式的正常配置。两个额外视频用 1280×720 q80、`--no-pace`，按源时间关联并取一圈，未纳入吞吐比较。

## 质量评估边界与审查重点

[eval_tracks.py](../../scripts/eval_tracks.py) 无标注时仅检查时序、ID 唯一性、低分续轨条件、归一到相同候选的对照和同号空档。空档只算同一段中相同 ID 再出现前的缺帧。丢失后换成新号或永久消失不会在该指标里计入，空档减少不能证明车辆身份一定正确。低分误匹配可能延长错误 ID，尤其是在多车交会和视角变化时。

可选人工标注采用逐帧 JSONL，`frame_id` 从 1 开始，`cars` 中每辆可见车有整数 `id` 与输出画布像素坐标 `box=[x1,y1,x2,y2]`。完全遮挡的 ID 列在 `occluded`。可在有 SciPy 的电脑上执行 `python scripts/eval_tracks.py --gt annotations.jsonl results/{greedy,high,byte}.tracks`。按 IoU ≥ 0.5 一对一关联，有效匹配间隔 ≤ 1 秒的 ID 改变算一次本地换号。遮挡前紧邻帧有匹配，遮挡后首个可见帧同号才算恢复。没有机会则返回 null。测试夹具仅测评估逻辑。

下一项审查应优先核对第 157～172 帧右侧画面的 #30 和第 193～206 帧的 #29 空档。不同算法各自编号，不能按数值跨模式认车。待获得独立人工标注再评估换号与覆盖率。未改动 8080、9000、Agent、语音或云台服务，未实测摄像头与其他服务并发。

本机 `_test_results/byte_20261213/` 保留本轮开始前的备份、候选与最终代码包、板端命令、三种测试日志、帧级核验、原始 MJPEG 和演示视频。视频从板端实际返回的 JPEG 转码，取完整首圈 267 帧，按源帧率 30 FPS 播放。对照左侧来自上一阶段同条件 greedy 收流，右侧为本轮 byte，同帧对齐。下半部分为同位置原尺寸裁剪。
