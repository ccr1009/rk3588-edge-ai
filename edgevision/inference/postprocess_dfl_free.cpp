#include "postprocess_dfl_free.h"

#include <cmath>
#include <algorithm>
#include <cstring>
#include <map>
#include <utility>
#include <array>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace dflfree {

// ★ 2026-12-10：原来是写死 640/8400 的固定数组，导致 960 模型只能解码 44.4%。
//   现在按 imgsz 动态构造，三种 stride 的网格数跟着变：
//     640 -> 80/40/20 -> 8400
//     960 -> 120/60/30 -> 18900
AnchorTable::AnchorTable(int imgsz) {
    const int strides[3] = {8, 16, 32};
    num = anchors_for(imgsz);
    xy.resize(num);
    stride.resize(num);
    int idx = 0;
    for (int si = 0; si < 3; ++si) {
        const int s = strides[si];
        const int n = imgsz / s;
        for (int y = 0; y < n; ++y) {
            for (int x = 0; x < n; ++x) {
                xy[idx][0] = static_cast<float>(x) + 0.5f;   // 格子单位
                xy[idx][1] = static_cast<float>(y) + 0.5f;
                stride[idx] = static_cast<float>(s);
                ++idx;
            }
        }
    }
    // idx 必须恰好等于 num
}

const AnchorTable& anchors(int imgsz) {
    // 每种尺寸只构造一次；解码在主循环里，不能每次重建 18 KB 的表。
    static thread_local std::map<int, AnchorTable> cache;
    auto it = cache.find(imgsz);
    if (it == cache.end())
        it = cache.emplace(imgsz, AnchorTable(imgsz)).first;
    return it->second;
}

// 非正方形（832x480 等）：网格是 (W/s) x (H/s)，不再是 n x n
AnchorTable::AnchorTable(int w, int h) {
    const int strides[3] = {8, 16, 32};
    num = anchors_for_wh(w, h);
    xy.resize(num);
    stride.resize(num);
    int idx = 0;
    for (int si = 0; si < 3; ++si) {
        const int s = strides[si];
        const int nx = w / s, ny = h / s;
        for (int y = 0; y < ny; ++y) {
            for (int x = 0; x < nx; ++x) {
                xy[idx][0] = static_cast<float>(x) + 0.5f;
                xy[idx][1] = static_cast<float>(y) + 0.5f;
                stride[idx] = static_cast<float>(s);
                ++idx;
            }
        }
    }
}

const AnchorTable& anchors_wh(int w, int h) {
    static thread_local std::map<std::pair<int, int>, AnchorTable> cache;
    auto key = std::make_pair(w, h);
    auto it = cache.find(key);
    if (it == cache.end())
        it = cache.emplace(key, AnchorTable(w, h)).first;
    return it->second;
}

// DFL: 16 bin softmax 加权求和（数值稳定版），返回格子单位的距离
static inline float dfl_expect(const float* p, int n) {
    float m = p[0];
    for (int i = 1; i < n; ++i) m = std::max(m, p[i]);
    float sum = 0.f, acc = 0.f;
    for (int i = 0; i < n; ++i) {
        const float e = std::exp(p[i] - m);
        sum += e;
        acc += e * static_cast<float>(i);
    }
    return acc / sum;
}

// 浮点和量化路径共用 DFL、候选顺序、阈值和 NMS。
static void best_classes(const int8_t* cls, bool nhwc, int n, Affine q, float threshold,
                         std::vector<float>& scores, std::vector<int>& classes) {
    // 正 scale 保证大小关系不变。先连续扫描求最大值，再仅对命中的 anchor 找首个同分分类。
    thread_local std::vector<int8_t> maxima;
    maxima.assign(n, INT8_MIN);
    if (nhwc) {
        for (int a = 0; a < n; ++a) {
            const auto* row = cls + a * kNumClasses;
            maxima[a] = *std::max_element(row, row + kNumClasses);
        }
    } else {
        auto* dst = maxima.data();
        for (int c = 0; c < kNumClasses; ++c) {
            const auto* row = cls + c * n;
            int a = 0;
#ifdef __ARM_NEON
            for (; a + 16 <= n; a += 16)
                vst1q_s8(dst + a, vmaxq_s8(vld1q_s8(dst + a), vld1q_s8(row + a)));
#endif
            for (; a < n; ++a) dst[a] = std::max(dst[a], row[a]);
        }
    }
    for (int a = 0; a < n; ++a) {
        scores[a] = q(maxima[a]);
        if (scores[a] < threshold) continue;
        for (int c = 0; c < kNumClasses; ++c) {
            if (cls[nhwc ? a * kNumClasses + c : c * n + a] == maxima[a]) {
                classes[a] = c;
                break;
            }
        }
    }
}

