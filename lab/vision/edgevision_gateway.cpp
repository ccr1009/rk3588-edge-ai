#include <atomic>
#include "detection_broadcast.hpp"
#include <iostream>
#include <vector>
#include <queue>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <algorithm>
#include <unistd.h>
#include <pthread.h>
#include <csignal>
#include <sys/socket.h>
#include <netinet/in.h>
#include <opencv2/opencv.hpp>
#include <rknn_api.h>
#include "rknn_engine_dfl_free.h"
#include "postprocess.h"

#define PORT 9000
#define MODEL_PATH "/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn"
#define MAX_BBOXES 10

// -------------------------------------------------------------
// 1. 网络推流协议结构体 (与上位机 Python 严格对齐)
// -------------------------------------------------------------
#pragma pack(push, 1)
struct BBox {
    int32_t class_id;    // 0~79: COCO 80 类
    float   score;       // 置信度
    float   x, y, w, h;  // 还原到摄像头原始画面的像素坐标 (如 1280x720)
};

struct DetectionHeader {
    uint32_t frame_id;
    uint32_t bbox_count; // 实际检出目标数 (0 ~ MAX_BBOXES)
};

struct FrameResult {
    DetectionHeader header;         // 8 字节
    BBox boxes[MAX_BBOXES];         // 10 * 24 = 240 字节，总包长 248 字节
};
#pragma pack(pop)

// -------------------------------------------------------------
// 2. 图像帧缓冲区结构 (携带 letterbox 几何逆变换元数据)
// -------------------------------------------------------------
struct RawFrame {
    uint32_t frame_id;
    int orig_w;
    int orig_h;
    float scale;
    int pad_x;
    int pad_y;
    std::vector<uint8_t> rgb_data; // 640x640x3
};

// -------------------------------------------------------------
// 3. 全局共享资源与线程安全队列
// -------------------------------------------------------------
static_assert(std::atomic<bool>::is_always_lock_free);
static std::atomic<bool> g_running{true}, g_failed{false};
static edgevision::DetectionBroadcast g_stream;

static void fail_gateway() {
    g_failed = true;
    g_running = false;
}

// 待推理图像队列（削峰填谷）
static std::queue<RawFrame> g_raw_queue;
static pthread_mutex_t g_raw_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_raw_cond = PTHREAD_COND_INITIALIZER;

// 共享的 RKNN 模型二进制数据
static std::vector<char> g_model_data;

// -------------------------------------------------------------
// 4. 辅助函数：信号处理、模型加载与 letterbox 预处理
// -------------------------------------------------------------
void handle_signal(int sig) {
    if (sig == SIGINT || sig == SIGTERM) {
        g_running = 0;
    }
}

bool load_model_file(const char* filename) {
    FILE* fp = fopen(filename, "rb");
    if (!fp) return false;
    fseek(fp, 0, SEEK_END);
    size_t size = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    g_model_data.resize(size);
    size_t read_bytes = fread(g_model_data.data(), 1, size, fp);
    fclose(fp);
    return read_bytes == size;
}

// letterbox：等比缩放 + 灰边(114)填充，返回缩放比与坐标偏移
static void letterbox(const cv::Mat& src, cv::Mat& dst, int target_size,
                      float& scale, int& pad_x, int& pad_y) 
{
    const int w = src.cols;
    const int h = src.rows;
    scale = std::min((float)target_size / w, (float)target_size / h);
    const int nw = (int)(w * scale);
    const int nh = (int)(h * scale);

    cv::Mat resized;
    cv::resize(src, resized, cv::Size(nw, nh), 0, 0, cv::INTER_LINEAR);

    dst = cv::Mat(target_size, target_size, src.type(), cv::Scalar(114, 114, 114));
    pad_x = (target_size - nw) / 2;
    pad_y = (target_size - nh) / 2;
    resized.copyTo(dst(cv::Rect(pad_x, pad_y, nw, nh)));
}

