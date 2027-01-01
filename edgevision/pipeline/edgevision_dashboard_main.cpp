// ============================================================================
//  edgevision_dashboard_main.cpp —— 车载道路实景 + 3D 感知 + BEV 雷达 实时看板
//
//  2026-10-26 新增。与 edgevision_pro_main.cpp（单张 jpg 离线出图）互补：
//  本程序是**连续视频流**版本，把板端 C++ 全链路直接变成 PC 浏览器可看的看板。
//
//  真实链路（每一帧都是真的，无任何仿真/补框/硬编码偏移）：
//    1. 默认 OpenCV 读 MP4。编译可选 MPP H.264 解码、RGA 转换和缩放。
//    2. cv::resize 到推流分辨率（默认 1280x720）
//    3. letterbox 640x640（灰边 114，与 eval_dump.cpp / edgevision_pro 口径一致）
//    4. RKNN NPU 推理（YOLOv8n DFL-Free INT8，真实模型）
//    5. 检测框还原 → 跨类别 IoU 去重 → BEV 地面投影 → 3D 线框 + BEV 雷达
//    6. cv::imencode JPEG → MJPEG over HTTP 推流 + /api/stats 结构化遥测
//
//  明确的**未实现**（不许对外宣传，见根 AGENTS.md）：
//    - H.265 硬件解码
//    - DMA-BUF 零拷贝：每帧都有 CPU 内存拷贝
//    - RTSP：只支持本地文件循环
//
//  用法:
//    edgevision_dashboard                          # 默认 8090 端口 + 默认视频
//    edgevision_dashboard --video x.mp4 --port 8090
//    edgevision_dashboard --width 960 --height 540 --quality 75
//    edgevision_dashboard --pipeline async --tracker byte --track-log cars.jsonl
//  环境变量: EV_MODEL / EV_VIDEO / EV_WEB
// ============================================================================

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <optional>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include <opencv2/core.hpp>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>

#include "bev_projector.hpp"
#include "dashboard_pipeline.hpp"
#include "dashboard_media.hpp"
#include "bev_render.hpp"
#include "tracking/overlay.hpp"
#include "tracking/tracker.hpp"
#include <stdexcept>
#include "rknn_engine_dfl_free.h"

using namespace edgevision;

// ===========================================================================
//  全局状态
// ===========================================================================
static std::atomic<bool> g_running{true};
static int g_listen_fd = -1;

// 一帧的"成品"：给所有 HTTP 客户端共享的最新帧
struct FrameSlot {
    std::mutex mtx;
    std::condition_variable cv;
    std::vector<uint8_t> jpeg;   // 已编码好的整帧图（含 3D 框 + BEV 雷达 + HUD）
    std::string stats_json;      // /api/stats 的完整 JSON 文本
    uint64_t seq = 0;            // 每产出一帧 +1，客户端靠它判断"有没有新帧"
    bool stopped = false;
};
static FrameSlot g_slot;

static std::string g_index_html;                              // 网页（启动时读一次）
static std::string g_index_mime = "text/html; charset=utf-8";

// ===========================================================================
//  小工具
// ===========================================================================
static double now_ms() {
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

static std::string json_escape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (char c : s) {
        if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back(c); }
        else if ((unsigned char)c < 0x20) o.push_back(' ');
        else o.push_back(c);
    }
    return o;
}

static bool read_file(const std::string& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamsize sz = f.tellg();
    if (sz <= 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize((size_t)sz);
    f.read(&out[0], sz);
    return f.good();
}

static bool send_all(int fd, const void* data, size_t len) {
    const char* p = (const char*)data;
    size_t off = 0;
    while (off < len) {
        ssize_t n = ::send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n <= 0) {
            if (n < 0 && (errno == EINTR || errno == EAGAIN || errno == EWOULDBLOCK)) continue;
            return false;   // 对端断开 -> 结束该连接
        }
        off += (size_t)n;
    }
    return true;
}

// ===========================================================================
//  HTTP 响应
// ===========================================================================
static std::string http_head(const char* status, const char* ctype, size_t len,
                             const char* extra = "") {
    char buf[512];
    snprintf(buf, sizeof(buf),
             "HTTP/1.1 %s\r\n"
             "Content-Type: %s\r\n"
             "Content-Length: %zu\r\n"
             "Cache-Control: no-store, no-cache, must-revalidate\r\n"
             "Access-Control-Allow-Origin: *\r\n"
             "%s"
             "Connection: close\r\n"
             "\r\n",
             status, ctype, len, extra);
    return std::string(buf);
}

static void send_plain(int fd, const char* status, const char* ctype, const std::string& body) {
    std::string h = http_head(status, ctype, body.size());
    send_all(fd, h.data(), h.size());
    send_all(fd, body.data(), body.size());
}

static void serve_index(int fd) {
    if (g_index_html.empty()) {
        std::string body =
            "<!doctype html><html><head><meta charset=\"utf-8\"><title>EdgeVision</title></head>"
            "<body style=\"background:#0b1120;color:#e2e8f0;font-family:sans-serif;padding:40px\">"
            "<h2>dashboard.html 未找到</h2>"
            "<p>推流服务本身正常，可直接看原始画面："
            "<a style=\"color:#22d3ee\" href=\"/stream\">/stream</a> ，遥测："
            "<a style=\"color:#22d3ee\" href=\"/api/stats\">/api/stats</a></p>"
            "</body></html>";
        send_plain(fd, "200 OK", "text/html; charset=utf-8", body);
        return;
    }
    std::string h = http_head("200 OK", g_index_mime.c_str(), g_index_html.size());
    send_all(fd, h.data(), h.size());
    send_all(fd, g_index_html.data(), g_index_html.size());
}

static void serve_stats(int fd) {
    std::string body;
    {
        std::lock_guard<std::mutex> lk(g_slot.mtx);
        body = g_slot.stats_json;
    }
    if (body.empty()) {
        send_plain(fd, "503 Service Unavailable", "application/json",
                   "{\"error\":\"no frame yet\"}");
        return;
    }
    std::string h = http_head("200 OK", "application/json; charset=utf-8", body.size());
    send_all(fd, h.data(), h.size());
    send_all(fd, body.data(), body.size());
}

static void serve_snapshot(int fd) {
    std::vector<uint8_t> jpeg;
    {
        std::lock_guard<std::mutex> lk(g_slot.mtx);
        jpeg = g_slot.jpeg;
    }
    if (jpeg.empty()) {
        send_plain(fd, "503 Service Unavailable", "text/plain", "no frame yet");
        return;
    }
    std::string h = http_head("200 OK", "image/jpeg", jpeg.size());
    send_all(fd, h.data(), h.size());
    send_all(fd, jpeg.data(), jpeg.size());
}

