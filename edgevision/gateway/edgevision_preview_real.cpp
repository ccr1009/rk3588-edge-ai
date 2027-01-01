// ============================================================================
//  w4_edgevision_preview_real.cpp —— 实时预览（真实检测框版）
//
//  与 w4_edgevision_preview.cpp 的区别：
//    1. 用 DFL-Free 新模型（yolov8n_dflfree_rk3588_i8.rknn），真跑 decode
//    2. 画的是**真实检测框**，不再是跟着 frame_id 移动的假框
//    3. 预处理改成 letterbox（等比缩放 + 灰边填充），与训练/导出保持一致，
//       框位置不会因为拉伸变形而偏
//
//  浏览器打开: http://<板子IP>:8080
//  板端编译:
//    g++ -O2 -std=c++17 w4_edgevision_preview_real.cpp postprocess_dfl_free.cpp \
//        -I/root/edgevision/deploy/cpp/3rdparty/rknn_api/include -lrknnrt \
//        `pkg-config --cflags --libs opencv4` -o w4_edgevision_preview_real
// ============================================================================
#include <iostream>
#include <vector>
#include <chrono>
#include <cstring>
#include <cstdint>
#include <unistd.h>
#include <pthread.h>
#include <csignal>
#include <sys/socket.h>
#include <netinet/in.h>
#include <opencv2/opencv.hpp>
#include <rknn_api.h>

#include "postprocess_dfl_free.h"
#include "bev_projector.hpp"

using namespace edgevision;

static const cv::Scalar PALETTE[] = {
    cv::Scalar(255, 160, 40),  // Vivid Cyan-Blue (BGR)
    cv::Scalar(0, 220, 255),    // Amber Yellow
    cv::Scalar(80, 240, 100),   // Bright Green
    cv::Scalar(255, 60, 240),   // Magenta Pink
    cv::Scalar(240, 240, 40),   // Cyan
    cv::Scalar(0, 180, 255)     // Orange
};

static bool is_traffic_class(int id) {
    // 0=person, 1=bicycle, 2=car, 3=motorcycle, 5=bus, 7=truck
    return (id == 0 || id == 1 || id == 2 || id == 3 || id == 5 || id == 7);
}

static void draw_3d_box(cv::Mat& img, const Box3D& box, const cv::Scalar& color, int thickness = 2) {
    if (box.corners_2d.size() != 8) return;
    const auto& c = box.corners_2d;

    // 1. Bottom face (0, 1, 2, 3)
    for (int i = 0; i < 4; ++i) {
        cv::line(img, cv::Point((int)c[i].u, (int)c[i].v),
                      cv::Point((int)c[(i + 1) % 4].u, (int)c[(i + 1) % 4].v), color, thickness);
    }
    // 2. Top face (4, 5, 6, 7)
    for (int i = 0; i < 4; ++i) {
        cv::line(img, cv::Point((int)c[i + 4].u, (int)c[i + 4].v),
                      cv::Point((int)c[((i + 1) % 4) + 4].u, (int)c[((i + 1) % 4) + 4].v), color, thickness);
    }
    // 3. Vertical pillars
    for (int i = 0; i < 4; ++i) {
        cv::line(img, cv::Point((int)c[i].u, (int)c[i].v),
                      cv::Point((int)c[i + 4].u, (int)c[i + 4].v), color, thickness);
    }
    // 4. Front face cross (0-5, 1-4)
    cv::Scalar front_color(255, 128, 0); // Orange/Cyan accent
    cv::line(img, cv::Point((int)c[0].u, (int)c[0].v),
                  cv::Point((int)c[5].u, (int)c[5].v), front_color, 1);
    cv::line(img, cv::Point((int)c[1].u, (int)c[1].v),
                  cv::Point((int)c[4].u, (int)c[4].v), front_color, 1);

    // 5. Distance label above box with dark background
    char dist_str[32];
    snprintf(dist_str, sizeof(dist_str), "%.1fm", box.distance_m);
    int tx = (int)c[4].u;
    int ty = std::max(18, (int)c[4].v - 6);
    int baseline = 0;
    cv::Size tsz = cv::getTextSize(dist_str, cv::FONT_HERSHEY_SIMPLEX, 0.45, 1, &baseline);
    cv::rectangle(img, cv::Rect(tx - 2, ty - tsz.height - 2, tsz.width + 4, tsz.height + 4),
                  cv::Scalar(18, 22, 26), -1);
    cv::rectangle(img, cv::Rect(tx - 2, ty - tsz.height - 2, tsz.width + 4, tsz.height + 4),
                  color, 1);
    cv::putText(img, dist_str, cv::Point(tx, ty),
                cv::FONT_HERSHEY_SIMPLEX, 0.45, cv::Scalar(0, 255, 255), 1, cv::LINE_AA);
}

