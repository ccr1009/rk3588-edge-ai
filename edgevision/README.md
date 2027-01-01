# EdgeVision · RK3588 边缘视觉推理系统

[仓库首页](../README.md) / [目录对照](../PROJECT_STRUCTURE.md) / [性能与精度记录](../docs/BENCHMARKS.md)

系统有两条独立入口。**9000 网关**从真实相机采集并推送检测框，供控制端订阅。**8090 看板**自行读取视频或相机，推理后绘制检测框和 BEV，再发布 MJPEG 与统计数据。两者占用同一摄像头时会冲突。

![车辆检测看板](../docs/images/bev_dashboard_live_720p.jpg)

## 源码导航

| 模块 | 阅读入口 |
| --- | --- |
| 模型转换 | [剪出 DFL 前输出](../models/convert/export_dflfree_onnx.py) · [量化](../models/convert/rknn_convert_v2.py) · [mAP 对照](../models/convert/eval_map.py) |
| `inference/` | [RKNN 推理与内存](inference/rknn_engine_dfl_free.cpp) · [DFL 解码和 NMS](inference/postprocess_dfl_free.cpp) |
| `media/` | [MPP 解码](media/dashboard_mpp.cpp) · [可选 RGA 预处理](media/dashboard_rga.cpp) |
| `pipeline/` | [看板入口](pipeline/edgevision_dashboard_main.cpp) · [线程与队列](pipeline/dashboard_pipeline.hpp) · [网页](web/dashboard.html) |
| `tracking/` | [车辆关联](tracking/tracker.cpp) · [运动预测](tracking/motion.cpp) · [绘制](tracking/overlay.cpp) |
| `gateway/` | [9000 推流](gateway/edgevision_gateway.cpp) · [8080 预览](gateway/edgevision_preview_real.cpp) · [双摄](gateway/edgevision_dual_camera.cpp) |
| `benchmark/` 与 `tests/` | [性能工具](benchmark/) · [回归](tests/) · [跟踪评估](../scripts/eval_tracks.py) |

## 在板端构建

从仓库根目录执行。使用板端原生 GCC、CMake、OpenCV 和 RKNN。`CROSS_COMPILE_RK3588` 是历史选项名，在本工程中选择 RKNN 后端。不要加载交叉工具链。MPP 依赖需在板上另行提供，`MPP_ROOT` 下应有 `include/` 和 `lib/`。

```bash
cmake -S edgevision -B build/vision -DCMAKE_BUILD_TYPE=Release \
  -DCROSS_COMPILE_RK3588=ON -DBUILD_TRACKING_TESTS=ON \
  -DMPP_ROOT=/root/edgevision/third_party/mpp
cmake --build build/vision --target edgevision_dashboard tracking_test threshold_test pipeline_test -- -j4
(cd build/vision && ctest --output-on-failure)
```

使用本地视频验证基础看板，先释放 8090 端口。相机模式改用 `--cam` 并指定设备路径。

```bash
build/vision/edgevision_dashboard --port 8090 --web edgevision/web/dashboard.html \
  --video data/videos/highway_traffic.mp4 --model data/models/yolov8n_dflfree_rk3588_i8.rknn
```

浏览器访问 `http://<board-ip>:8090/`。`GET /api/stats` 可检查帧号是否递增。看板默认采用串行模式，车辆跟踪默认关闭。异步、两阶段关联、MPP 和 RKNN 内存绑定属于实验配置，参见 [流水线测试](../docs/BENCHMARKS.md)、[媒体处理](../docs/tech_notes/CPP_MEDIA_PHASE3.md) 和 [NPU 内存实验](../docs/tech_notes/CPP_NPU_PHASE4.md)。单个遮挡案例不能代表整体跟踪精度。

## 实机硬件回归

以下从板端仓库根目录执行。需要系统 RKNN 运行库、OpenCV、可用相机和 LED，先确认相关服务空闲。脚本把测试程序写到 `build/board-tests/`，不会替换 systemd 服务文件。`fault` 只用于注入故障。独立网络命名空间只能隔离端口，测试仍会访问相机和闪灯。

```bash
bash scripts/build/build_board_tests.sh -DMPP_ROOT=/root/edgevision/third_party/mpp
root=$PWD
source services/edgevision.default
export EV_MODEL=/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn
export EV_WEB="$root/edgevision/web/dashboard.html"
cd build/board-tests
unshare -n bash -ec 'ip link set lo up; python3 "$1/check_gateway.py" ./gateway ./fault "$2"' bash "$root/edgevision/tests" "$GATEWAY_CAM"
unshare -n bash -ec 'ip link set lo up; python3 "$1/check_live.py" "$2"' bash "$root/edgevision/tests" "$GATEWAY_CAM"
```

已有 9000 服务时在电脑设置环境变量 `EDGEVISION_BOARD_HOST` 后可以单独运行 [PC 客户端](tests/pc_client_viewer.py)。网关和云台都使用 [共享广播实现](../common/detection_broadcast.hpp)。板端安装位置见[服务说明](../services/README.md)。
