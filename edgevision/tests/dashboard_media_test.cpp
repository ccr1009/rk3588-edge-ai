// 板端实片验证：同一 16:9 MP4 的每帧和回绕后前 3 帧对照 OpenCV。
// 摄像头、服务和 NPU 均不参与。输出差异只用于质量核验，不用于整机计时。
#include "dashboard_media.hpp"
#include <opencv2/imgproc.hpp>
#include <opencv2/videoio.hpp>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

using namespace edgevision::dashboard;
namespace {
const cv::Rect content(0, 140, 640, 360);

void require(bool ok, const char* msg) {
    if (!ok) throw std::runtime_error(msg);
}

cv::Mat letterbox(const cv::Mat& bgr) {
    cv::Mat small, rgb(640, 640, CV_8UC3, cv::Scalar::all(114));
    cv::resize(bgr, small, content.size(), 0, 0, cv::INTER_LINEAR);
    cv::cvtColor(small, rgb(content), cv::COLOR_BGR2RGB);
    return rgb;
}

struct Difference {
    double sum = 0, worst = 0;
    int different = 0;
    void add(const cv::Mat& a, const cv::Mat& b) {
        require(a.size() == b.size() && a.type() == b.type(), "image geometry mismatch");
        const double mae = cv::norm(a, b, cv::NORM_L1)/(a.total()*a.channels());
        sum += mae;
        worst = std::max(worst, mae);
        different += mae != 0;
    }
    void report(const char* tag, int n) const {
        std::printf("%s frames=%d different=%d mae=%.6f worst_frame_mae=%.6f\n",
                    tag, n, different, sum/n, worst);
    }
};

void check_padding(const cv::Mat& rgb) {
    for (int i : {0, 500})
        require(cv::countNonZero(rgb.rowRange(i, i+140).reshape(1) != 114) == 0,
                "letterbox padding changed");
}
}  // namespace

int main(int argc, char** argv) {
    try {
        const char* path = argc == 2 ? argv[1] : "data/videos/highway_traffic.mp4";
        cv::VideoCapture ref(path);
        require(ref.isOpened(), "OpenCV open failed");
        MppVideo mpp(path);
        require(mpp.width()*9 == mpp.height()*16 && mpp.frames() >= 3, "need 16:9 MP4 >=3 frames");
        Difference cpu, canvas, input, center, sw_rga, hw_rga;
        const bool odd = mpp.width() % 640 == 0 && mpp.width()/640 % 2 == 1;
        bool rejected = false;
        try { mpp.rewind(); } catch (const std::logic_error&) { rejected = true; }
        require(rejected, "premature rewind accepted");
        for (int i = 0; i < mpp.frames()+3; ++i) {
            if (i == mpp.frames()) {
                cv::Mat extra;
                require(!ref.read(extra) && !mpp.read(), "unexpected tail frame");
                require(ref.set(cv::CAP_PROP_POS_FRAMES, 0), "reference seek failed");
                mpp.rewind();
            }
            cv::Mat bgr, sw, hw, rgb;
            require(ref.read(bgr) && mpp.read(), "incomplete clip");
            const auto v = mpp.view();
            mpp.to_bgr(sw);
            rga_canvas(v, hw, v.width, v.height);
            const auto reference = letterbox(bgr);
            cpu.add(sw, bgr);
            canvas.add(hw, bgr);
            input.add(letterbox(sw)(content), reference(content));
            if (odd) {
                center_letterbox(sw, rgb, 640, 360, 0, 140, 640);
                check_padding(rgb);
                center.add(rgb(content), reference(content));
            }
            rga_letterbox(bgr, rgb, 640, 360, 0, 140, 640);
            check_padding(rgb);
            sw_rga.add(rgb(content), reference(content));
            rga_letterbox(hw, rgb, 640, 360, 0, 140, 640, &v);
            check_padding(rgb);
            hw_rga.add(rgb(content), reference(content));
        }
        int n = mpp.frames()+3;
        cpu.report("MPP+CPU BGR", n);
        canvas.report("MPP+RGA BGR", n);
        input.report("MPP+CPU RGB", n);
        if (odd) center.report("MPP+center RGB", n);
        sw_rga.report("OpenCV+RGA RGB", n);
        hw_rga.report("MPP+RGA RGB", n);
        require(cpu.different == 0 && input.different == 0 && center.different == 0,
                "software conversion differs from reference");
        // 仅拦截明显损坏或通道颠倒，不代表跟踪精度达标。
        require(canvas.worst < 10 && sw_rga.worst < 15 && hw_rga.worst < 15, "large RGA difference");
        return 0;
    } catch (const std::exception& e) {
        std::fprintf(stderr, "dashboard_media_test: %s\n", e.what());
        return 1;
    }
}