// -------------------------------------------------------------
// 4.5 MJPEG 断帧计数（2026-11-11 加，见下方 camera_producer_thread 注释）
// -------------------------------------------------------------
// 为什么必须有：本线程的 `cap >> bgr_mat` 走的是 OpenCV 的 V4L2 后端，
// 由它内部调 cv::imdecode 解 MJPEG。驱动偶发交出 bytesused==0 的坏包时，
// OpenCV 4.5.1 的 cap_v4l.cpp 不检查长度就直接 imdecode → 抛 cv::Exception。
// 这个异常发生在 read() 内部，`if (bgr_mat.empty())` 那行根本轮不到执行，
// 于是穿出线程函数 → std::terminate → systemd 拉起一个"崩了就重启"的循环。
//
// 必须避免的写法：只 catch 不计数。那是把故障藏起来（AGENTS.md 第①条），
// 所以每次断帧都累加 g_cam_dropped 并打到 stderr（前 5 次 + 之后每 60 次）。
//
// ⚠️ 这里**没有**把断帧数塞进 248B 检测帧：那是和 Agent/上位机逐字节对齐的
//    接口契约（DETECT_PORT 协议），加字段就是改契约，所有下游要跟着改。
//    要长期观测就另开一个独立端点，别动这个结构体。
static uint64_t g_cam_dropped     = 0;
static uint64_t g_cam_reopens     = 0;
static int      g_cam_consec_fail = 0;
static const int CAM_REOPEN_AFTER = 8;   // 连续 8 帧（≈0.27s@30fps）判管道已死

// 读一帧到 dst。返回 false = 坏帧（已计数）。
// 注意：VideoCapture::read() 失败时不改输出 Mat，所以必须先 release，
// 否则上一帧会冒充新帧被继续推理/推流（表现为"画面冻结但帧率还在涨"）。
static bool cam_read(cv::VideoCapture& cap, cv::Mat& dst) {
    dst.release();
    bool ok = false;
    try {
        ok = cap.read(dst);
    } catch (const cv::Exception& e) {
        g_cam_dropped++;
        g_cam_consec_fail++;
        if (g_cam_dropped <= 5 || (g_cam_dropped % 60) == 0) {
            std::cerr << "[CamThread] [!] 断帧#" << g_cam_dropped
                      << "（重开 " << g_cam_reopens << "）: " << e.what() << "\n";
        }
        return false;
    }
    if (!ok || dst.empty()) {
        g_cam_dropped++;
        g_cam_consec_fail++;
        return false;
    }
    g_cam_consec_fail = 0;
    return true;
}

// -------------------------------------------------------------
// 5. 摄像头生产者线程（OpenCV V4L2 取流 + letterbox 预处理）
// -------------------------------------------------------------
void* camera_producer_thread(void* arg) {
    const char* dev_path = (const char*)arg;
    std::cout << "[CamThread] 正在打开摄像头: " << dev_path << " ...\n";

    cv::VideoCapture cap(dev_path, cv::CAP_V4L2);
    if (!cap.isOpened()) {
        std::cerr << "[-] [CamThread] 无法打开摄像头 " << dev_path << "，请检查设备节点！\n";
        fail_gateway();
        return nullptr;
    }

    cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
    cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
    cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
    cap.set(cv::CAP_PROP_FPS, 30); // 显式请求 30 FPS，打破 V4L2 默认 20 FPS 锁帧限制

    // 硬件级优化：关闭自动曝光优先降帧，锁定 30 FPS 恒定输出
    char dev[4096];
    if (realpath(dev_path, dev) && !strncmp(dev, "/dev/video", 10) &&
        strspn(dev + 10, "0123456789") == strlen(dev + 10)) {
        const auto cmd = std::string("v4l2-ctl -d ") + dev +
            " --set-ctrl=exposure_auto_priority=0 >/dev/null 2>&1";
        system(cmd.c_str());
    }

    // 硬件预热：丢弃前 15 帧，确保自动曝光 (AE) 充分收敛
    // ★ 这 15 帧同样在解 MJPEG，同样会抛 —— 必须用 cam_read() 而不是裸 `cap >>`。
    std::cout << "[CamThread] 摄像头已开启，正在预热 15 帧自动曝光...\n";
    cv::Mat warm_mat;
    for (int i = 0; i < 15 && g_running; ++i) {
        if (!cam_read(cap, warm_mat)) usleep(2000);
    }
    std::cout << "[CamThread] 摄像头预热完成，开始实时抓拍推流！\n";

    uint32_t frame_id = 0;
    cv::Mat bgr_mat, lb_mat, rgb_mat;
    int reopen_attempts = 0;
    while (g_running) {
        if (!cam_read(cap, bgr_mat)) {
            // 连续坏帧到阈值 → 管道已不可信，重开设备（先 release 避免独占冲突）
            if (g_cam_consec_fail >= CAM_REOPEN_AFTER) {
                if (++reopen_attempts > 3) {
                    std::cerr << "camera unavailable after 3 reopens\n";
                    fail_gateway();
                    break;
                }
                g_cam_reopens++;
                std::cerr << "[CamThread] [!] 连续 " << g_cam_consec_fail
                          << " 帧读不出，第 " << g_cam_reopens << " 次重开 " << dev_path << "\n";
                g_cam_consec_fail = 0;
                cap.release();
                cap.open(dev_path, cv::CAP_V4L2);
                if (cap.isOpened()) {
                    cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
                    cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
                    cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
                    cap.set(cv::CAP_PROP_FPS, 30);
                } else {
                    std::cerr << "[CamThread] [-] 重开失败，退避 1s\n";
                    usleep(1000000);
                }
                continue;
            }
            usleep(5000);
            continue;
        }

        reopen_attempts = 0;
        frame_id++;

        // 标准 letterbox 预处理并转换为 RGB
        float scale = 1.0f;
        int pad_x = 0, pad_y = 0;
        letterbox(bgr_mat, lb_mat, 640, scale, pad_x, pad_y);
        cv::cvtColor(lb_mat, rgb_mat, cv::COLOR_BGR2RGB);

        RawFrame raw_frame;
        raw_frame.frame_id = frame_id;
        raw_frame.orig_w   = bgr_mat.cols;
        raw_frame.orig_h   = bgr_mat.rows;
        raw_frame.scale    = scale;
        raw_frame.pad_x    = pad_x;
        raw_frame.pad_y    = pad_y;
        raw_frame.rgb_data.assign(rgb_mat.data, rgb_mat.data + (640 * 640 * 3));

        // 压入推理队列（防积压：若队列已有 2 帧积压，丢弃旧帧保持极低延迟）
        pthread_mutex_lock(&g_raw_lock);
        while (g_raw_queue.size() >= 2) {
            g_raw_queue.pop();
        }
        g_raw_queue.push(std::move(raw_frame));
        pthread_cond_signal(&g_raw_cond);
        pthread_mutex_unlock(&g_raw_lock);

        // 注意：cap >> 本身已阻塞在硬件 V4L2 帧中断上（33.3ms 天然节拍器），切勿额外 usleep 拖慢帧率
        // 原 usleep(15000) 已移除
    }

    cap.release();
    std::cout << "[CamThread] 摄像头资源已优雅释放。\n";
    return nullptr;
}