// MJPEG 推流：只在有新帧（seq 变化）时发一帧
static void serve_stream(int fd) {
    static const char* kHdr =
        "HTTP/1.1 200 OK\r\n"
        "Content-Type: multipart/x-mixed-replace; boundary=frame\r\n"
        "Cache-Control: no-store, no-cache, must-revalidate\r\n"
        "Pragma: no-cache\r\n"
        "Access-Control-Allow-Origin: *\r\n"
        "Connection: close\r\n"
        "\r\n";
    if (!send_all(fd, kHdr, strlen(kHdr))) return;

    uint64_t last_seq = 0;
    while (g_running.load(std::memory_order_relaxed)) {
        std::vector<uint8_t> jpeg;
        uint64_t seq = 0;
        {
            std::unique_lock<std::mutex> lk(g_slot.mtx);
            g_slot.cv.wait_for(lk, std::chrono::milliseconds(500), [&] {
                return g_slot.seq != last_seq || g_slot.stopped;
            });
            if (g_slot.stopped) return;
            if (g_slot.seq == last_seq) continue;   // 500ms 无新帧，回头再等（顺便检查 g_running）
            jpeg = g_slot.jpeg;                     // 拷贝最新帧：客户端慢时自动丢中间帧
            seq = g_slot.seq;
        }
        last_seq = seq;
        if (jpeg.empty()) continue;

        char part[192];
        int n = snprintf(part, sizeof(part),
                         "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n"
                         "X-Frame-Id: %llu\r\n\r\n",
                         jpeg.size(), (unsigned long long)seq);
        if (!send_all(fd, part, (size_t)n)) return;
        if (!send_all(fd, jpeg.data(), jpeg.size())) return;
        if (!send_all(fd, "\r\n", 2)) return;
    }
}

// ===========================================================================
//  单连接处理（独立线程，避免 /stream 长连接堵住 /api/stats）
// ===========================================================================
struct ConnArg { int fd; };

static void* conn_thread(void* p) {
    ConnArg* a = (ConnArg*)p;
    int fd = a->fd;
    delete a;

    char req[2048];
    ssize_t n = ::recv(fd, req, sizeof(req) - 1, 0);
    if (n <= 0) { ::close(fd); return nullptr; }
    req[n] = '\0';

    char method[8] = {0}, path[1024] = {0};
    if (sscanf(req, "%7s %1023s", method, path) != 2) {
        ::close(fd);
        return nullptr;
    }
    char* q = strchr(path, '?');
    if (q) *q = '\0';   // 去掉 query string

    if (strcmp(method, "GET") != 0 && strcmp(method, "HEAD") != 0) {
        send_plain(fd, "405 Method Not Allowed", "text/plain", "method not allowed");
    } else if (strcmp(path, "/") == 0 || strcmp(path, "/index.html") == 0) {
        serve_index(fd);
    } else if (strcmp(path, "/api/stats") == 0) {
        serve_stats(fd);
    } else if (strcmp(path, "/snapshot") == 0) {
        serve_snapshot(fd);
    } else if (strcmp(path, "/stream") == 0) {
        serve_stream(fd);   // 长连接
    } else if (strcmp(path, "/favicon.ico") == 0) {
        const char* h = "HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n";
        send_all(fd, h, strlen(h));
    } else {
        send_plain(fd, "404 Not Found", "text/plain", "not found");
    }
    ::close(fd);
    return nullptr;
}

static void http_server_thread() {
    while (g_running.load()) {
        sockaddr_in cli{};
        socklen_t clen = sizeof(cli);
        int fd = ::accept(g_listen_fd, (sockaddr*)&cli, &clen);
        if (fd < 0) {
            if (!g_running.load()) break;
            if (errno == EINTR) continue;
            break;
        }
        // 客户端长期收不动就断开，避免线程永久卡在 send 上
        timeval tv{5, 0};
        setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        ConnArg* a = new ConnArg{fd};
        pthread_t th;
        if (pthread_create(&th, nullptr, conn_thread, a) == 0) {
            pthread_detach(th);
        } else {
            delete a;
            ::close(fd);
        }
    }
}

// ===========================================================================
//  信号：优雅退出
// ===========================================================================
// 信号可能落在正持锁的任意线程。只设标志，唤醒与 socket 收尾交给主线程。
static_assert(std::atomic<bool>::is_always_lock_free);
static void on_signal(int) {
    g_running.store(false, std::memory_order_relaxed);
}

// ===========================================================================
//  检测后处理
// ===========================================================================
static float bbox_iou(const Detection& a, const Detection& b) {
    float x1 = std::max(a.x1, b.x1), y1 = std::max(a.y1, b.y1);
    float x2 = std::min(a.x2, b.x2), y2 = std::min(a.y2, b.y2);
    float w = std::max(0.0f, x2 - x1), h = std::max(0.0f, y2 - y1);
    float inter = w * h;
    float ua = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1) - inter;
    return (ua > 1e-6f) ? (inter / ua) : 0.0f;
}

// 跨类别去重：模型自带 NMS 是 class-aware（不同类别互不去重），实测同一辆车会被
// 同时判成 truck / bus / car 三个框（bbox 几乎重合），画出来是"一辆车三种颜色"。
// 这里补一遍跨类别贪心去重，保留分数最高的，并如实统计丢弃数（不隐藏）。
static std::vector<Detection> dedup_cross_class(const std::vector<Detection>& in,
                                                float iou_thr, int* dropped) {
    std::vector<Detection> sorted = in;
    std::sort(sorted.begin(), sorted.end(),
              [](const Detection& a, const Detection& b) { return a.score > b.score; });
    std::vector<Detection> keep;
    keep.reserve(sorted.size());
    for (const auto& d : sorted) {
        bool suppressed = false;
        for (const auto& k : keep) {
            if (bbox_iou(d, k) > iou_thr) { suppressed = true; break; }
        }
        if (suppressed) ++(*dropped);
        else keep.push_back(d);
    }
    return keep;
}

// COCO 前 9 类（BEV 尺寸先验只认这几类的名字）
static std::string cls_name(int id) {
    static const char* names[] = {"person", "bicycle", "car", "motorcycle", "airplane",
                                  "bus", "train", "truck", "boat"};
    if (id >= 0 && id <= 8) return names[id];
    return "cls" + std::to_string(id);
}

static bool is_traffic_class(int id) {
    return (id == 0 || id == 1 || id == 2 || id == 3 || id == 5 || id == 7);
}

// ===========================================================================
//  参数
// ===========================================================================
struct Args {
    int port = 8090;
    int out_w = 1280;
    int out_h = 720;
    int quality = 80;
    bool pace = true;
    bool async = false;
    bool mpp = false, rga = false;
    bool center = false;
    std::string io_name = "float", core_name = "auto";
    NpuIo io = NpuIo::Float;
    NpuCore core = NpuCore::Auto;
    const char* prep_name() const { return rga ? "rga" : center ? "center" : "cpu"; }
    std::string metrics_log;
    std::string tracker = "off";
    std::string track_log;
    bool high_only = false;
    double source_fps = 0;
    dflfree::Thresholds thresholds;
    uint64_t max_frames = 0;  // 未指定时循环播放
    std::string video;
    std::string model;
    std::string web;
};

