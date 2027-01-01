#pragma once

#include <memory>
#include <stdexcept>
#include <string>
#include <opencv2/core.hpp>

namespace edgevision::dashboard {

// INTER_LINEAR 的采样点为 (dst + 0.5) * scale - 0.5。
// 仅当两轴均为奇数倍整数缩小时，采样点恰好落在一个源像素上。
inline void center_letterbox(const cv::Mat& canvas, cv::Mat& rgb, int width, int height,
                             int pad_x, int pad_y, int target, bool signed_rgb = false) {
    if (canvas.type() != CV_8UC3 || width <= 0 || height <= 0 ||
        pad_x < 0 || pad_y < 0 || pad_x + width > target || pad_y + height > target ||
        canvas.cols % width || canvas.rows % height ||
        (canvas.cols / width) % 2 == 0 || (canvas.rows / height) % 2 == 0)
        throw std::invalid_argument("center requires odd integral downscale; use --preprocess cpu");
    const int sx = canvas.cols / width, sy = canvas.rows / height;
    rgb.create(target, target, CV_8UC3);
    // 绑定原生 INT8 时在采样中完成 RGB - 128，省去额外整帧读写。
    const unsigned char mask = signed_rgb ? 128 : 0;
    rgb.setTo(cv::Scalar::all(114 ^ mask));
    for (int y = 0; y < height; ++y) {
        auto* out = rgb.ptr<cv::Vec3b>(pad_y + y) + pad_x;
        const auto* src = canvas.ptr<cv::Vec3b>(y * sy + sy/2);
        for (int x = 0; x < width; ++x) {
            const auto& bgr = src[x * sx + sx/2];
            out[x] = cv::Vec3b(bgr[2] ^ mask, bgr[1] ^ mask, bgr[0] ^ mask);
        }
    }
}

// NV12 仅借用当前解码帧的 DMA-BUF。同步转换完成后方可读下一帧。
struct Nv12View {
    int fd, width, height, stride, rows;
};

#ifdef EV_DASH_MPP
class MppVideo {
public:
    explicit MppVideo(const std::string& path);
    ~MppVideo();
    int width() const;
    int height() const;
    int frames() const;
    double fps() const;

    // 仅排空解码器后返回 false。输入异常或解码超时抛异常，不静默改用 CPU。
    bool read();
    void rewind();
    Nv12View view() const;
    void to_bgr(cv::Mat& dst);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
#endif

#ifdef EV_DASH_RGA
void rga_canvas(const Nv12View& source, cv::Mat& canvas, int width, int height);
void rga_letterbox(const cv::Mat& canvas, cv::Mat& rgb, int width, int height,
                   int pad_x, int pad_y, int target, const Nv12View* nv12 = nullptr);
#endif

}  // namespace edgevision::dashboard