static void best_classes(const float* cls, bool nhwc, int n, Affine, float,
                         std::vector<float>& scores, std::vector<int>& classes) {
    for (int c = 0; c < kNumClasses; ++c) {
        const float* row = nhwc ? nullptr : cls + static_cast<size_t>(c) * n;
        for (int a = 0; a < n; ++a) {
            const float v = nhwc ? cls[a * kNumClasses + c] : row[a];
            if (v > scores[a]) { scores[a] = v; classes[a] = c; }
        }
    }
}

static inline float unpack(float value, Affine) { return value; }
static inline float unpack(int8_t value, Affine q) { return q(value); }

template<typename T>
static void decode_impl(const T* raw_box, const T* cls_sig,
                        bool box_nhwc, bool cls_nhwc,
                        const AnchorTable& A,
                        float conf_threshold, float nms_threshold,
                        std::vector<Detection>& detections,
                        int* out_num_candidates,
                        std::vector<Detection>* low = nullptr,
                        float high_threshold = 0.f, Affine box_q = {}, Affine cls_q = {}) {
    detections.clear();
    const int N = A.num;   // 8400 (640) / 18900 (960) / 8190 (832x480)
    const float scale_to_img = 1.0f;   // ★ 输出坐标已经是 imgsz 尺度，不需要再缩放

    // 索引访问：兼容 (C,N) 与 (N,C) 两种布局
    auto box_at = [&](int a, int c) -> float {
        return unpack(box_nhwc ? raw_box[a * 64 + c] : raw_box[(size_t)c * N + a], box_q);
    };

    std::vector<Detection> cand;
    std::vector<Detection> weak;
    cand.reserve(256);

    // ---- 第一步：按类别外循环求每个 anchor 的最大类别 ----
    // 关键：cls 若是 (80,8400) 布局，按 anchor 遍历会跨 80 个 33.6KB 的块 → cache 全废。
    // 改成「类别在外、anchor 在内」后内层是连续地址，实测解码从 3.19ms 降到 ~0.9ms。
    thread_local std::vector<float> best;
    thread_local std::vector<int> best_c;
    best.assign(N, -1.f);
    best_c.resize(N);
    best_classes(cls_sig, cls_nhwc, N, cls_q, conf_threshold, best, best_c);

    for (int a = 0; a < N; ++a) {
        if (best[a] < conf_threshold) continue;

        // 第二步：只对通过阈值的 anchor 做 DFL 解码（8400 次 softmax 太浪费）
        float d[4];
        for (int k = 0; k < 4; ++k) {
            float buf[kRegMax];
            const int base = k * kRegMax;
            for (int j = 0; j < kRegMax; ++j) buf[j] = box_at(a, base + j);
            d[k] = dfl_expect(buf, kRegMax);
        }

        // 第三步：格子单位 -> 像素
        const float s = A.stride[a];
        const float cx = A.xy[a][0], cy = A.xy[a][1];
        Detection det;
        det.x1 = (cx - d[0]) * s * scale_to_img;
        det.y1 = (cy - d[1]) * s * scale_to_img;
        det.x2 = (cx + d[2]) * s * scale_to_img;
        det.y2 = (cy + d[3]) * s * scale_to_img;
        det.score = best[a];
        det.class_id = best_c[a];
        if (low && det.score < high_threshold) weak.push_back(det);
        else cand.push_back(det);
    }
    if (out_num_candidates) *out_num_candidates = static_cast<int>(cand.size());

    if (cand.empty() && weak.empty()) return;

    // 4) 按分数降序 + NMS
    // 保持原版高分输入顺序和排序长度。混排会改变 std::sort 对同分框的取舍。
    auto by_score = [](const Detection& a, const Detection& b) { return a.score > b.score; };
    std::sort(cand.begin(), cand.end(), by_score);
    if (!weak.empty()) {
        std::sort(weak.begin(), weak.end(), by_score);
        cand.insert(cand.end(), weak.begin(), weak.end());
    }

    std::vector<Detection> kept;
    kept.reserve(cand.size());
    // 类别内 NMS（YOLO 默认 class-aware）
    std::vector<char> suppressed(cand.size(), 0);
    for (size_t i = 0; i < cand.size(); ++i) {
        if (suppressed[i]) continue;
        kept.push_back(cand[i]);
        const float ax1 = cand[i].x1, ay1 = cand[i].y1, ax2 = cand[i].x2, ay2 = cand[i].y2;
        const float area_a = std::max(0.f, ax2 - ax1) * std::max(0.f, ay2 - ay1);
        for (size_t j = i + 1; j < cand.size(); ++j) {
            if (suppressed[j]) continue;
            if (cand[j].class_id != cand[i].class_id) continue;
            const float bx1 = std::max(ax1, cand[j].x1);
            const float by1 = std::max(ay1, cand[j].y1);
            const float bx2 = std::min(ax2, cand[j].x2);
            const float by2 = std::min(ay2, cand[j].y2);
            const float iw = std::max(0.f, bx2 - bx1);
            const float ih = std::max(0.f, by2 - by1);
            const float inter = iw * ih;
            const float area_b = std::max(0.f, cand[j].x2 - cand[j].x1) *
                                 std::max(0.f, cand[j].y2 - cand[j].y1);
            const float uni = area_a + area_b - inter;
            const float iou = uni > 0.f ? inter / uni : 0.f;
            if (iou > nms_threshold) suppressed[j] = 1;
        }
        if (kept.size() >= 300) break;   // 上限保护
    }
    if (low) {
        auto split = std::find_if(kept.begin(), kept.end(),
                                  [high_threshold](const Detection& d) { return d.score < high_threshold; });
        low->assign(split, kept.end());
        kept.erase(split, kept.end());
    }
    detections.swap(kept);
}