static void usage(const char* prog) {
    printf("用法: %s [选项]\n", prog);
    printf("  --port N         HTTP 端口（默认 8090）\n");
    printf("  --video PATH     视频文件或摄像头设备路径 (如 /dev/video83 或 data/videos/highway_traffic.mp4)\n");
    printf("  --cam DEV        摄像头设备节点别名 (等价于 --video /dev/videoXX)\n");
    printf("  --model PATH     RKNN 模型（默认 data/models/yolov8n_dflfree_rk3588_i8.rknn）\n");
    printf("  --web PATH       网页文件（默认 edgevision/web/dashboard.html）\n");
    printf("  --width N        推流宽度（默认 1280）\n");
    printf("  --height N       推流高度（默认 720）\n");
    printf("  --quality N      JPEG 质量 1-100（默认 80）\n");
    printf("  --conf-threshold H      检测置信度下限 [0,1]（默认 0.25）\n");
    printf("  --nms-threshold I       同类 NMS IoU [0,1]（默认 0.45）\n");
    printf("  --low-conf-threshold L  收集 [L,H) 候选，byte 默认 L=min(0.10,H/2)\n");
    printf("  --decoder MODE   opencv（默认）/ mpp（本地 H.264 MP4，需 DASHBOARD_MPP）\n");
    printf("  --npu-io MODE     float（默认）/ prealloc / int8 / dma（实验）\n");
    printf("  --npu-core CORE   auto（默认）/ 0 / 1 / 2 / all（单上下文三核）\n");
    printf("  --preprocess MODE cpu（默认）/ center（奇数整数倍缩小）/ rga（实验，需 DASHBOARD_RGA）\n");
    printf("  --pipeline MODE  serial（默认）或 async（读帧预处理 / 推理绘制 / JPEG 发布）\n");
    printf("  --metrics-log F  逐帧记录发布指标 JSONL（仅新文件，默认关闭）\n");
    printf("  --tracker MODE   off（默认）/ greedy / byte（仅 car）\n");
    printf("  --byte-high-only 禁用 byte 低分续轨，用于对照测试\n");
    printf("  --track-log F    逐帧记录 car 候选与关联结果 JSONL（仅新文件）\n");
    printf("  --source-fps F   指定视频文件的源帧率，默认读取元数据\n");
    printf("  --max-frames N          发布 N 帧后退出（正整数，默认不限）\n");
    printf("  --no-pace        不按源视频帧率节流，能跑多快跑多快\n");
}

// ===========================================================================
//  一帧的绘制结果（bbox 与 3D 投影结果绑在一起，方便按距离排序后仍能画）
// ===========================================================================
using tracking::DrawItem;

// 两次线程交接都移动同一帧。图像由本帧独占，跨线程只传值和已序列化的检测结果。
struct DashboardFrame {
    DashboardFrame() = default;
    DashboardFrame(DashboardFrame&&) = default;
    DashboardFrame& operator=(DashboardFrame&&) = default;
    uint64_t id = 0, seq = 0;
    int loop = 0, pad_x = 0, pad_y = 0;
    float scale = 1;
    cv::Mat canvas, rgb;
    double start = 0, ready = 0, rendered = 0;
    double mpp_read_ms = 0, canvas_ms = 0, rga_rgb_ms = 0;
    double capture_ms = 0, preprocess_ms = 0, postprocess_ms = 0, input_wait_ms = 0;
    double run_ms = 0, npu_ms = 0, decode_ms = 0, draw_ms = 0, copy_ms = 0;
    size_t objects = 0;
    int objects_3d = 0, dropped = 0;
    std::string json_tail, track_record;
};

// 在排序前写入所有候选（包括未续轨的低分框）。发布线程只写入序列化后的值。
static std::string track_record(const Args& args, const DashboardFrame& frame,
        uint64_t t_ms, uint64_t epoch, const std::vector<DrawItem>& items,
        bool degraded, double track_ms) {
    std::string out = cv::format(
        "{\"frame_id\":%llu,\"epoch\":%llu,\"seq\":%llu,\"t_ms\":%llu,"
        "\"tracker\":\"%s\",\"high\":%.9g,\"low\":%.9g,\"use_low\":%s,"
        "\"reset\":%s,\"track_ms\":%.6f,\"cars\":[",
        (unsigned long long)frame.id, (unsigned long long)epoch, (unsigned long long)frame.seq,
        (unsigned long long)t_ms, args.tracker.c_str(), args.thresholds.confidence,
        args.thresholds.low_confidence, args.tracker == "byte" && !args.high_only ? "true" : "false",
        degraded ? "true" : "false", track_ms);
    bool first = true;
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& it = items[i];
        if (it.cls != "car") continue;
        const char* stage = degraded ? "reset" : it.track ? (it.low ? "low" : "high")
                                             : (it.low ? "unused" : "created");
        out += cv::format("%s{\"index\":%zu,\"box\":[%.9g,%.9g,%.9g,%.9g],"
                          "\"score\":%.9g,\"stage\":\"%s\",\"id\":",
                          first ? "" : ",", i, it.x1, it.y1, it.x2, it.y2, it.score, stage);
        out += it.track ? std::to_string(it.track->id) : "null";
        out += "}";
        first = false;
    }
    return out + "]}";
}

