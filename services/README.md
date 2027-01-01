# RK3588 服务配置

仓库位置改变后，板端仍使用原有安装路径。`*.service` 对应 `/etc/systemd/system/`，`*.default` 对应 `/etc/default/` 下去掉扩展名的文件。配置中的 `ExecStart`、`WorkingDirectory` 和 `EnvironmentFile` 是运行时依据。不要把本目录整包复制到单个系统目录。

| 服务 | 用途 | 注意事项 |
| --- | --- | --- |
| [edgevision](edgevision.service) | TCP 9000 检测框 | [相机路径](edgevision.default)，与语音网关互斥 |
| [edgevision-preview](edgevision-preview.service) | 8080 预览 | 独占选定摄像头 |
| [edgevision-dashboard](edgevision-dashboard.service) · [摄像头模式](edgevision-dashboard-cam.service) | 8090 视频或相机看板 | 两种模式共用端口 |
| [edgevision-patrol](edgevision-patrol.service) | 状态机和告警灯 | 启动前检查视觉依赖 |
| [gimbal-bridge](gimbal-bridge.service) · [gimbal-tracker](gimbal-tracker.service) | ESP32 桥接和追踪 | 检查 USB、摄像头及端口占用 |
| [voice-gateway](voice-gateway.service) · [tts-daemon](tts-daemon.service) | 语音交互、合成 | 麦克风互斥，检查音频路由 |

## 源码与已安装程序

- 视觉引擎源码在 [edgevision](../edgevision/)，已安装的看板仍从 `/root/edgevision/deploy/cpp/build_release/` 启动。新看板优先读取 `edgevision/web/dashboard.html`，可用 `EV_WEB` 或 `--web` 指定网页，旧安装目录保留回退。
- `scripts/build/build_w4_gateway.sh`、`scripts/build/build_preview.sh` 和云台 `host/build_preview.sh` 面向原有板端副本。它们继续读取板上的 `deploy/cpp/src/` 和 `include/`。完整新工作树的隔离构建用 [build_board_tests.sh](../scripts/build/build_board_tests.sh)。
- 旧安装布局中 `edgevision/inference/` 的实现对应 `deploy/cpp/src/`，头文件、`edgevision/pipeline/bev_projector.hpp` 和 `common/detection_broadcast.hpp` 对应 `deploy/cpp/include/`。网关和预览在 `/root/lab/` 的文件名仍有 `w4_` 前缀。
- [deploy.sh](../scripts/build/deploy.sh) 仅处理 Agent 和语音网关。手动更新巡检和 8088 时记得同步 `common/led_control.hpp`。云台桥接和追踪主机程序沿用 `/root/esp32_gimbal/` 与 `/root/lab/`。

## 已安装设备的排查入口

以下只查看状态。先确认实际设备路径，再判断相机占用。8088 RPC 由单独的控制进程提供，8081 属于独立双目工程。

```bash
systemctl status edgevision edgevision-preview edgevision-dashboard edgevision-dashboard-cam \
  edgevision-patrol voice-gateway tts-daemon gimbal-bridge gimbal-tracker
journalctl -u edgevision -n 50 --no-pager
ls -l /dev/v4l/by-path/ /dev/snd/by-path/
source /etc/default/edgevision
fuser -v "$GATEWAY_CAM"
```

加载 RKLLM 遇到 `errno 14` 时，先查看已有实例和 NPU 地址空间占用，见 [诊断脚本](../tools/npu_doctor.sh)。启停语音网关前检查 `Conflicts=`，避免意外停掉正在供帧的服务。