static cv::Mat render_bev_radar(int radar_size, float range_fwd, float range_lat,
                                const std::vector<std::pair<std::string, Box3D>>& objects) {
    cv::Mat canvas(radar_size, radar_size, CV_8UC3, cv::Scalar(20, 24, 28));
    int ego_u = radar_size / 2;
    int ego_v = radar_size - 25;
    float scale_fwd = (ego_v - 20) / range_fwd;
    float scale_lat = (radar_size / 2.0f - 15) / range_lat;

    auto v2c = [&](float X_v, float Y_v) -> cv::Point {
        int u = (int)std::round(ego_u - Y_v * scale_lat);
        int v = (int)std::round(ego_v - X_v * scale_fwd);
        return cv::Point(u, v);
    };

    // Concentric circles
    cv::Scalar ring_color(45, 55, 65);
    cv::Scalar text_color(120, 140, 160);
    for (float dist_m : {10.0f, 20.0f, 30.0f, 40.0f, 50.0f}) {
        if (dist_m <= range_fwd) {
            int radius_px = (int)std::round(dist_m * scale_fwd);
            cv::circle(canvas, cv::Point(ego_u, ego_v), radius_px, ring_color, 1, cv::LINE_AA);
            char lbl[16];
            snprintf(lbl, sizeof(lbl), "%dm", (int)dist_m);
            cv::putText(canvas, lbl, cv::Point(ego_u + 6, ego_v - radius_px + 12),
                        cv::FONT_HERSHEY_SIMPLEX, 0.32, text_color, 1, cv::LINE_AA);
        }
    }

    // Lateral grid lines
    for (float lat_m : {-10.0f, -5.0f, 0.0f, 5.0f, 10.0f}) {
        cv::Point p = v2c(0.0f, lat_m);
        if (p.x >= 10 && p.x < radar_size - 10) {
            cv::Scalar col = (lat_m == 0.0f) ? cv::Scalar(50, 65, 80) : cv::Scalar(35, 42, 50);
            int th = (lat_m == 0.0f) ? 2 : 1;
            cv::line(canvas, cv::Point(p.x, 20), cv::Point(p.x, ego_v), col, th);
        }
    }

    // Camera FOV cone
    float fov_rad = 32.5f * 3.14159265f / 180.0f;
    float max_y = range_fwd * std::tan(fov_rad);
    cv::Point p_left = v2c(range_fwd, max_y);
    cv::Point p_right = v2c(range_fwd, -max_y);
    cv::line(canvas, cv::Point(ego_u, ego_v), p_left, cv::Scalar(40, 70, 90), 1, cv::LINE_AA);
    cv::line(canvas, cv::Point(ego_u, ego_v), p_right, cv::Scalar(40, 70, 90), 1, cv::LINE_AA);

    // Ego vehicle icon
    std::vector<cv::Point> ego_pts = {
        {ego_u, ego_v - 12},
        {ego_u - 7, ego_v + 6},
        {ego_u, ego_v + 2},
        {ego_u + 7, ego_v + 6}
    };
    cv::fillPoly(canvas, std::vector<std::vector<cv::Point>>{ego_pts}, cv::Scalar(0, 220, 255));

    // Title
    cv::putText(canvas, "BEV RADAR (ISO Ego)", cv::Point(12, 18),
                cv::FONT_HERSHEY_SIMPLEX, 0.40, cv::Scalar(0, 255, 200), 1, cv::LINE_AA);

    // Dynamic obstacle blips
    int idx = 0;
    for (const auto& item : objects) {
        const std::string& cls = item.first;
        const Box3D& b = item.second;
        if (b.longitudinal_m < 0.5f || b.longitudinal_m > range_fwd) continue;
        cv::Point c = v2c(b.longitudinal_m, b.lateral_m);
        if (c.x < 0 || c.x >= radar_size || c.y < 0 || c.y >= radar_size) continue;

        int half_w = std::max(2, (int)std::round((b.dims.y / 2.0f) * scale_lat));
        int half_l = std::max(3, (int)std::round((b.dims.x / 2.0f) * scale_fwd));

        cv::Scalar fill_col(255, 160, 40); // Cyan-blue BGR
        cv::Scalar edge_col(255, 220, 100);
        if (cls == "person") {
            fill_col = cv::Scalar(40, 220, 255);
            edge_col = cv::Scalar(100, 255, 255);
        }

        cv::rectangle(canvas, cv::Rect(c.x - half_w, c.y - half_l, half_w * 2, half_l * 2), fill_col, -1);
        cv::rectangle(canvas, cv::Rect(c.x - half_w, c.y - half_l, half_w * 2, half_l * 2), edge_col, 1);

        char tag[32];
        snprintf(tag, sizeof(tag), "#%d:%.1fm", ++idx, b.distance_m);
        cv::putText(canvas, tag, cv::Point(c.x + half_w + 3, c.y + 4),
                    cv::FONT_HERSHEY_SIMPLEX, 0.38, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
    }
    return canvas;
}

#define HTTP_PORT 8080
#define MODEL_PATH "/root/edgevision/data/models/yolov8n_dflfree_rk3588_i8.rknn"

static const char* COCO80[] = {
    "person","bicycle","car","motorcycle","airplane","bus","train","truck","boat","traffic light",
    "fire hydrant","stop sign","parking meter","bench","bird","cat","dog","horse","sheep","cow",
    "elephant","bear","zebra","giraffe","backpack","umbrella","handbag","tie","suitcase","frisbee",
    "skis","snowboard","sports ball","kite","baseball bat","baseball glove","skateboard","surfboard",
    "tennis racket","bottle","wine glass","cup","fork","knife","spoon","bowl","banana","apple",
    "sandwich","orange","broccoli","carrot","hot dog","pizza","donut","cake","chair","couch",
    "potted plant","bed","dining table","toilet","tv","laptop","mouse","remote","keyboard","cell phone",
    "microwave","oven","toaster","sink","refrigerator","book","clock","vase","scissors","teddy bear",
    "hair drier","toothbrush"
};

#include <atomic>
#include <sys/stat.h>
#include <poll.h>
static_assert(std::atomic<bool>::is_always_lock_free);
static std::atomic<bool> g_running{true}, g_failed{false};
static std::vector<uint8_t> g_latest_jpeg;
static pthread_mutex_t g_jpeg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_jpeg_cond = PTHREAD_COND_INITIALIZER;
static std::vector<char> g_model_data;

static void handle_signal(int) { g_running = 0; }

static bool load_model_file(const char* path) {
    FILE* fp = fopen(path, "rb");
    if (!fp) { perror("fopen model"); return false; }
    fseek(fp, 0, SEEK_END);
    long sz = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    g_model_data.resize((size_t)sz);
    bool ok = fread(g_model_data.data(), 1, (size_t)sz, fp) == (size_t)sz;
    fclose(fp);
    printf("[+] 模型 %s (%.2f MB)\n", path, sz / 1e6);
    return ok;
}

// letterbox：等比缩放 + 灰边(114)，返回缩放比与左上角偏移
static void letterbox(const cv::Mat& src, cv::Mat& dst, int size, float& scale, int& pad_x, int& pad_y) {
    const int w = src.cols, h = src.rows;
    scale = std::min((float)size / w, (float)size / h);
    const int nw = (int)(w * scale), nh = (int)(h * scale);
    cv::Mat resized;
    cv::resize(src, resized, cv::Size(nw, nh), 0, 0, cv::INTER_LINEAR);
    dst = cv::Mat(size, size, src.type(), cv::Scalar(114, 114, 114));
    pad_x = (size - nw) / 2;
    pad_y = (size - nh) / 2;
    resized.copyTo(dst(cv::Rect(pad_x, pad_y, nw, nh)));
}

static bool send_all(int fd, const char* data, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, data + off, len - off, MSG_NOSIGNAL);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        off += (size_t)n;
    }
    return true;
}