// ===========================================================================
//  主程序
// ===========================================================================
int main(int argc, char** argv) {
    Args args;
    const char* env_model = std::getenv("EV_MODEL");
    const char* env_video = std::getenv("EV_VIDEO");
    const char* env_web = std::getenv("EV_WEB");
    args.model = env_model ? env_model : "data/models/yolov8n_dflfree_rk3588_i8.rknn";
    args.video = env_video ? env_video : "data/videos/highway_traffic.mp4";
    args.web = env_web ? env_web : "edgevision/web/dashboard.html";
    // 已安装的 systemd 服务仍以旧目录作为工作树。
    if (!env_web && access(args.web.c_str(), R_OK) != 0 &&
        access("deploy/cpp/web/dashboard.html", R_OK) == 0) {
        args.web = "deploy/cpp/web/dashboard.html";
    }

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto next = [&](const char* name) -> std::string {
            if (i + 1 >= argc) {
                fprintf(stderr, "[FAIL] %s 需要参数\n", name);
                exit(1);
            }
            return argv[++i];
        };
        if (a == "--port") args.port = std::atoi(next("--port").c_str());
        else if (a == "--video") args.video = next("--video");
        else if (a == "--cam") args.video = next("--cam");
        else if (a == "--model") args.model = next("--model");
        else if (a == "--web") args.web = next("--web");
        else if (a == "--width") args.out_w = std::atoi(next("--width").c_str());
        else if (a == "--height") args.out_h = std::atoi(next("--height").c_str());
        else if (a == "--quality") args.quality = std::atoi(next("--quality").c_str());
        else if (a == "--conf-threshold" || a == "--nms-threshold" || a == "--low-conf-threshold") {
            const auto s = next(a.c_str());
            char* end = nullptr;
            errno = 0;
            const double v = std::strtod(s.c_str(), &end);
            if (errno || end == s.c_str() || *end || !std::isfinite(v) || v < 0 || v > 1) {
                fprintf(stderr, "[FAIL] %s 需要 [0,1] 内的有限数值\n", a.c_str());
                return 1;
            }
            if (a == "--conf-threshold") args.thresholds.confidence = static_cast<float>(v);
            else if (a == "--nms-threshold") args.thresholds.nms_iou = static_cast<float>(v);
            else {
                args.thresholds.collect_low = true;
                args.thresholds.low_confidence = static_cast<float>(v);
            }
        }
        else if (a == "--npu-io") {
            args.io_name = next("--npu-io");
            if (args.io_name == "float") args.io = NpuIo::Float;
            else if (args.io_name == "prealloc") args.io = NpuIo::Prealloc;
            else if (args.io_name == "int8") args.io = NpuIo::Int8;
            else if (args.io_name == "dma") args.io = NpuIo::Dma;
            else { fprintf(stderr, "[FAIL] invalid --npu-io\n"); return 1; }
        }
        else if (a == "--npu-core") {
            args.core_name = next("--npu-core");
            if (args.core_name == "auto") args.core = NpuCore::Auto;
            else if (args.core_name == "0") args.core = NpuCore::Core0;
            else if (args.core_name == "1") args.core = NpuCore::Core1;
            else if (args.core_name == "2") args.core = NpuCore::Core2;
            else if (args.core_name == "all") args.core = NpuCore::All;
            else { fprintf(stderr, "[FAIL] invalid --npu-core\n"); return 1; }
        }
        else if (a == "--decoder") {
            const auto mode = next("--decoder");
            if (mode != "opencv" && mode != "mpp") {
                fprintf(stderr, "[FAIL] --decoder 只支持 opencv / mpp\n");
                return 1;
            }
            args.mpp = mode == "mpp";
        }
        else if (a == "--preprocess") {
            const auto mode = next("--preprocess");
            if (mode != "cpu" && mode != "rga" && mode != "center") {
                fprintf(stderr, "[FAIL] --preprocess 只支持 cpu / center / rga\n");
                return 1;
            }
            args.rga = mode == "rga";
            args.center = mode == "center";
        }
        else if (a == "--pipeline") {
            const auto mode = next("--pipeline");
            if (mode != "serial" && mode != "async") {
                fprintf(stderr, "[FAIL] --pipeline 只支持 serial / async\n");
                return 1;
            }
            args.async = mode == "async";
        }
        else if (a == "--metrics-log") {
            args.metrics_log = next("--metrics-log");
            if (args.metrics_log.empty()) return 1;
        }
        else if (a == "--track-log") {
            args.track_log = next("--track-log");
            if (args.track_log.empty()) return 1;
        }
        else if (a == "--byte-high-only") args.high_only = true;
        else if (a == "--tracker") {
            const auto mode = next("--tracker");
            if (mode != "off" && mode != "greedy" && mode != "byte") {
                fprintf(stderr, "[FAIL] --tracker 只支持 off / greedy / byte\n");
                return 1;
            }
            args.tracker = mode;
        }
        else if (a == "--source-fps") {
            const auto s = next("--source-fps");
            char* end = nullptr;
            args.source_fps = std::strtod(s.c_str(), &end);
            if (*end || !(args.source_fps >= 1 && args.source_fps <= 1000)) {
                fprintf(stderr, "[FAIL] --source-fps 范围为 1 到 1000\n");
                return 1;
            }
        }
        else if (a == "--max-frames") {
            const auto s = next("--max-frames");
            const auto end = s.data() + s.size();
            auto parsed = std::from_chars(s.data(), end, args.max_frames);
            if (parsed.ec != std::errc{} || parsed.ptr != end || args.max_frames == 0) {
                fprintf(stderr, "[FAIL] --max-frames 需要正整数\n");
                return 1;
            }
        }
        else if (a == "--no-pace") args.pace = false;
        else if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
        else { fprintf(stderr, "[FAIL] 未知参数: %s\n", a.c_str()); usage(argv[0]); return 1; }
    }
    const bool tracking_on = args.tracker != "off";
    const bool byte = args.tracker == "byte";
    if ((args.high_only && !byte) || (!args.track_log.empty() && !tracking_on)) {
        fprintf(stderr, "[FAIL] --byte-high-only 需要 byte，--track-log 需要开启跟踪\n");
        return 1;
    }
    if (byte && !args.thresholds.collect_low) {
        args.thresholds.collect_low = true;
        args.thresholds.low_confidence = std::min(.10f, args.thresholds.confidence * .5f);
    }
    RKNNEngineDflFree npu;
    if (!npu.set_thresholds(args.thresholds)) {
        fprintf(stderr, "[FAIL] 低分阈值必须小于检测置信度下限\n");
        return 1;
    }
    if (args.out_w < 320 || args.out_h < 240 || args.out_w > 1920 || args.out_h > 1080) {
        fprintf(stderr, "[FAIL] 分辨率越界: %dx%d\n", args.out_w, args.out_h);
        return 1;
    }
    if (args.quality < 1 || args.quality > 100) {
        fprintf(stderr, "[FAIL] quality 越界: %d\n", args.quality);
        return 1;
    }
    if (args.port < 1024 || args.port > 65535) {
        fprintf(stderr, "[FAIL] 端口越界: %d\n", args.port);
        return 1;
    }

    printf("==================================================================\n");
    printf("EdgeVision Dashboard — 车载道路实景 + 3D 线框 + BEV 雷达 实时看板\n");
    printf("  RK3588 板端原生 C++ | YOLOv8n DFL-Free INT8 | 真实链路，无仿真数据\n");
    printf("==================================================================\n");

    // ---------------- 1. 视频源 / 摄像头 ----------------
    struct stat input_stat{};
    const bool known_source = stat(args.video.c_str(), &input_stat) == 0;
    const bool is_cam = known_source && S_ISCHR(input_stat.st_mode);
    if ((args.mpp || args.rga || args.center) &&
        (!known_source || !S_ISREG(input_stat.st_mode))) {
        fprintf(stderr, "[FAIL] 实验路径仅支持本地视频文件\n");
        return 1;
    }
#ifndef EV_DASH_MPP
    if (args.mpp) {
        fprintf(stderr, "[FAIL] 本构建未启用 DASHBOARD_MPP\n");
        return 1;
    }
#else
    std::unique_ptr<dashboard::MppVideo> mpp;
#endif
#ifndef EV_DASH_RGA
    if (args.rga) {
        fprintf(stderr, "[FAIL] 本构建未启用 DASHBOARD_RGA\n");
        return 1;
    }
