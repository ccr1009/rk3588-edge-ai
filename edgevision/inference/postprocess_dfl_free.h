#ifndef EDGEVISION_POSTPROCESS_DFL_FREE_H
#define EDGEVISION_POSTPROCESS_DFL_FREE_H

// ==============================================================================
// YOLOv8 DFL-Free 后处理
// ------------------------------------------------------------------------------
// 配套模型: yolov8n_dflfree.onnx -> yolov8n_dflfree_rk3588_i8.rknn
//   输出 0: raw_box  (1, 64, N)  3 尺度 box 分布 concat（DFL 前，未 softmax）
//   输出 1: cls_sig  (1, 80, N)  cls 概率（模型里已 sigmoid）
//
//   N = (S/8)^2 + (S/16)^2 + (S/32)^2，S 是模型输入边长：
//     S=640 -> 80x80+40x40+20x20 = 8400
//     S=960 -> 120x120+60x60+30x30 = 18900
//
// ★ 2026-12-10：kNumAnchors 原来是 constexpr 8400，导致 960 模型
//   （18900 个 anchor）只能解码前 44.4%，其余 10556 个被静默丢弃 ——
//   表现为"换了 960 模型精度反而暴跌"，很容易误判成模型质量问题。
//   现在 anchor 表按 imgsz 动态构造并缓存，两个尺寸都能正确解码。
//
// RKNN 转换后输出布局可能变成 (1, N, 64) / (1, N, 80)（NHWC 化），
// 解码前用 rknn_tensor_attr 的 dims 判断，传 box_nhwc / cls_nhwc。
//
// 解码要点（务必与 models/convert/export_dflfree_onnx.py 的 numpy 版保持一致）：
//   1. dist 是**格子单位**（0~15），必须乘 stride 才是像素 —— 最初差了 8 倍就是这里
//   2. DFL: 16 个 bin 做 softmax，与 [0..15] 加权求和 -> 4 个距离
//   3. x1y1 = (anchor_grid - dist_lt) * stride ; x2y2 = (anchor_grid + dist_rb) * stride
//   4. 先按 cls 置信度筛 anchor，再只对通过的做 softmax（全量 softmax 太浪费）
// ==============================================================================

#include <array>
#include <vector>
#include <cstdint>
#include "postprocess.h"   // 复用 Detection 结构

namespace dflfree {

constexpr int kRegMax = 16;       // DFL 分箱数
constexpr int kNumClasses = 80;

struct Thresholds {
    float confidence = 0.25f;
    float nms_iou = 0.45f;
    bool collect_low = false;  // 兼容 9000 网关的 C++14 构建
    float low_confidence = 0.10f;  // 只保留 [L,H) 供跟踪使用

    bool valid() const {
        return confidence >= 0 && confidence <= 1 && nms_iou >= 0 && nms_iou <= 1 &&
               (!collect_low || (low_confidence >= 0 && low_confidence < confidence));
    }
};

// 输入边长 -> anchor 数量。三个 stride 都是 8/16/32。
inline int anchors_for(int imgsz) {
    const int a = imgsz / 8, b = imgsz / 16, c = imgsz / 32;
    return a * a + b * b + c * c;
}

// 非正方形输入（如 832x480，贴着 16:9 减少补边）——
// 计算量 399360 vs 640x640 的 409600（0.97 倍），
// 但有效像素 389376 vs 230400（1.69 倍）。
inline int anchors_for_wh(int w, int h) {
    return (w / 8) * (h / 8) + (w / 16) * (h / 16) + (w / 32) * (h / 32);
}

// 预计算 anchor（格子单位）与 stride，**按 imgsz 缓存**，每个解码线程内每种尺寸初始化一次。
//
// 为什么用函数内 static map 而不是全局数组：
//   原来 `float xy[8400][2]` 是 68 KB 的固定数组，编译期确定。
//   改成动态后要支持 640/960 两种（以后可能 1088），用一个 map 缓存，
//   第一次调用时构造，之后只读 —— 解码在主循环里，不能每次重建。
struct AnchorTable {
    std::vector<std::array<float, 2>> xy;   // (x+0.5, y+0.5)，格子单位
    std::vector<float> stride;
    int num = 0;
    explicit AnchorTable(int imgsz);
    AnchorTable(int w, int h);
};

const AnchorTable& anchors(int imgsz);
const AnchorTable& anchors_wh(int w, int h);

// 每个输出张量独立的仿射参数。调用方先校验 scale > 0 和 INT8 类型。
struct Affine {
    int zero;
    float scale;
    float operator()(int8_t v) const { return (int(v) - zero) * scale; }
};

void decode_split_i8(const int8_t* box, const int8_t* cls, Affine box_q, Affine cls_q,
                     bool box_nhwc, bool cls_nhwc, int imgsz, const Thresholds& thresholds,
                     std::vector<Detection>& high, std::vector<Detection>& low);

// 引擎已校验阈值。高、低分共用同类 NMS 和 300 个出框名额，高分优先。
void decode_split(const float* raw_box, const float* cls_sig,
                  bool box_nhwc, bool cls_nhwc, int imgsz, const Thresholds& thresholds,
                  std::vector<Detection>& high, std::vector<Detection>& low);

/**
 * @param raw_box   (64,N) 或 (N,64)
 * @param cls_sig   (80,N) 或 (N,80)
 * @param box_nhwc  raw_box 是否为 (N,64) 布局
 * @param cls_nhwc  cls_sig 是否为 (N,80) 布局
 * @param imgsz     模型输入边长（640 / 960），同时决定 N
 */
void decode(const float* raw_box, const float* cls_sig,
            bool box_nhwc, bool cls_nhwc,
            int imgsz,
            float conf_threshold, float nms_threshold,
            std::vector<Detection>& detections,
            int* out_num_candidates = nullptr);

// 非正方形版本
void decode(const float* raw_box, const float* cls_sig,
            bool box_nhwc, bool cls_nhwc,
            int img_w, int img_h,
            float conf_threshold, float nms_threshold,
            std::vector<Detection>& detections,
            int* out_num_candidates = nullptr);

}  // namespace dflfree

#endif  // EDGEVISION_POSTPROCESS_DFL_FREE_H
