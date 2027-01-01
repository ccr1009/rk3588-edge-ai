#include "tracking/associate.hpp"

#include <algorithm>
#include <limits>

namespace edgevision::tracking {

float iou(const Box& a, const Box& b) {
    const float w = std::min(a.x2, b.x2) - std::max(a.x1, b.x1);
    const float h = std::min(a.y2, b.y2) - std::max(a.y1, b.y1);
    if (w <= 0 || h <= 0) return 0;
    const float area = (a.x2 - a.x1) * (a.y2 - a.y1) + (b.x2 - b.x1) * (b.y2 - b.y1);
    return w * h / (area - w * h);
}

std::vector<std::pair<std::size_t, std::size_t>> associate(
        const std::vector<Box>& predictions, const std::vector<const Candidate*>& detections,
        float gate) {
    using Index = std::size_t;
    std::vector<std::pair<Index, Index>> pairs;
    if (predictions.empty() || detections.empty()) return pairs;
    // 矩形匈牙利算法，较短的一边作行。0 为增广路径的哨兵。
    const bool flip = predictions.size() > detections.size();
    const Index n = std::min(predictions.size(), detections.size());
    const Index real = std::max(predictions.size(), detections.size()), m = real + n;
    // 虚拟列表示未配对，其代价大于任意 n 条合法边的总代价。禁止边比虚拟列更贵。
    const double miss = n + 1.;
    std::vector<double> costs(n * real);
    for (Index i = 0; i < n; ++i) {
        for (Index j = 0; j < real; ++j) {
            const float overlap = iou(predictions[flip ? j : i], detections[flip ? i : j]->xyxy);
            costs[i*real+j] = overlap >= gate ? 1. - overlap : 2*miss;
        }
    }
    std::vector<double> u(n+1), v(m+1), slack(m+1);
    std::vector<Index> row(m+1), parent(m+1);
    std::vector<bool> seen(m+1);
    for (Index i = 1; i <= n; ++i) {
        row[0] = i;
        Index col = 0;
        std::fill(slack.begin(), slack.end(), std::numeric_limits<double>::infinity());
        std::fill(seen.begin(), seen.end(), false);
        do {
            seen[col] = true;
            const Index r = row[col];
            Index best = 0;
            for (Index j = 1; j <= m; ++j) {
                if (seen[j]) continue;
                const double cost = j > real ? miss : costs[(r-1)*real + j-1];
                const double reduced = cost - u[r] - v[j];
                if (reduced < slack[j]) {
                    slack[j] = reduced;
                    parent[j] = col;
                }
                if (slack[j] < slack[best]) best = j;
            }
            const double delta = slack[best];
            for (Index j = 0; j <= m; ++j) {
                if (seen[j]) {
                    u[row[j]] += delta;
                    v[j] -= delta;
                } else slack[j] -= delta;
            }
            col = best;
        } while (row[col]);
        while (col) {
            const Index prev = parent[col];
            row[col] = row[prev];
            col = prev;
        }
    }
    for (Index j = 1; j <= real; ++j) {
        if (!row[j]) continue;
        const Index a = row[j]-1, b = j-1;
        pairs.emplace_back(flip ? b : a, flip ? a : b);
    }
    return pairs;
}

}  // namespace edgevision::tracking