#endif
    cv::VideoCapture cap;
    int src_w = 1280, src_h = 720;
    double src_fps = 30.0;
    int src_frames = 0;

    if (is_cam) {
        cap.open(args.video, cv::CAP_V4L2);
        if (!cap.isOpened()) {
            fprintf(stderr, "[FAIL] 无法打开摄像头设备: %s\n", args.video.c_str());
            return 1;
        }
        cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
        cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
        cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
        cap.set(cv::CAP_PROP_FPS, 30);

        // by-path 可能远长于固定命令缓冲区，使用解析后的 V4L2 节点。
        char dev[4096];
        if (realpath(args.video.c_str(), dev) && !strncmp(dev, "/dev/video", 10) &&
            strspn(dev + 10, "0123456789") == strlen(dev + 10)) {
            std::string cmd = std::string("v4l2-ctl -d ") + dev +
                " --set-ctrl=exposure_auto_priority=0 >/dev/null 2>&1";
            system(cmd.c_str());
        }

        // 硬件预热 15 帧确保自动曝光收敛
        // ★ 这 15 帧也在解 MJPEG，也会抛 —— 裸 cap.read() 会让 --cam 模式启动即崩
        cv::Mat warm;
        for (int i = 0; i < 15; ++i) {
            try {
                cap.read(warm);
            } catch (const cv::Exception&) {
                usleep(2000);
            }
        }
        src_w = (int)cap.get(cv::CAP_PROP_FRAME_WIDTH);
        src_h = (int)cap.get(cv::CAP_PROP_FRAME_HEIGHT);
        printf("[+] 摄像头就绪: %s\n", args.video.c_str());
        printf("    采集尺寸 %dx%d，已请求 MJPG 30 fps\n", src_w, src_h);
    } else {
#ifdef EV_DASH_MPP
        if (args.mpp) {
            try {
                mpp = std::make_unique<dashboard::MppVideo>(args.video);
            } catch (const std::exception& e) {
                fprintf(stderr, "[FAIL] MPP: %s\n", e.what());
                return 1;
            }
            src_w = mpp->width();
            src_h = mpp->height();
            src_frames = mpp->frames();
            src_fps = args.source_fps > 0 ? args.source_fps : mpp->fps();
        } else
#endif
        {
            cap.open(args.video);
            if (!cap.isOpened()) {
                fprintf(stderr, "[FAIL] 打不开视频: %s\n", args.video.c_str());
                return 1;
            }
            src_w = (int)cap.get(cv::CAP_PROP_FRAME_WIDTH);
            src_h = (int)cap.get(cv::CAP_PROP_FRAME_HEIGHT);
            src_fps = args.source_fps > 0 ? args.source_fps : cap.get(cv::CAP_PROP_FPS);
            src_frames = (int)cap.get(cv::CAP_PROP_FRAME_COUNT);
        }
        if (tracking_on && (!std::isfinite(src_fps) || src_fps <= 0)) {
            fprintf(stderr, "[FAIL] 视频无有效帧率，请指定 --source-fps\n");
            return 1;
        }
        printf("[+] 视频文件: %s\n", args.video.c_str());
        printf("    源 %dx%d @ %.1f fps, %d 帧, 循环播放\n", src_w, src_h, src_fps, src_frames);
    }

    // ---------------- 2. 加载模型 ----------------
    printf("[+] DFL-Free conf=%g nms=%g\n", args.thresholds.confidence, args.thresholds.nms_iou);
    if (args.thresholds.collect_low)
        printf("[+] low_conf=%g (NMS 后单独收集，只有 byte 可用低分续轨)\n", args.thresholds.low_confidence);
    printf("[+] npu_io=%s npu_core=%s\n", args.io_name.c_str(), args.core_name.c_str());
    if (!npu.set_io(args.io) || !npu.init(args.model, args.core)) {
        fprintf(stderr, "[FAIL] RKNN 模型加载失败: %s\n", args.model.c_str());
        return 1;
    }
    printf("[+] 模型: %s\n", args.model.c_str());

    std::unique_ptr<FILE, decltype(&std::fclose)> metrics(nullptr, &std::fclose);
    if (!args.metrics_log.empty()) {
        metrics.reset(std::fopen(args.metrics_log.c_str(), "wx"));
        if (!metrics) {
            perror("[FAIL] 无法新建指标文件");
            return 1;
        }
    }

    std::unique_ptr<FILE, decltype(&std::fclose)> track_log(nullptr, &std::fclose);
    if (!args.track_log.empty()) {
        track_log.reset(std::fopen(args.track_log.c_str(), "wx"));
        if (!track_log) {
            perror("[FAIL] 无法新建跟踪日志");
            return 1;
        }
    }

    // ---------------- 3. 网页 ----------------
    if (read_file(args.web, g_index_html)) {
        printf("[+] 网页: %s (%zu bytes)\n", args.web.c_str(), g_index_html.size());
    } else {
        printf("[WARN] 网页文件不存在/为空: %s -> 使用内置兜底页\n", args.web.c_str());
    }

    // ---------------- 4. 起 HTTP 服务 ----------------
    g_listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen_fd < 0) { perror("[FAIL] socket"); return 1; }
    int one = 1;
    setsockopt(g_listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((uint16_t)args.port);
    if (::bind(g_listen_fd, (sockaddr*)&addr, sizeof(addr)) < 0) {
        fprintf(stderr, "[FAIL] bind %d 失败 (端口被占?): %s\n", args.port, strerror(errno));
        return 1;
    }
    if (::listen(g_listen_fd, 16) < 0) { perror("[FAIL] listen"); return 1; }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa{};
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, nullptr);
    sigaction(SIGTERM, &sa, nullptr);

    constexpr int TARGET = 640;
    // 单等待位队列保证相邻三帧最多分别处于推理、排队、读帧阶段。
    // 推理完成后即释放 Mat 引用，编码线程不访问 RGB。使用全局帧号，循环时不重置。
    cv::Mat inputs[RKNNEngineDflFree::kInputSlots];
    if (args.io != NpuIo::Float) {
        for (unsigned i = 0; i < RKNNEngineDflFree::kInputSlots; ++i)
            inputs[i] = args.io == NpuIo::Dma ? cv::Mat(TARGET, TARGET, CV_8UC3, npu.input_slot(i))
                                              : cv::Mat(TARGET, TARGET, CV_8UC3);
    }

    std::thread http_thread(http_server_thread);
    printf("[+] HTTP 服务已启动: 0.0.0.0:%d\n", args.port);
    printf("    浏览器打开: http://<板子IP>:%d\n", args.port);
    printf("[+] 推流分辨率 %dx%d, JPEG 质量 %d\n", args.out_w, args.out_h, args.quality);
    printf("[+] decoder=%s preprocess=%s\n", args.mpp ? "mpp" : "opencv", args.prep_name());
    printf("[NOTICE] 未实现: 全链路零拷贝 / RTSP\n");
    printf("------------------------------------------------------------------\n");
    fflush(stdout);

    // ---------------- 5. BEV 几何参数（按推流分辨率自洽标定）----------------
    //  hfov / mount_h / pitch 是同一条标定链路的口径，换分辨率只改画布像素数，
    //  角度与安装高度不变 —— 所以 720p 与 1080p 用同一组角度参数。
    const float hfov = 72.0f;
    const float mount_h = 1.50f;
    const float pitch_deg = 3.5f;
    const float range_fwd = 60.0f;
    const float range_lat = 16.0f;
    const int radar_size = std::max(180, (int)(args.out_h * 0.34f));   // 720p -> 244
    BEVProjector bev(args.out_w, args.out_h, hfov, mount_h, pitch_deg);

    printf("[+] BEVProjector: %dx%d, hfov=%.1f° 安装高=%.2fm 俯仰=%.1f° 前向量程=%.0fm\n",
           args.out_w, args.out_h, hfov, mount_h, pitch_deg, range_fwd);
    printf("[+] BEV 雷达尺寸: %d px\n", radar_size);
    printf("------------------------------------------------------------------\n");
    fflush(stdout);

    // ---------------- 6. 三个串行或并行复用的处理阶段 ----------------
    const double frame_period_ms = (src_fps >= 1.0) ? (1000.0 / src_fps) : 33.3;
    const double t_start = now_ms();

    double next_deadline = t_start;
    uint64_t captured = 0, source_seq = 0;
    int source_loop = 0;
    cv::Mat lb_bgr;
    auto read_frame = [&](DashboardFrame& f, const std::atomic<bool>& cancelled) {
        if (args.max_frames && captured >= args.max_frames) return false;
        // 只在入口节流，避免在线程队列中囤积尚未到播放时间的帧。
        if (!is_cam && args.pace) {
            while (g_running && !cancelled) {
                const double wait = next_deadline - now_ms();
                if (wait <= 0) break;
                std::this_thread::sleep_for(std::chrono::duration<double, std::milli>(std::min(10., wait)));
            }
        }
        cv::Mat raw;
        unsigned failures = 0;
        for (;;) {
            if (!g_running || cancelled) return false;
            f.start = now_ms();
#ifdef EV_DASH_MPP
            if (mpp) {
                if (!mpp->read()) {
                    mpp->rewind();
                    if (!mpp->read()) throw std::runtime_error("MPP rewind failed");
                    ++source_loop;
                    source_seq = 0;
                }
                const double decoded = now_ms();
                f.mpp_read_ms = decoded - f.start;
#ifdef EV_DASH_RGA
                if (args.rga)
                    dashboard::rga_canvas(mpp->view(), raw, args.out_w, args.out_h);
                else
#endif
                    mpp->to_bgr(raw);
                f.canvas_ms = now_ms() - decoded;
                break;
            }
#endif
            try {
                if (cap.read(raw) && !raw.empty()) break;
            } catch (const cv::Exception& e) {
                fprintf(stderr, "[WARN] 读帧失败: %s\n", e.what());
            }
            if (is_cam) {
                if (++failures >= 30) throw std::runtime_error("连续 30 次无法读取摄像头");
                usleep(5000);
                continue;
            }
            if (!cap.set(cv::CAP_PROP_POS_FRAMES, 0) || !cap.read(raw) || raw.empty())
                throw std::runtime_error("视频回绕后仍无法读帧");
            ++source_loop;
            source_seq = 0;
            break;
        }
        f.capture_ms = now_ms() - f.start;
        f.loop = source_loop;
        f.seq = source_seq++;
        f.id = ++captured;
        if (args.io != NpuIo::Float)
            f.rgb = inputs[(f.id - 1) % RKNNEngineDflFree::kInputSlots];
        next_deadline = std::max(next_deadline + frame_period_ms, f.start);

        // ---- 6.2 预处理：缩放到推流分辨率 + letterbox 640 ----
        const auto t0 = now_ms();
        auto& resized = f.canvas;
        if (raw.cols != args.out_w || raw.rows != args.out_h) {
            cv::resize(raw, resized, cv::Size(args.out_w, args.out_h), 0, 0, cv::INTER_LINEAR);
        } else {
            resized = std::move(raw);
        }
        const float lb_scale = std::min((float)TARGET / resized.cols, (float)TARGET / resized.rows);
        const int nw = (int)(resized.cols * lb_scale);
        const int nh = (int)(resized.rows * lb_scale);
        const int pad_x = (TARGET - nw) / 2;
        const int pad_y = (TARGET - nh) / 2;
#ifdef EV_DASH_RGA
        if (args.rga) {
            const double start = now_ms();
            std::optional<dashboard::Nv12View> nv12;
#ifdef EV_DASH_MPP
            if (mpp) nv12 = mpp->view();
#endif
            dashboard::rga_letterbox(resized, f.rgb, nw, nh, pad_x, pad_y, TARGET,
                                     nv12 ? &*nv12 : nullptr);
            f.rga_rgb_ms = now_ms() - start;
        } else
#endif
        if (args.center) {
            dashboard::center_letterbox(resized, f.rgb, nw, nh, pad_x, pad_y, TARGET,
                                        args.io == NpuIo::Dma);
        } else {
            cv::Mat tmp;
            cv::resize(resized, tmp, cv::Size(nw, nh), 0, 0, cv::INTER_LINEAR);
            if (lb_bgr.rows != TARGET || lb_bgr.cols != TARGET) {
                lb_bgr = cv::Mat(TARGET, TARGET, CV_8UC3, cv::Scalar(114, 114, 114));
            } else {
                lb_bgr.setTo(cv::Scalar(114, 114, 114));
            }
            const double copy_start = now_ms();
            tmp.copyTo(lb_bgr(cv::Rect(pad_x, pad_y, nw, nh)));
            f.copy_ms = now_ms() - copy_start;
            // RKNN 要 RGB，OpenCV 给 BGR —— 在 640x640 上换通道，比在 720p 上换便宜
            cv::cvtColor(lb_bgr, f.rgb, cv::COLOR_BGR2RGB);
        }
        // 原生输入量化为 RGB - 128。翻转符号位直接写回绑定内存，不再拷贝整帧。
        if (args.io == NpuIo::Dma && !args.center) cv::bitwise_xor(f.rgb, cv::Scalar::all(128), f.rgb);
        f.pad_x = pad_x;
        f.pad_y = pad_y;
        f.scale = lb_scale;
        f.ready = now_ms();
        f.preprocess_ms = f.ready - t0;
        return true;
    };

    // 只有主线程访问 RKNN、tracker 和 overlay。回绕标记随帧走，不能在预读时提前 reset。
    tracking::Config config;
    config.high = args.thresholds.confidence;
    config.low = args.thresholds.low_confidence;
    config.byte = byte;
    tracking::Tracker tracker(config);
    tracking::Overlay overlay;
    uint64_t low_total = 0;
    int dropped_total = 0;
    auto process_frame = [&](DashboardFrame& f) {
        f.input_wait_ms = now_ms() - f.ready;
        const auto& resized = f.canvas;
        const float lb_scale = f.scale;
        const int pad_x = f.pad_x, pad_y = f.pad_y, loop_index = f.loop;
        if (tracking_on && f.seq == 0 && f.loop > 0) tracker.reset(tracker.epoch() + 1);
        // ---- 6.3 NPU 推理 ----
        double t0 = now_ms();
        std::vector<Detection> raw_dets;
        if (!npu.run_inference(f.rgb.data, TARGET, TARGET, raw_dets)) {
            throw std::runtime_error("RKNN 推理失败");
        }
        const double npu_ms = f.npu_ms = now_ms() - t0;
        const double dfl_ms = f.decode_ms = npu.last_decode_ms();
        f.run_ms = npu.last_infer_ms();
        f.rgb.release();
        low_total += npu.last_low_detections().size();

        // ---- 6.4 跨类别去重 -> 还原坐标 -> BEV 投影 ----
        t0 = now_ms();
        int dropped = 0;
        const std::vector<Detection> dets = dedup_cross_class(raw_dets, 0.65f, &dropped);
        dropped_total += dropped;

        std::vector<DrawItem> items;
        const auto& weak = npu.last_low_detections();
        items.reserve(dets.size() + weak.size());
        auto append_item = [&](const Detection& d, bool low) {
            if (!is_traffic_class(d.class_id)) return;
            // letterbox 坐标 -> 推流分辨率坐标
            float x1 = (d.x1 - pad_x) / lb_scale;
            float y1 = (d.y1 - pad_y) / lb_scale;
            float x2 = (d.x2 - pad_x) / lb_scale;
            float y2 = (d.y2 - pad_y) / lb_scale;
            x1 = std::max(0.0f, std::min(x1, (float)resized.cols - 1));
            x2 = std::max(0.0f, std::min(x2, (float)resized.cols - 1));
            y1 = std::max(0.0f, std::min(y1, (float)resized.rows - 1));
            y2 = std::max(0.0f, std::min(y2, (float)resized.rows - 1));
            if (x2 <= x1 + 2 || y2 <= y1 + 2) return;

            DrawItem it;
            it.cls = cls_name(d.class_id);
            it.score = d.score;
            it.low = low;
            it.x1 = x1;
            it.y1 = y1;
            it.x2 = x2;
            it.y2 = y2;
            it.has3d = bev.estimate_3d_box(x1, y1, x2, y2, it.cls, it.box3d);
            if (it.has3d) it.dist_m = it.box3d.distance_m;
            items.push_back(std::move(it));
        };
        for (const auto& d : dets) append_item(d, false);
        const std::size_t high_count = items.size();
        // 同类 NMS 已在 DFL-Free 完成。低分车不得重复关联高分的其他类别目标。
        if (byte || (tracking_on && !args.track_log.empty())) {
            for (const auto& d : weak) {
                if (d.class_id != 2) continue;
                if (std::any_of(dets.begin(), dets.end(), [&](const auto& h) {
                        return bbox_iou(d, h) > .65f;
                    })) continue;
                append_item(d, true);
            }
        }
        f.postprocess_ms += now_ms() - t0;
        const uint64_t seq = f.seq;
        const uint64_t current_id = f.id;
        double track_ms = 0;
        int active = 0, low_matches = 0;
        bool degraded = false;
        uint64_t t_ms = 0;
        if (tracking_on) {
            const double start = now_ms();
            t_ms = static_cast<uint64_t>(is_cam ? f.start : seq * 1000.0 / src_fps);
            std::vector<tracking::Candidate> cars;
            for (std::size_t i = 0; i < items.size(); ++i) {
                const auto& it = items[i];
                if (it.cls == "car" && (!it.low || (byte && !args.high_only)))
                    cars.push_back({i, {it.x1,it.y1,it.x2,it.y2}, it.score});
            }
            try {
                const auto matches = tracker.update(seq, t_ms, cars);
                const auto& tracks = tracker.tracks();
                for (const auto& m : matches) {
                    if (!m.id) continue;
                    auto track = std::find_if(tracks.begin(), tracks.end(),
                        [&](const auto& t) { return t.id == *m.id; });
                    if (track == tracks.end()) throw std::logic_error("unresolved track");
                    items.at(m.det_index).track = &*track;
                    if (m.stage == tracking::Stage::Low) ++low_matches;
                    ++active;
                }
            } catch (const std::exception& e) {
                fprintf(stderr, "[WARN] frame %llu tracking: %s\n",
                        (unsigned long long)current_id, e.what());
                for (auto& it : items) it.track = nullptr;
                active = low_matches = 0;
                degraded = true;
                tracker.reset(tracker.epoch() + 1);
            }
            track_ms = now_ms() - start;
            if (!args.track_log.empty())
                f.track_record = track_record(args, f, t_ms, tracker.epoch(), items, degraded, track_ms);
        }
        // 只有真实匹配的低分观测可以进入覆盖层。原高分列表、排序和 3D 统计完全隔离。
        t0 = now_ms();
        auto low_begin = items.begin() + high_count;
        items.erase(std::remove_if(low_begin, items.end(), [](const auto& it) { return !it.track; }),
                    items.end());
        // 按距离升序排（无 3D 的排最后），近距离优先绘制
        std::sort(items.begin(), items.begin() + high_count, [](const DrawItem& a, const DrawItem& b) {
            if (a.has3d != b.has3d) return a.has3d;
            return a.dist_m < b.dist_m;
        });
        f.postprocess_ms += now_ms() - t0;   // 后处理算进 prep，口径在 HUD 上标注清楚

        // ---- 6.5 绘制：3D 框 / 2D 兜底 / BEV 雷达 / HUD ----
        t0 = now_ms();
        // 此时图像已独占，直接绘制，不再 clone 整幅 1080P 画布。
        auto& canvas = f.canvas;

        const int hud_h = 34;
        int n3d = 0;
        if (tracking_on) {
            n3d = std::count_if(items.begin(), items.begin() + high_count, [](const auto& it) { return it.has3d; });
            overlay.draw(canvas, items, bev, tracker.epoch(), t_ms, radar_size, range_fwd, range_lat);
        } else {
            std::vector<std::pair<std::string, Box3D>> bev_objects;
            for (const auto& it : items) {
                const cv::Scalar col = ev_render::class_color(it.cls);
                if (it.has3d) {
                    ev_render::draw_3d_box(canvas, it.box3d, col, 2);
                    bev_objects.push_back({it.cls, it.box3d});
                    ++n3d;
                } else {
                    ev_render::draw_2d_fallback(canvas, it.x1, it.y1, it.x2, it.y2, it.cls, it.score, col);
                }
            }

            // BEV 雷达贴右上角（HUD 条下面）
            cv::Mat radar = ev_render::render_bev_radar(radar_size, range_fwd, range_lat, bev_objects);
            ev_render::paste_radar(canvas, radar, 16, 16, hud_h + 6);
        }

        // 顶部 HUD（全部真实测量值）
        {
            cv::rectangle(canvas, cv::Rect(10, 8, canvas.cols - 20, hud_h),
                          cv::Scalar(18, 22, 26), -1);
            cv::rectangle(canvas, cv::Rect(10, 8, canvas.cols - 20, hud_h),
                          cv::Scalar(45, 65, 80), 1);
            char hud[320];
            if (!tracking_on) {
                snprintf(hud, sizeof(hud),
                     "EdgeVision Dashboard | %dx%d | NPU %.1fms + DFL %.2fms | 3D %d/%zu | frame %llu | loop %d",
                     args.out_w, args.out_h, npu_ms, dfl_ms, n3d, high_count,
                     (unsigned long long)current_id, loop_index);
            } else if (canvas.cols < 1200) {
                snprintf(hud, sizeof(hud), "MOT%s  |  %d tracks  |  frame %llu",
                         degraded ? " RESET" : "", active, (unsigned long long)current_id);
            } else {
                snprintf(hud, sizeof(hud),
                         "EdgeVision  /  %s    |    %dx%d    |    %d TRACKS    |    3D %d/%zu    |    RKNN + DFL %.1f ms    |    MOT %.2f ms    |    FRAME %llu    LOOP %d",
                         degraded ? "MOT RESET" : (byte ? "BYTE" : "MOT"), args.out_w, args.out_h, active,
                         n3d, high_count, npu_ms, track_ms, (unsigned long long)current_id, loop_index);
            }
            cv::putText(canvas, hud, cv::Point(20, 30), cv::FONT_HERSHEY_SIMPLEX, 0.46,
                        cv::Scalar(0, 255, 200), 1, cv::LINE_AA);
        }
        f.draw_ms = now_ms() - t0;
        f.objects = high_count;
        f.objects_3d = n3d;
        f.dropped = dropped_total;

        // 在下一次 tracker.update 前解析 DrawItem::track。编码线程永远不接触轨迹指针。
        auto& js = f.json_tail;
        js.reserve(160 + items.size() * 128);
        if (tracking_on) {
            js += cv::format("\"tracker\":\"%s\",\"track_ms\":%.3f,\"active_tracks\":%d,"
                             "\"tracker_reset\":%s,\"source_seq\":%llu,\"epoch\":%llu,",
                             args.tracker.c_str(), track_ms, active, degraded ? "true" : "false",
                             (unsigned long long)seq, (unsigned long long)tracker.epoch());
        }
        if (byte) {
            js += cv::format("\"low_matches\":%d,\"low_tracks\":[", low_matches);
            for (std::size_t i = high_count; i < items.size(); ++i) {
                const auto& it = items[i];
                const auto col = tracking::color_for(it);
                js += cv::format("%s{\"track_id\":%llu,\"score\":%.6f,\"color\":\"#%02x%02x%02x\"",
                    i == high_count ? "" : ",", (unsigned long long)it.track->id,
                    it.score, (unsigned)col[2], (unsigned)col[1], (unsigned)col[0]);
                if (it.has3d) js += cv::format(",\"x_m\":%.2f,\"y_m\":%.2f,\"dist_m\":%.2f",
                    it.box3d.longitudinal_m, it.box3d.lateral_m, it.dist_m);
                js += "}";
            }
            js += "],";
        }
        js += "\"dets\":[";

        int emitted = 0;
        for (const auto& it : items) {
            if (it.low || emitted >= 12) break;          // 契约：最多 12 条
            if (!it.has3d) continue;           // 只列有 3D 定位的目标
            char d[192];
            snprintf(d, sizeof(d),
                     "%s{\"cls\":\"%s\",\"score\":%.3f,\"dist_m\":%.2f,"
                     "\"x_m\":%.2f,\"y_m\":%.2f}",
                     emitted ? "," : "", it.cls.c_str(), it.score, it.dist_m,
                     it.box3d.longitudinal_m, it.box3d.lateral_m);
            js += d;
            if (tracking_on) {
                js.pop_back();
                js += ",\"track_id\":";
                js += it.track ? std::to_string(it.track->id) : "null";
                const cv::Scalar col = tracking::color_for(it);
                js += cv::format(",\"color\":\"#%02x%02x%02x\"}", (unsigned)col[2],
                                 (unsigned)col[1], (unsigned)col[0]);
            }
            ++emitted;
        }
        js += "]}";

        f.rendered = now_ms();
    };

    const std::vector<int> enc_params{cv::IMWRITE_JPEG_QUALITY, args.quality};
    std::vector<uint8_t> jpeg_buf;
    uint64_t frame_id = 0;
    int loop_index = 0;
    std::deque<double> recent;
    auto publish_frame = [&](DashboardFrame& f) {
        const double t0 = now_ms();
        if (f.id != frame_id + 1) throw std::logic_error("发布帧号不连续");
        jpeg_buf.clear();
        if (!cv::imencode(".jpg", f.canvas, jpeg_buf, enc_params) || jpeg_buf.empty())
            throw std::runtime_error("JPEG 编码失败");
        const double encoded = now_ms();
        const double enc_ms = encoded - t0;
        const double total_ms = encoded - f.start;
        const double uptime_s = (encoded - t_start) / 1000.;
        const double prep_ms = f.preprocess_ms + f.postprocess_ms;
        const double queue_ms = f.input_wait_ms + (t0 - f.rendered);
        // 并行吞吐不等于单帧延迟的倒数。串行保留原接口，异步显示最近最多 30 个发布间隔。
        const double pipeline_fps = args.async
            ? (recent.empty() ? 0.0 : 1000. * recent.size() / (encoded - recent.front()))
            : 1000. / total_ms;
        const size_t bytes = jpeg_buf.size();
        std::string js = cv::format(
                 "{\"frame_id\":%llu,\"loop_index\":%d,\"source_fps\":%.2f,"
                 "\"pipeline_fps\":%.2f,\"capture_ms\":%.2f,\"prep_ms\":%.2f,"
                 "\"npu_ms\":%.2f,\"decode_ms\":%.2f,\"draw_ms\":%.2f,"
                 "\"encode_ms\":%.2f,\"total_ms\":%.2f,"
                 "\"objects_total\":%zu,\"objects_3d\":%d,"
                 "\"dropped_cross_class\":%d,"
                 "\"resolution\":\"%dx%d\",\"video\":\"%s\","
                 "\"uptime_s\":%.1f,\"jpeg_bytes\":%zu,",
                 (unsigned long long)f.id, f.loop, src_fps, pipeline_fps,
                 f.capture_ms, prep_ms, f.npu_ms, f.decode_ms, f.draw_ms, enc_ms, total_ms,
                 f.objects, f.objects_3d, f.dropped, args.out_w, args.out_h,
                 json_escape(args.video).c_str(), uptime_s, jpeg_buf.size());
        if (args.async)
            js += cv::format("\"pipeline\":\"async\",\"queue_ms\":%.3f,", queue_ms);
        if (args.mpp || args.rga || args.center) {
            js += cv::format("\"decoder\":\"%s\",\"preprocess\":\"%s\",\"mpp_read_ms\":%.3f,"
                             "\"canvas_ms\":%.3f,\"rga_rgb_ms\":%.3f,",
                             args.mpp ? "mpp" : "opencv", args.prep_name(),
                             f.mpp_read_ms, f.canvas_ms, f.rga_rgb_ms);
        }
        if (metrics || args.io != NpuIo::Float || args.core != NpuCore::Auto)
            js += cv::format("\"npu_io\":\"%s\",\"npu_core\":\"%s\",\"rknn_run_ms\":%.3f,",
                             args.io_name.c_str(), args.core_name.c_str(), f.run_ms);
        js += f.json_tail;

        // 单一发布线程，交换缓冲区；HTTP 只在锁内复制同一帧的不可变快照。
        const double before_lock = now_ms();
        {
            std::lock_guard<std::mutex> lk(g_slot.mtx);
            g_slot.jpeg.swap(jpeg_buf);
            g_slot.stats_json = js;
            g_slot.seq = f.id;
        }
        const double published = now_ms();
        g_slot.cv.notify_all();
        recent.push_back(published);
        if (recent.size() > 30) recent.pop_front();
        frame_id = f.id;
        loop_index = f.loop;
        if (track_log && fprintf(track_log.get(), "%s\n", f.track_record.c_str()) < 0)
            throw std::runtime_error("跟踪日志写入失败");
        if (metrics) {
            const int n = fprintf(metrics.get(),
                "{\"mode\":\"%s\",\"published_ms\":%.6f,\"latency_ms\":%.3f,"
                "\"input_wait_ms\":%.3f,\"encode_wait_ms\":%.3f,\"preprocess_ms\":%.3f,"
                "\"postprocess_ms\":%.3f,\"copy_ms\":%.3f,\"publish_ms\":%.3f,\"stats\":%s}\n",
                args.async ? "async" : "serial", published - t_start, published - f.start,
                f.input_wait_ms, t0 - f.rendered, f.preprocess_ms, f.postprocess_ms, f.copy_ms,
                published - before_lock, js.c_str());
            if (n < 0) throw std::runtime_error("指标日志写入失败");
        }
        if (frame_id % 30 == 0) {
            printf("[frame %llu] cap %.2f prep %.2f npu %.2f draw %.2f queue %.2f enc %.2f "
                   "latency %.2f ms (%.1f fps) | objs %zu (3d %d) | jpeg %zu B | loop %d\n",
                   (unsigned long long)frame_id, f.capture_ms, prep_ms, f.npu_ms, f.draw_ms,
                   queue_ms, enc_ms, published-f.start, pipeline_fps, f.objects, f.objects_3d, bytes, f.loop);
            fflush(stdout);
        }
    };

    bool failed = false;
    printf("[+] pipeline=%s\n", args.async ? "async" : "serial");
    try {
        dashboard::run_pipeline<DashboardFrame>(args.async, read_frame, process_frame, publish_frame);
        if (track_log && std::fflush(track_log.get()) != 0) throw std::runtime_error("跟踪日志刷新失败");
        if (metrics && std::fflush(metrics.get()) != 0) throw std::runtime_error("指标日志刷新失败");
    } catch (const std::exception& e) {
        fprintf(stderr, "[FAIL] pipeline: %s\n", e.what());
        failed = true;
    }

    // ---------------- 7. 收尾 ----------------
    {
        std::lock_guard<std::mutex> lk(g_slot.mtx);
        g_slot.stopped = true;
    }
    g_slot.cv.notify_all();
    g_running.store(false);
    if (g_listen_fd >= 0) {
        ::shutdown(g_listen_fd, SHUT_RDWR);
    }
    if (http_thread.joinable()) http_thread.join();
    if (g_listen_fd >= 0) ::close(g_listen_fd);
    cap.release();
    npu.release();
    printf("[DONE] 共处理 %llu 帧, 循环 %d 圈, 跨类别去重累计丢弃 %d 框\n",
           (unsigned long long)frame_id, loop_index, dropped_total);
    if (args.thresholds.collect_low)
        printf("[DONE] low_candidates=%llu\n", (unsigned long long)low_total);
    return failed || (args.max_frames && frame_id != args.max_frames) ? 1 : 0;
}
