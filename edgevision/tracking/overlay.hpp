#pragma once

#include "bev_projector.hpp"
#include "tracking/types.hpp"
#include <map>
#include <opencv2/core.hpp>

namespace edgevision::tracking {

struct DrawItem {
    std::string cls;
    float score = 0;
    bool low = false;
    float x1 = 0, y1 = 0, x2 = 0, y2 = 0;
    bool has3d = false;
    Box3D box3d{};
    float dist_m = 0;
    const Track* track = nullptr;  // 仅当前帧主循环内有效，不得跨 update 或发布到 HTTP 线程
};

cv::Scalar color_for(const DrawItem& item);

// 仅存显示状态，不持有 Track 指针。跟踪输入和 HTTP 快照始终使用本帧原始观测。
struct DisplayState {
    Box box{};
    std::uint64_t seen_ms = 0, text_ms = 0;
    float distance = 0, score = 0;
    bool low = false;
    cv::Rect image_label, radar_label;
};

class Overlay {
public:
    void draw(cv::Mat& canvas, const std::vector<DrawItem>& items,
              const BEVProjector& bev, std::uint64_t epoch, std::uint64_t t_ms,
              int radar_size, float range_fwd, float range_lat);

private:
    std::uint64_t epoch_ = 0;
    std::map<std::uint64_t, DisplayState> states_;
};

}  // namespace edgevision::tracking