// -------------------------------------------------------------
// 6. NPU 3核并发工作线程
// -------------------------------------------------------------
void* npu_worker_thread(void* arg) {
    int core_id = *(int*)arg;
    const NpuCore core = (core_id == 0) ? NpuCore::Core0
                       : (core_id == 1) ? NpuCore::Core1 : NpuCore::Core2;

    RKNNEngineDflFree engine;
    if (!engine.init_from_memory(g_model_data.data(), g_model_data.size(), core)) {
        std::cerr << "[-] [NPU Core #" << core_id << "] 引擎初始化失败!\n";
        fail_gateway();
        return nullptr;
    }
    std::cout << "[NPU Core #" << core_id << "] 引擎就绪(物理核硬绑定)\n";
    unsigned failures = 0;
    while (g_running) {
        RawFrame frame;
        pthread_mutex_lock(&g_raw_lock);
        while (g_raw_queue.empty() && g_running)
            pthread_cond_wait(&g_raw_cond, &g_raw_lock);
        if (!g_running) { pthread_mutex_unlock(&g_raw_lock); break; }
        frame = std::move(g_raw_queue.front());
        g_raw_queue.pop();
        pthread_mutex_unlock(&g_raw_lock);

        std::vector<Detection> dets;
        auto t0 = std::chrono::steady_clock::now();
        if (!engine.run_inference(frame.rgb_data.data(), 640, 640, dets)) {
            std::cerr << "RKNN failed core=" << core_id << " frame=" << frame.frame_id
                      << " consecutive=" << ++failures << "\n";
            if (failures >= 3) fail_gateway();
            continue;  // 不把推理失败当成一帧无人
        }
        failures = 0;
        auto t1 = std::chrono::steady_clock::now();
        double latency_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

        // 构造检测结果帧并做逆变换还原原图真实像素坐标
        FrameResult res{};
        res.header.frame_id   = frame.frame_id;
        uint32_t valid_count  = std::min((uint32_t)dets.size(), (uint32_t)MAX_BBOXES);
        res.header.bbox_count = valid_count;

        for (uint32_t i = 0; i < valid_count; ++i) {
            res.boxes[i].class_id = dets[i].class_id;
            res.boxes[i].score    = dets[i].score;

            // 几何逆变换：(640坐标 - pad) / scale
            float rx1 = (dets[i].x1 - frame.pad_x) / frame.scale;
            float ry1 = (dets[i].y1 - frame.pad_y) / frame.scale;
            float rx2 = (dets[i].x2 - frame.pad_x) / frame.scale;
            float ry2 = (dets[i].y2 - frame.pad_y) / frame.scale;

            // 边缘合法性保护，防止超出 1280x720 原始画面边界
            rx1 = std::max(0.0f, std::min(rx1, (float)frame.orig_w - 1.0f));
            rx2 = std::max(0.0f, std::min(rx2, (float)frame.orig_w - 1.0f));
            ry1 = std::max(0.0f, std::min(ry1, (float)frame.orig_h - 1.0f));
            ry2 = std::max(0.0f, std::min(ry2, (float)frame.orig_h - 1.0f));

            res.boxes[i].x = rx1;
            res.boxes[i].y = ry1;
            res.boxes[i].w = rx2 - rx1;
            res.boxes[i].h = ry2 - ry1;
        }

        if (g_running && !g_stream.publish(res)) fail_gateway();

        if (frame.frame_id % 15 == 0)
            std::cout << "  [NPU Core #" << core_id << "] " << latency_ms
                      << " ms | 帧 #" << frame.frame_id << " | 检出 " << dets.size() << " 目标\n";
    }
    std::cout << "[NPU Core #" << core_id << "] 引擎已释放\n";
    return nullptr;
}

