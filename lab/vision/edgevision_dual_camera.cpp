// ── 依赖库 ──
#include <iostream>                                                 // 使用 std::cerr 输出错误
#include <opencv2/opencv.hpp>                                       // 使用 OpenCV 采集、转换和保存图像
#include <cstdio>                                                   // 使用 std::printf 和 std::fprintf
#include <thread>                                                   // 使用 std::thread 创建线程
#include <charconv>                                                 // 读取预览帧率参数
#include <chrono>                                                   // 使用 chrono 计算经过的时间
#include <atomic>                                                   // 线程共享停止标志
#include <csignal>                                                  // 接收网页启动器的退出信号
#include <string>                                                   // 保存预览图片路径
#include <string_view>                                              // 判断启动参数和相机路径
#include <vector>                                                   // 用 vector 存放检测框
#include "rknn_engine_dfl_free.h"                                   // 使用仓库已有的 RKNN 推理引擎

// ── 网页预览停止信号 ──
static_assert(std::atomic<bool>::is_always_lock_free);               // 信号处理函数只写无锁原子值
static std::atomic<bool> preview_running{true};                     // Ctrl+C → 停止两路循环

int capture_one(const char* device, bool enable_yolo = false,
                NpuCore core = NpuCore::Core0,
                const std::string& preview_directory = "",
                int preview_fps = 15) {                             // 单路流程 → 采集 → 检测 → 可选预览
    // ── 打开相机 → 设置采集格式 ──
    cv::VideoCapture camera(device, cv::CAP_V4L2);                  // 打开 device 对应的 V4L2 相机
    if (!camera.isOpened()) {                                       // 打开失败？
        std::cerr << "Failed to open " << device << '\n';           // 打印打不开的设备路径
        return 1;                                                   // 返回失败，结束这一路
    }                                                               // 打开成功 ↓ 继续配置

    camera.set(cv::CAP_PROP_FOURCC,                                 // 设置相机采集格式
               cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));        // → 选择压缩格式 MJPG
    camera.set(cv::CAP_PROP_FRAME_WIDTH, 640);                      // 请求采集宽度 640 像素
    camera.set(cv::CAP_PROP_FRAME_HEIGHT, 480);                     // 请求采集高度 480 像素
    camera.set(cv::CAP_PROP_FPS, 30);                               // 请求相机每秒输出 30 帧

    // ── 加载模型 → 选择 NPU 核 ──
    RKNNEngineDflFree engine;                                       // 创建这一路自己的推理实例
    if (enable_yolo) {                                              // 开启 YOLO？
        const char* model =                                         // 指定要加载的模型
            "/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn";  // → 板上的 YOLOv8n INT8 模型文件

        if (!engine.init(model, core)) {                            // 加载模型并使用指定的 NPU 核
            std::fprintf(stderr, "%s: failed to load RKNN model\n", device);  // 初始化失败时打印设备路径
            return 1;                                               // 返回失败，结束这一路
        }                                                           // 初始化成功 ↓

        std::printf("%s: RKNN model ready\n", device);              // 打印模型就绪
    }                                                               // 纯采集模式跳过模型加载

    // ── 初始化计数 → 开始计时 ──
    using Clock = std::chrono::steady_clock;                        // 使用单调时钟来测经过的时间

    const bool preview = !preview_directory.empty();                    // 有输出目录就持续更新网页预览
    const char* snapshot = std::string_view(device) == "/dev/video81"
        ? "cam81_live.jpg" : "cam83_live.jpg";                       // 两路分别更新自己的 JPEG
    const std::string preview_file = preview_directory + "/" + snapshot;
    const std::string temp_file = preview_file + ".tmp.jpg";        // 写完临时图后再替换网页读到的图
    cv::Mat frame;                                                  // 用 frame 接收相机图像
    int frames = 0;                                                 // 读取成功的帧数，初始为 0
    int inferred_frames = 0;                                        // 推理成功的帧数，初始为 0
    const auto start = Clock::now();                                    // 记录起点，开始计时
    auto next_preview = start;                                         // 第一张图可以立即发布
    const auto preview_interval = std::chrono::microseconds(1000000 / preview_fps);
    auto last_preview_report = start;                              // 每约 5 秒输出一次吞吐
    int previous_inferred = 0;
    int published_frames = 0;

    // ── 循环读取每一帧 ──
    while (preview ? preview_running.load(std::memory_order_relaxed)
                   : Clock::now() - start < std::chrono::seconds(5)) {  // 预览持续运行，基准跑约 5 秒
        try {                                                        // OpenCV 的 V4L2 解码异常留在本路线程
            if (!camera.read(frame) || frame.empty()) {               // 等帧 → 解码 BGR 图像
                std::fprintf(stderr, "%s: failed to read a frame\n", device);
                return 1;
            }
        } catch (const cv::Exception& error) {
            std::fprintf(stderr, "%s: OpenCV read failed: %s\n", device, error.what());
            return 1;
        }

        // ── 图像预处理 → 推理 → 推理计数 ──
        if (enable_yolo) {                                          // 开启 YOLO？否则跳到读取帧数加一
            cv::Mat resized;                                        // resized 接收调整尺寸后的图像
            cv::Mat rgb;                                            // rgb 接收转换颜色后的图像
            cv::resize(frame, resized, cv::Size(640, 640));         // 将当前图像缩放到模型输入尺寸
            cv::cvtColor(resized, rgb, cv::COLOR_BGR2RGB);          // 将通道顺序从 BGR 转为 RGB

            if (frames == 0) {                                      // 只在第一帧确认输入规格
                std::printf("YOLO input: %dx%d, channels=%d\n",     // 打印模型输入的尺寸和通道数
                            rgb.cols, rgb.rows, rgb.channels());    // → 传入实际测得的宽、高和通道数
            }                                                       // 结束首帧输入日志 ↓

            std::vector<Detection> detections;                      // 准备容器，接收本帧的检测框
            if (!engine.run_inference(rgb.data, rgb.cols, rgb.rows, detections)) {  // 交给 RKNN 推理 → 结果写入 detections
                std::fprintf(stderr, "%s: RKNN inference failed\n", device);  // 推理失败时打印相机路径
                return 1;                                           // 返回失败，结束这一路
            }                                                       // 推理成功 ↓
            ++inferred_frames;                                      // 推理帧数加一，零目标的帧也计数

            // ── 预览帧：换算坐标 → 画框 → 发布 ──
            const auto now = Clock::now();                          // 推理按原速度跑，画图单独限频
            const bool publish_preview = preview && now >= next_preview;
            if (publish_preview || (!preview && frames == 0)) {      // 预览到点发布，短测只保存首帧
                cv::Mat annotated = frame.clone();                  // 复制原图，得到用来画框的副本

                const float scale_x = static_cast<float>(frame.cols) / rgb.cols;  // 横坐标比例 = 原图宽 / 模型输入宽
                const float scale_y = static_cast<float>(frame.rows) / rgb.rows;  // 纵坐标比例 = 原图高 / 模型输入高

                if (frames == 0) {
                    std::printf("%s: YOLO detected %zu objects\n", device, detections.size());  // 首帧日志
                }

                for (const auto& detection : detections) {          // 依次处理该帧的每一个检测框
                    const cv::Point top_left(                       // 计算原图上的左上角
                        cvRound(detection.x1 * scale_x),            // → 横坐标乘横向比例并取整
                        cvRound(detection.y1 * scale_y));           // → 纵坐标乘纵向比例并取整
                    const cv::Point bottom_right(                   // 计算原图上的右下角
                        cvRound(detection.x2 * scale_x),            // → 横坐标乘横向比例并取整
                        cvRound(detection.y2 * scale_y));           // → 纵坐标乘纵向比例并取整

                    cv::rectangle(annotated, top_left, bottom_right, cv::Scalar(0, 255, 0), 2);  // 在副本上画绿色框，线宽为 2 像素

                    if (frames == 0) {                              // 首帧打印检测详情
                        std::printf("  class_id=%d, score=%.3f\n",
                                    detection.class_id, detection.score);
                    }
                }                                                   // 所有框都处理完 ↓

                if (publish_preview) {
                    if (!cv::imwrite(temp_file, annotated) ||
                        std::rename(temp_file.c_str(), preview_file.c_str()) != 0) {  // 原子替换完整 JPEG
                        std::fprintf(stderr, "%s: failed to publish JPEG\n", device);
                        return 1;
                    }
                    ++published_frames;
                    next_preview += preview_interval;               // 从上次计划时间推进，避免每轮累积误差
                    if (next_preview <= now) {
                        next_preview = now + preview_interval;      // 落后时跳过旧时隙
                    }
                } else {
                    cv::imwrite(snapshot, annotated);               // 保留原来的短测首帧输出
                }
            }                                                       // 首帧存图结束 ↓
        }                                                           // YOLO 分支结束，回到公共采集流程

        ++frames;                                                   // 有效读帧数加一
        if (preview) {
            const auto report_time = Clock::now();
            const double report_seconds =
                std::chrono::duration<double>(report_time - last_preview_report).count();
            if (report_seconds >= 5.0) {
                std::printf("%s: %.2f detection FPS, %.2f preview JPEG/s\n", device,
                            (inferred_frames - previous_inferred) / report_seconds,
                            published_frames / report_seconds);
                std::fflush(stdout);                              // 立即写出当前监测窗口
                last_preview_report = report_time;                 // 下一窗口从本次采样点起算
                previous_inferred = inferred_frames;
                published_frames = 0;
            }
        }
    }                                                               // → 回到循环开头，判断是否继续

    // ── 计算用时 → 输出每路 FPS ──
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();  // 用结束时间减开始时间，得到实际秒数
    std::printf("%s: %d frames in %.2f s, %.2f FPS\n",              // 输出这一路读取帧数、用时和采集 FPS
                device, frames, seconds, frames / seconds);         // → 采集 FPS = 读取帧数 / 秒数
    if (enable_yolo) {                                              // 开启 YOLO 时再输出检测吞吐
        std::printf("%s: %d frames inferred, %.2f detection FPS\n",  // 输出成功推理的帧数和检测 FPS
                    device, inferred_frames, inferred_frames / seconds);  // → 检测 FPS = 推理帧数 / 秒数
    }                                                               // 完成结果汇总 ↓
    return 0;                                                       // 返回 0 表示这一路正常结束
}                                                                   // 单路函数结束

