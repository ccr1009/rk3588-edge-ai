#include "dashboard_media.hpp"
#include <rga/im2d.h>
#include <rga/rga.h>
#include <stdexcept>

namespace edgevision::dashboard {
namespace {
void blit(rga_buffer_t src, rga_buffer_t dst) {
    // 同步执行，返回后 CPU 才能读目标，或将源帧归还解码器。
    const auto status = imresize_t(src, dst, 0, 0, INTER_LINEAR, 1);
    if (status != IM_STATUS_SUCCESS)
        throw std::runtime_error(std::string("RGA blit: ") + imStrError_t(status));
}
}  // namespace

void rga_canvas(const Nv12View& source, cv::Mat& canvas, int width, int height) {
    if (width % 16 || height % 2) throw std::invalid_argument("RGA canvas needs 16x2 alignment");
    canvas = cv::Mat(height, width, CV_8UC3);
    auto src = wrapbuffer_fd_t(source.fd, source.width, source.height,
                               source.stride, source.rows, RK_FORMAT_YCbCr_420_SP);
    auto dst = wrapbuffer_virtualaddr_t(canvas.data, width, height, width, height, RK_FORMAT_BGR_888);
    blit(src, dst);
}

void rga_letterbox(const cv::Mat& canvas, cv::Mat& rgb, int width, int height,
                   int pad_x, int pad_y, int target, const Nv12View* nv12) {
    if (canvas.type() != CV_8UC3 || !canvas.isContinuous() || width <= 0 || height <= 0 ||
        pad_x < 0 || pad_y < 0 || pad_x + width > target || pad_y + height > target)
        throw std::invalid_argument("invalid RGA letterbox");
    if (canvas.cols % 16 || canvas.rows % 2 || width % 16 || height % 2 || target % 16)
        throw std::invalid_argument("RGA resize needs 16x2 alignment; use --preprocess cpu");
    rgb.create(target, target, CV_8UC3);  // 保留调用方预分配的输入槽
    rgb.setTo(cv::Scalar::all(114));
    // MPP 模式直接复用当前 NV12，避免把整幅 BGR 再送回 RGA。
    auto src = nv12 ? wrapbuffer_fd_t(nv12->fd, nv12->width, nv12->height, nv12->stride,
                                      nv12->rows, RK_FORMAT_YCbCr_420_SP)
                    : wrapbuffer_virtualaddr_t(canvas.data, canvas.cols, canvas.rows,
                                               canvas.cols, canvas.rows, RK_FORMAT_BGR_888);
    // 竖屏或非整行区域用紧凑临时帧，避免从行内偏移地址映射完整行造成越界。
    const cv::Rect roi(pad_x, pad_y, width, height);
    cv::Mat output = width == target ? rgb(roi) : cv::Mat(height, width, CV_8UC3);
    auto dst = wrapbuffer_virtualaddr_t(output.data, width, height, width, height, RK_FORMAT_RGB_888);
    blit(src, dst);
    if (width != target) output.copyTo(rgb(roi));
}

}  // namespace edgevision::dashboard
