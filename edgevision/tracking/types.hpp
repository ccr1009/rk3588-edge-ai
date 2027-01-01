#pragma once

#include "tracking/motion.hpp"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <optional>

namespace edgevision::tracking {

struct Box {
    float x1, y1, x2, y2;  // 逆 letterbox 并裁剪后的显示画布坐标
};

// 调用方只传 car。det_index 是排序前的帧内索引，不能用距离排名代替。
struct Candidate {
    std::size_t det_index;
    Box xyxy;
    float score;
};

enum class State { Tentative, Active, Lost };
enum class Stage { Created, High, Low };

struct TrailPoint {
    std::uint64_t seq;  // 帧号不连续时，绘制方应断线
    float x, y;
};

struct Track {
    std::uint64_t id;
    Box box;
    std::uint64_t last_seen_ms;
    std::uint64_t hits;
    State state;
    std::deque<TrailPoint> trail;
    std::size_t display_slot = 0;  // 存活期间独占，短时失配也保留
    Motion motion{};  // 仅 byte 使用，box 和 trail 始终保留实测位置
    std::uint64_t occluder = 0;  // 连续观测到的前车 ID，0 表示没有遮挡证据
    bool entered_left = false;
};

struct Match {
    std::size_t det_index;
    std::optional<std::uint64_t> id;  // 未确认不发布 ID
    Stage stage;
};

}  // namespace edgevision::tracking