void decode_split_i8(const int8_t* box, const int8_t* cls, Affine box_q, Affine cls_q,
                     bool box_nhwc, bool cls_nhwc, int imgsz, const Thresholds& thresholds,
                     std::vector<Detection>& high, std::vector<Detection>& low) {
    low.clear();
    decode_impl(box, cls, box_nhwc, cls_nhwc, anchors(imgsz),
                thresholds.collect_low ? thresholds.low_confidence : thresholds.confidence,
                thresholds.nms_iou, high, nullptr, thresholds.collect_low ? &low : nullptr,
                thresholds.confidence, box_q, cls_q);
}

void decode_split(const float* raw_box, const float* cls_sig,
                  bool box_nhwc, bool cls_nhwc, int imgsz, const Thresholds& thresholds,
                  std::vector<Detection>& high, std::vector<Detection>& low) {
    low.clear();
    decode_impl(raw_box, cls_sig, box_nhwc, cls_nhwc, anchors(imgsz),
                thresholds.collect_low ? thresholds.low_confidence : thresholds.confidence,
                thresholds.nms_iou, high, nullptr,
                thresholds.collect_low ? &low : nullptr, thresholds.confidence);
}

void decode(const float* raw_box, const float* cls_sig,
            bool box_nhwc, bool cls_nhwc,
            int imgsz,
            float conf_threshold, float nms_threshold,
            std::vector<Detection>& detections,
            int* out_num_candidates) {
    decode_impl(raw_box, cls_sig, box_nhwc, cls_nhwc, anchors(imgsz),
                conf_threshold, nms_threshold, detections, out_num_candidates);
}

void decode(const float* raw_box, const float* cls_sig,
            bool box_nhwc, bool cls_nhwc,
            int img_w, int img_h,
            float conf_threshold, float nms_threshold,
            std::vector<Detection>& detections,
            int* out_num_candidates) {
    decode_impl(raw_box, cls_sig, box_nhwc, cls_nhwc, anchors_wh(img_w, img_h),
                conf_threshold, nms_threshold, detections, out_num_candidates);
}

}  // namespace dflfree
