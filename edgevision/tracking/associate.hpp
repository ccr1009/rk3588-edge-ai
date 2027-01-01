#pragma once

#include "tracking/types.hpp"
#include <utility>
#include <vector>

namespace edgevision::tracking {

float iou(const Box& a, const Box& b);

// 返回 (预测框索引, 候选框索引)。先最大化通过门控的匹配数，再最大化总 IoU。
std::vector<std::pair<std::size_t, std::size_t>> associate(
    const std::vector<Box>& predictions, const std::vector<const Candidate*>& detections,
    float gate);

}  // namespace edgevision::tracking