// ---------------------------------------------------------------------------
// MJPEG 断帧保护（2026-11-11 加，和 edgevision/gateway/edgevision_gateway.cpp 同一套）
//
// `cap >> bgr` 内部由 OpenCV 的 V4L2 后端调 cv::imdecode 解 MJPEG。
// 驱动偶发交出 bytesused==0 的坏包时，OpenCV 4.5.1 不查长度就解 → 抛
// cv::Exception（loadsave.cpp:768 `!buf.empty()` in `imdecode_`）→
// 因为没有 try/catch，直接 std::terminate → Aborted。
// 注意：`if (bgr.empty())` 挡不住，异常在赋值语句内部就抛了。
//
// 断帧必须计数（AGENTS.md 第①条）：悄悄 catch = 谎报帧率。
// ---------------------------------------------------------------------------
static uint64_t g_cam_dropped     = 0;
static uint64_t g_cam_reopens     = 0;
static int      g_cam_consec_fail = 0;
static const int CAM_REOPEN_AFTER = 8;

// 读一帧。返回 false = 坏帧（已计数），调用方 continue。
// 先 release() 是因为 read() 失败时不会改 Mat，不清空会让上一帧冒充新帧。
static bool cam_read(cv::VideoCapture& cap, cv::Mat& dst) {
    dst.release();
    bool ok = false;
    try {
        ok = cap.read(dst);
    } catch (const cv::Exception& e) {
        g_cam_dropped++;
        g_cam_consec_fail++;
        if (g_cam_dropped <= 5 || (g_cam_dropped % 60) == 0) {
            std::cerr << "[!] 断帧#" << g_cam_dropped << "（重开 "
                      << g_cam_reopens << "）: " << e.what() << "\n";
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

// 网页外壳：/ 返回页面，页面里用 <img src="/stream"> 拉 MJPEG 流
static const char* kIndexHtml = R"HTML(<!doctype html>
<html lang="zh-CN"><head>
<meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>EdgeVision RK3588 · 3D 感知与 BEV 雷达实时流</title>
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;background:#0b1120;color:#e2e8f0;font-family:system-ui,-apple-system,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif}
header{padding:16px 24px;border-bottom:1px solid #1e293b;display:flex;align-items:center;gap:10px}
h1{font-size:15px;margin:0;font-weight:600;letter-spacing:.2px}
.dot{width:8px;height:8px;border-radius:50%;background:#64748b}
.dot.on{background:#22c55e;box-shadow:0 0 8px #22c55e}
.sub{font-size:12px;color:#94a3b8;margin-left:auto;font-variant-numeric:tabular-nums}
main{padding:20px 24px;display:flex;justify-content:center}
.frame{max-width:100%;border:1px solid #1e293b;border-radius:10px;overflow:hidden;background:#000;line-height:0}
img{display:block;max-width:100%;height:auto}
footer{padding:0 24px 28px;font-size:12px;color:#64748b;line-height:1.9}
a{color:#7dd3fc;text-decoration:none}
a:hover{text-decoration:underline}
</style></head>
<body>
<header><span class="dot" id="dot"></span><h1>EdgeVision RK3588 · 3D 感知 + 自车 BEV 雷达实时流</h1><span class="sub" id="st">连接中…</span></header>
<main><div class="frame"><img id="v" src="/stream" alt="live"></div></main>
<footer>
端侧实时链路：视频/摄像头取流 → letterbox 640×640 → NPU 三核硬绑定推理 → DFL 解码 + NMS → 单目 3D 反投影 → 自车 BEV 雷达网格合成 → HTTP 8080 MJPEG 推流<br>
单帧快照：<a href="/snapshot">/snapshot</a> ｜ 原始流：<a href="/stream">/stream</a> ｜ 延迟：NPU ~19ms + 解码 ~1.2ms
</footer>
<script>
var img=document.getElementById('v'),st=document.getElementById('st'),dot=document.getElementById('dot');
img.onload=function(){st.textContent='LIVE';dot.className='dot on';};
img.onerror=function(){st.textContent='断流，重连中…';dot.className='dot';
  setTimeout(function(){img.src='/stream?t='+Date.now();},2000);};
</script>
</body></html>)HTML";

static void serve_index(int fd) {
    char hdr[256];
    const size_t len = strlen(kIndexHtml);
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %zu\r\nCache-Control: no-cache\r\nConnection: close\r\n\r\n", len);
    send_all(fd, hdr, n);
    send_all(fd, kIndexHtml, len);
}

static void serve_snapshot(int fd) {
    std::vector<uint8_t> jpg;
    pthread_mutex_lock(&g_jpeg_lock);
    jpg = g_latest_jpeg;
    pthread_mutex_unlock(&g_jpeg_lock);
    if (jpg.empty()) {
        const char* r = "HTTP/1.0 503 No Frame\r\nContent-Length: 0\r\n\r\n";
        send_all(fd, r, strlen(r));
        return;
    }
    char hdr[256];
    int n = snprintf(hdr, sizeof(hdr),
        "HTTP/1.0 200 OK\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n"
        "Cache-Control: no-cache\r\nConnection: close\r\n\r\n", jpg.size());
    send_all(fd, hdr, n);
    send_all(fd, (const char*)jpg.data(), jpg.size());
}

static void* http_server_thread(void*) {
    int server_fd = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    int opt = 1;
    setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(HTTP_PORT);
    if (server_fd < 0 || bind(server_fd, (sockaddr*)&addr, sizeof(addr)) < 0 || listen(server_fd, 5)) {
        perror("preview listener");
        if (server_fd >= 0) close(server_fd);
        g_failed = true;
        g_running = false;
        return nullptr;
    }
    printf("[+] 网页预览: http://<board-ip>:%d   ( / 页面 | /stream 流 | /snapshot 快照 )\n", HTTP_PORT);

    while (g_running) {
        pollfd ready{server_fd, POLLIN, 0};
        int rc = poll(&ready, 1, 250);
        if (!rc || (rc < 0 && errno == EINTR)) continue;
        if (rc < 0 || !(ready.revents & POLLIN)) { g_failed = true; g_running = false; break; }
        int c_fd = accept(server_fd, nullptr, nullptr);
        if (c_fd < 0) {
            if (errno == EINTR || errno == EAGAIN || errno == ECONNABORTED) continue;
            g_failed = true; g_running = false; break;
        }
        timeval tv{2, 0};
        setsockopt(c_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(c_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        char req[1024] = {0};
        if (recv(c_fd, req, sizeof(req) - 1, 0) <= 0) { close(c_fd); continue; }

        char path[128] = "/";
        if (sscanf(req, "GET %127s", path) != 1) { close(c_fd); continue; }

        if (strncmp(path, "/snapshot", 9) == 0) {
            serve_snapshot(c_fd);
            close(c_fd);
            continue;
        }
        if (strncmp(path, "/stream", 7) != 0) {
            serve_index(c_fd);
            close(c_fd);
            continue;
        }

        const char* stream_header =
            "HTTP/1.0 200 OK\r\n"
            "Server: RK3588-EdgeVision\r\n"
            "Connection: close\r\n"
            "Cache-Control: no-cache, no-store, must-revalidate\r\n"
            "Pragma: no-cache\r\n"
            "Content-Type: multipart/x-mixed-replace; boundary=--frame\r\n\r\n";
        send_all(c_fd, stream_header, strlen(stream_header));

        while (g_running) {
            std::vector<uint8_t> jpeg_copy;
            pthread_mutex_lock(&g_jpeg_lock);
            if (g_running) pthread_cond_wait(&g_jpeg_cond, &g_jpeg_lock);
            if (!g_running) { pthread_mutex_unlock(&g_jpeg_lock); break; }
            jpeg_copy = g_latest_jpeg;
            pthread_mutex_unlock(&g_jpeg_lock);
            if (jpeg_copy.empty()) continue;

            char part_hdr[128];
            int hdr_len = snprintf(part_hdr, sizeof(part_hdr),
                "--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %zu\r\n\r\n", jpeg_copy.size());
            if (!send_all(c_fd, part_hdr, hdr_len) ||
                !send_all(c_fd, reinterpret_cast<const char*>(jpeg_copy.data()), jpeg_copy.size()) ||
                !send_all(c_fd, "\r\n", 2)) break;
        }
        close(c_fd);
    }
    close(server_fd);
    return nullptr;
}

int main(int argc, char* argv[]) {
    const char* dev_path = (argc > 1) ? argv[1] : "/dev/video81";
    const float conf = (argc > 2) ? (float)atof(argv[2]) : 0.25f;

    signal(SIGINT, handle_signal);
    signal(SIGTERM, handle_signal);
    signal(SIGPIPE, SIG_IGN);

    if (!load_model_file(MODEL_PATH)) return 1;

    rknn_context ctx = 0;
    if (rknn_init(&ctx, g_model_data.data(), (uint32_t)g_model_data.size(), 0, nullptr) < 0) {
        std::cerr << "[-] rknn_init 失败\n";
        return 1;
    }
    rknn_set_core_mask(ctx, RKNN_NPU_CORE_0_1_2);

    // 识别两个输出（raw_box 64ch / cls_sig 80ch）
    rknn_input_output_num io{};
    rknn_query(ctx, RKNN_QUERY_IN_OUT_NUM, &io, sizeof(io));
    int bi = -1, ci = -1;
    bool bnhwc = false, cnhwc = false;
    for (uint32_t i = 0; i < io.n_output; ++i) {
        rknn_tensor_attr a{};
        a.index = i;
        rknn_query(ctx, RKNN_QUERY_OUTPUT_ATTR, &a, sizeof(a));
        for (int d = 0; d < a.n_dims; ++d) {
            if (a.dims[d] == 8400) {
                bool nhwc = (d != a.n_dims - 1);
                int ch = (int)(nhwc ? a.dims[a.n_dims - 1] : a.dims[a.n_dims - 2]);
                if (ch == 64) { bi = (int)i; bnhwc = nhwc; }
                else if (ch == 80) { ci = (int)i; cnhwc = nhwc; }
                break;
            }
        }
    }
    if (bi < 0 || ci < 0) { std::cerr << "[-] 输出识别失败\n"; return 1; }
    printf("[+] 输出: raw_box idx=%d(nhwc=%d)  cls_sig idx=%d(nhwc=%d)\n", bi, bnhwc, ci, cnhwc);

    struct stat source{};
    const bool is_video_file = stat(dev_path, &source) || !S_ISCHR(source.st_mode);
    cv::VideoCapture cap;
    if (is_video_file) {
        cap.open(dev_path);
        if (!cap.isOpened()) { std::cerr << "[-] 无法打开视频文件: " << dev_path << "\n"; return 1; }
        printf("[+] 已打开视频文件: %s (自动循环推流)\n", dev_path);
    } else {
        cap.open(dev_path, cv::CAP_V4L2);
        if (!cap.isOpened()) { std::cerr << "[-] 无法打开摄像头: " << dev_path << "\n"; return 1; }
        cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
        cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
        cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
        cap.set(cv::CAP_PROP_FPS, 30);
        cv::Mat warm;
        // ★ 预热这 15 帧同样在解 MJPEG，同样会抛 —— 原来裸 `cap >> warm` 是"启动即崩"的入口
        unsigned ready = 0;
        for (int i = 0; i < 15 && g_running; ++i) {
            if (cam_read(cap, warm)) ++ready;
            else if (g_cam_consec_fail >= CAM_REOPEN_AFTER) break;
        }
        if (!g_running || !ready) {
            if (!ready && g_running) fprintf(stderr, "preview camera warmup failed\n");
            cap.release();
            rknn_destroy(ctx);
            return g_running ? 1 : 0;
        }
        printf("[+] 已打开摄像头: %s @ 1280x720 30FPS\n", dev_path);
    }

    pthread_t http_tid;
    if (pthread_create(&http_tid, nullptr, http_server_thread, nullptr)) return 1;

    std::vector<rknn_output> outputs(io.n_output);
    cv::Mat bgr, lb, rgb;
    std::vector<Detection> dets;
    uint32_t frame_id = 0;
    auto t_start = std::chrono::steady_clock::now();
    unsigned attempts = 0;
    while (g_running) {
        auto tA = std::chrono::steady_clock::now();
        if (!cam_read(cap, bgr)) {
            if (is_video_file) {
                if (g_cam_consec_fail > 1 || !cap.set(cv::CAP_PROP_POS_FRAMES, 0)) {
                    g_failed = true;
                    break;
                }
                continue;
            }
            // 连续坏帧 → 管道已死，重开（UVC 单进程独占，release 后再 open）
            if (g_cam_consec_fail >= CAM_REOPEN_AFTER) {
                if (++attempts > 3) { g_failed = true; break; }
                g_cam_reopens++;
                std::cerr << "[!] 连续 " << g_cam_consec_fail << " 帧读不出，第 "
                          << g_cam_reopens << " 次重开 " << dev_path << "\n";
                g_cam_consec_fail = 0;
                cap.release();
                cap.open(dev_path, cv::CAP_V4L2);
                if (cap.isOpened()) {
                    cap.set(cv::CAP_PROP_FOURCC, cv::VideoWriter::fourcc('M', 'J', 'P', 'G'));
                    cap.set(cv::CAP_PROP_FRAME_WIDTH, 1280);
                    cap.set(cv::CAP_PROP_FRAME_HEIGHT, 720);
                    cap.set(cv::CAP_PROP_FPS, 30);
                } else {
                    usleep(1000000);
                }
            } else {
                usleep(5000);
            }
            continue;
        }
        attempts = 0;
        auto tB = std::chrono::steady_clock::now();
        frame_id++;

        float scale = 1.f;
        int pad_x = 0, pad_y = 0;
        letterbox(bgr, lb, 640, scale, pad_x, pad_y);
        cv::cvtColor(lb, rgb, cv::COLOR_BGR2RGB);
        auto tC = std::chrono::steady_clock::now();

        rknn_input in{};
        in.index = 0;
        in.buf = rgb.data;
        in.size = 640 * 640 * 3;
        in.type = RKNN_TENSOR_UINT8;
        in.fmt = RKNN_TENSOR_NHWC;

        auto t0 = std::chrono::steady_clock::now();
        for (auto& o : outputs) { memset(&o, 0, sizeof(o)); o.want_float = 1; }
        if (rknn_inputs_set(ctx, 1, &in) < 0 || rknn_run(ctx, nullptr) < 0 ||
            rknn_outputs_get(ctx, io.n_output, outputs.data(), nullptr) < 0 ||
            !outputs[bi].buf || !outputs[ci].buf) {
            fprintf(stderr, "preview RKNN inference failed\n");
            g_failed = true;
            break;
        }
        auto t1 = std::chrono::steady_clock::now();

        dflfree::decode((const float*)outputs[bi].buf, (const float*)outputs[ci].buf,
                        bnhwc, cnhwc, 640, conf, 0.45f, dets);
        auto t2 = std::chrono::steady_clock::now();
        if (rknn_outputs_release(ctx, io.n_output, outputs.data()) < 0) { g_failed = true; break; }

        const double npu_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        const double dec_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();

        // 动态适配相机内参与 BEV 参数 (1080P 车载道路 vs 720P 默认)
        bool is_1080p = (bgr.cols >= 1920);
        float hfov = is_1080p ? 72.0f : 65.0f;
        float mount_h = is_1080p ? 1.50f : 1.60f;
        float pitch = is_1080p ? 3.5f : 8.0f;
        float range_fwd = is_1080p ? 60.0f : 50.0f;
        float range_lat = 16.0f;
        int radar_size = is_1080p ? 340 : 320;

        BEVProjector bev(bgr.cols, bgr.rows, hfov, mount_h, pitch);

        std::vector<std::pair<std::string, Box3D>> bev_objects;
        int obj_count = 0;

        for (const auto& d : dets) {
            // 重点交通目标与人体
            bool is_traffic = is_traffic_class(d.class_id);
            if (!is_traffic && d.score < 0.40f) continue;

            float ox1 = (d.x1 - pad_x) / scale;
            float oy1 = (d.y1 - pad_y) / scale;
            float ox2 = (d.x2 - pad_x) / scale;
            float oy2 = (d.y2 - pad_y) / scale;
            ox1 = std::max(0.0f, std::min(ox1, (float)bgr.cols - 1));
            ox2 = std::max(0.0f, std::min(ox2, (float)bgr.cols - 1));
            oy1 = std::max(0.0f, std::min(oy1, (float)bgr.rows - 1));
            oy2 = std::max(0.0f, std::min(oy2, (float)bgr.rows - 1));

            const char* name = (d.class_id >= 0 && d.class_id < 80) ? COCO80[d.class_id] : "obj";
            cv::Scalar col = PALETTE[obj_count % 6];
            obj_count++;

            Box3D box3d;
            bool ground = bev.estimate_3d_box(ox1, oy1, ox2, oy2, name, box3d);
            if (ground) {
                draw_3d_box(bgr, box3d, col, 2);
                bev_objects.push_back({name, box3d});
            } else {
                // 降级 2D 框
                cv::rectangle(bgr, cv::Point((int)ox1, (int)oy1), cv::Point((int)ox2, (int)oy2), col, 2);
                char label[96];
                snprintf(label, sizeof(label), "%s %.0f%%", name, d.score * 100);
                const int tw = 12 * (int)strlen(label);
                const int ty = oy1 > 24 ? (int)oy1 : (int)oy1 + 26;
                cv::rectangle(bgr, cv::Point((int)ox1, ty - 24), cv::Point((int)ox1 + tw, ty), col, -1);
                cv::putText(bgr, label, cv::Point((int)ox1 + 5, ty - 7),
                            cv::FONT_HERSHEY_SIMPLEX, 0.65, cv::Scalar(0, 0, 0), 2, cv::LINE_AA);
            }
        }

        // 渲染 BEV 鸟瞰雷达小地图并贴到右上角
        cv::Mat radar = render_bev_radar(radar_size, range_fwd, range_lat, bev_objects);
        int margin = 16;
        int rx = bgr.cols - radar.cols - margin;
        int ry = margin;
        if (rx >= 0 && ry + radar.rows <= bgr.rows) {
            radar.copyTo(bgr(cv::Rect(rx, ry, radar.cols, radar.rows)));
            cv::rectangle(bgr, cv::Rect(rx - 1, ry - 1, radar.cols + 2, radar.rows + 2), cv::Scalar(0, 200, 255), 1);
        }

        double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - t_start).count();
        double fps = (double)frame_id / (elapsed + 1e-5);

        // 顶部遥测 HUD
        char hud[256];
        snprintf(hud, sizeof(hud),
                 "EdgeVision RK3588 · 3D BEV | NPU %.1f ms + Dec %.1f ms | %.1f FPS | 3D Targets: %zu",
                 npu_ms, dec_ms, fps, bev_objects.size());
        cv::rectangle(bgr, cv::Point(0, 0), cv::Point(bgr.cols, 36), cv::Scalar(15, 23, 42), -1);
        cv::putText(bgr, hud, cv::Point(16, 26), cv::FONT_HERSHEY_SIMPLEX, 0.65,
                    cv::Scalar(56, 189, 248), 2, cv::LINE_AA);

        auto tD = std::chrono::steady_clock::now();

        std::vector<uint8_t> jpg;
        cv::imencode(".jpg", bgr, jpg, {cv::IMWRITE_JPEG_QUALITY, 80});
        auto tE = std::chrono::steady_clock::now();

        if (frame_id % 30 == 0) {
            auto ms = [](std::chrono::steady_clock::time_point a,
                         std::chrono::steady_clock::time_point b) {
                return std::chrono::duration<double, std::milli>(b - a).count();
            };
            printf("[profile] 采集+MJPG %5.1f | 预处理 %4.1f | NPU %5.1f | 解码 %4.1f "
                   "| 画框 %4.1f | JPEG编码 %5.1f || 合计 %5.1f ms\n",
                   ms(tA, tB), ms(tB, tC), ms(tC, t1), ms(t1, t2),
                   ms(t2, tD), ms(tD, tE), ms(tA, tE));
            fflush(stdout);
        }

        pthread_mutex_lock(&g_jpeg_lock);
        g_latest_jpeg = std::move(jpg);
        pthread_cond_broadcast(&g_jpeg_cond);
        pthread_mutex_unlock(&g_jpeg_lock);
    }

    cap.release();
    rknn_destroy(ctx);
    pthread_mutex_lock(&g_jpeg_lock);
    g_running = false;
    pthread_cond_broadcast(&g_jpeg_cond);
    pthread_mutex_unlock(&g_jpeg_lock);
    pthread_join(http_tid, nullptr);
    return g_failed ? 1 : 0;
}