int main(int argc, char* argv[]) {                                  // 程序入口 → 选择单路或双路运行模式
    // ── 解析参数 → 选择运行模式 ──
    const std::string_view mode = argc > 1 ? argv[1] : "";           // 读取模式或相机路径
    std::string preview_directory;                                  // 由本机网页启动器创建
    int preview_fps = 15;
    if (mode == "--preview") {
        if ((argc != 3 && argc != 4) || argv[2][0] == '\0') {
            std::fprintf(stderr, "Usage: %s --preview OUTPUT_DIRECTORY [FPS]\n", argv[0]);
            return 1;
        }
        if (argc == 4) {
            const std::string_view rate = argv[3];
            const auto end = rate.data() + rate.size();
            const auto parsed = std::from_chars(rate.data(), end, preview_fps);
            if (parsed.ec != std::errc{} || parsed.ptr != end || preview_fps < 1 || preview_fps > 30) {
                std::fprintf(stderr, "Preview FPS must be an integer from 1 to 30\n");
                return 1;
            }
        }
        preview_directory = argv[2];
        std::signal(SIGTERM, [](int) { preview_running.store(false, std::memory_order_relaxed); });
    }
    const bool dual_yolo = mode == "--dual-yolo" || mode == "--preview";
    if (argc > 1 && !dual_yolo) {                                    // 指定设备路径 → 跑单路
        return capture_one(argv[1], true);
    }

    // ── 双路模式 → 启动两个采集线程 ──
    int result_a = 1;                                               // 保存相机 A 的线程结果，先设为失败
    int result_b = 1;                                               // 保存相机 B 的线程结果，先设为失败

    std::thread camera_a([&result_a, dual_yolo, &preview_directory, preview_fps] {                   // 启动线程 A，引用捕获 result_a，复制开关值
        result_a = capture_one("/dev/video81", dual_yolo, NpuCore::Core0, preview_directory, preview_fps);  // → video81 使用 Core0，结束时写回 result_a
    });                                                             // 线程 A 已启动，主线程继续往下
    std::thread camera_b([&result_b, dual_yolo, &preview_directory, preview_fps] {                   // 启动线程 B，引用捕获 result_b，复制开关值
        result_b = capture_one("/dev/video83", dual_yolo, NpuCore::Core1, preview_directory, preview_fps);  // → video83 使用 Core1，结束时写回 result_b
    });                                                             // 两个线程都已启动 ↓

    // ── 等待两路结束 → 汇总退出状态 ──
    camera_a.join();                                                // 等 A 结束，再读取它写回的结果
    camera_b.join();                                                // 等 B 结束，再读取它写回的结果

    return result_a == 0 && result_b == 0 ? 0 : 1;                  // 两路都成功返回 0，否则整个程序返回 1
}                                                                   // 程序结束
