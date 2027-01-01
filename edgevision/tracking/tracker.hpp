#pragma once

#include "tracking/types.hpp"
#include <vector>

namespace edgevision::tracking {

struct Config {
    float high = 0.25f;
    float min_iou = 0.30f;
    std::uint64_t max_lost_ms = 500;
    bool byte = false;
    float low = 0.10f;
    float low_iou = 0.20f;
    // 仅 byte 中明确被持续跟踪的前车遮住时生效。设为 0 禁用。
    std::uint64_t occlusion_ms = 1500;
};

// 每路源一个实例。默认高分 IoU 贪心，byte 增加运动预测和两阶段关联。
class Tracker {
public:
    explicit Tracker(Config config = {});
    void reset(std::uint64_t epoch);
    // t_ms 为源时间。空帧也调用，切源/回绕主动 reset。非法框、重复索引抛 invalid_argument。
    std::vector<Match> update(std::uint64_t seq, std::uint64_t t_ms,
                              const std::vector<Candidate>& candidates);
    std::uint64_t epoch() const { return epoch_; }
    const std::vector<Track>& tracks() const { return tracks_; }

private:
    Config config_;
    std::vector<Track> tracks_;
    std::uint64_t epoch_ = 0, next_id_ = 1, last_ms_ = 0;
    std::optional<std::uint64_t> last_seq_;
};

}  // namespace edgevision::tracking