// -------------------------------------------------------------
// 8. 主程序：资源编排与生命周期管理
// -------------------------------------------------------------
int main(int argc, char* argv[]) {
    const char* dev_path = (argc > 1) ? argv[1] : "/dev/video81";

    // 屏蔽 SIGPIPE，防止客户端断开引发主程序异常闪退
    signal(SIGPIPE, SIG_IGN);

    // 注册系统退出信号，实现平滑优雅退出
    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    std::cout << "=========================================================\n";
    std::cout << " 🚀 EdgeVision 工业级边缘推理网关 V2.0 (DFL-Free + 3核硬绑定)\n";
    std::cout << " 硬件平台: Rockchip RK3588 | 模型: YOLOv8n INT8\n";
    std::cout << " 协议规格: 8字节包头 + 10x24字节BBox = 248字节定长帧\n";
    std::cout << "=========================================================\n";

    // 1. 预加载 RKNN 二进制模型到共享内存
    std::cout << "[System] 正在加载 NPU 模型: " << MODEL_PATH << " ...\n";
    if (!load_model_file(MODEL_PATH)) {
        std::cerr << "[-] 无法加载模型文件，请检查路径！\n";
        return -1;
    }
    std::cout << "[+] 模型加载成功，大小: " << g_model_data.size() / 1024 / 1024 << " MB\n";

    // 端口冲突时在加载相机、NPU 之前退出，不能让另一个监听者冒充本服务。
    if (!g_stream.start(PORT)) return 1;
    pthread_t workers[3], camera;
    int core_ids[3] = {0, 1, 2};
    int started = 0;
    for (; started < 3 && g_running; ++started) {
        int rc = pthread_create(&workers[started], nullptr, npu_worker_thread, &core_ids[started]);
        if (rc) {
            std::cerr << "worker: " << strerror(rc) << "\n";
            fail_gateway();
            break;
        }
    }
    bool camera_started = false;
    if (g_running) {
        int rc = pthread_create(&camera, nullptr, camera_producer_thread, (void*)dev_path);
        if (rc) {
            std::cerr << "camera: " << strerror(rc) << "\n";
            fail_gateway();
        } else camera_started = true;
    }
    // 信号处理器只改无锁标志。主线程持锁唤醒，避免信号打断 cond_wait 时死锁。
    while (g_running) usleep(50000);
    pthread_mutex_lock(&g_raw_lock);
    pthread_cond_broadcast(&g_raw_cond);
    pthread_mutex_unlock(&g_raw_lock);
    if (camera_started) pthread_join(camera, nullptr);
    for (int i = 0; i < started; ++i) pthread_join(workers[i], nullptr);
    if (g_failed) return 1;

    std::cout << "=========================================================\n";
    std::cout << "[System] 全链路网关安全关闭，所有硬件/显存/网络已优雅归位！\n";
    std::cout << "=========================================================\n";

    return 0;
}
