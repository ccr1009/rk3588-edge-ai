#include "postprocess_dfl_free.h"
#include <iostream>
#include <limits>
#include <stdexcept>

#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

// 数值边界夹具，仅验证解码契约，不计入视频实测。
int main() {
    using namespace dflfree;
    Thresholds cfg;
    CHECK(cfg.valid() && cfg.confidence == 0.25f && cfg.nms_iou == 0.45f && !cfg.collect_low);
    cfg.collect_low = true;
    cfg.low_confidence = 0.25f;
    CHECK(!cfg.valid());
    cfg.low_confidence = 0.10f;
    cfg.nms_iou = std::numeric_limits<float>::quiet_NaN();
    CHECK(!cfg.valid());
    cfg.nms_iou = 0.45f;
    CHECK(cfg.valid());

    const int n = anchors_for(640);
    std::vector<float> box(n * 64, 0), cls(n * kNumClasses, 0);
    std::vector<Detection> high, low, ref;
    auto split = [&] { decode_split(box.data(), cls.data(), false, false, 640, cfg, high, low); };
    cls[0] = 0.25f;
    cls[1] = 0.24f;       // 高分同类重叠，抑制
    cls[n + 2] = 0.24f;   // 不同类重叠，保留
    cls[40] = 0.10f;
    cls[60] = 0.099f;
    split();
    CHECK(high.size() == 1 && high[0].score == 0.25f);
    CHECK(low.size() == 2 && low[0].class_id == 1 && low[1].score == 0.10f);
    cfg.collect_low = false;
    split();
    CHECK(high.size() == 1 && low.empty());
    cfg.confidence = 0.9f;
    cfg.collect_low = true;
    split();
    CHECK(high.empty() && low.size() == 3);
    std::fill(cls.begin(), cls.end(), 0);
    split();
    CHECK(high.empty() && low.empty());

    // 300 上限和同分取舍。低分穿插不能改变原高分排序和出框。
    cfg.confidence = 0.25f;
    cfg.nms_iou = 1.f;
    for (int i = 0; i < 800; ++i) cls[i] = i % 2 ? 0.8f : 0.15f;
    int count = 0;
    decode(box.data(), cls.data(), false, false, 640, 0.25f, 1.f, ref, &count);
    split();
    CHECK(count == 400 && ref.size() == 300 && high.size() == ref.size() && low.empty());
    for (std::size_t i = 0; i < ref.size(); ++i)
        CHECK(ref[i].x1 == high[i].x1 && ref[i].y1 == high[i].y1 && ref[i].score == high[i].score);
    // INT8 边界、两种布局、同分首类、非零框量化零点以及空帧清理。
    const Affine bq{-50, .11811244f}, cq{-128, 1.f / 256};
    cfg.low_confidence = .125f;
    for (bool b_last : {true, false}) for (bool c_last : {true, false}) {
        std::vector<int8_t> qb(box.size()), qc(cls.size(), -128);
        for (size_t i = 0; i < qb.size(); ++i) {
            qb[i] = static_cast<int8_t>(int(i % 256) - 128);
            box[i] = bq(qb[i]);
        }
        auto put = [&](int a, int c, int v) { qc[c_last ? a * 80 + c : c * n + a] = v; };
        put(0, 1, -64);
        put(0, 79, -64);
        put(1, 7, -65);
        put(2, 3, -96);
        put(3, 5, -97);
        put(n-1, 79, 127);
        std::vector<Detection> qh, ql;
        for (bool collect : {true, false, true}) {
            cfg.collect_low = collect;
            for (size_t i = 0; i < qc.size(); ++i) cls[i] = cq(qc[i]);
            decode_split(box.data(), cls.data(), b_last, c_last, 640, cfg, high, low);
            decode_split_i8(qb.data(), qc.data(), bq, cq, b_last, c_last, 640, cfg, qh, ql);
            auto check_same = [](const auto& actual, const auto& expected) {
                CHECK(actual.size() == expected.size());
                for (size_t i = 0; i < actual.size(); ++i) {
                    const auto& a = actual[i];
                    const auto& b = expected[i];
                    CHECK(a.class_id == b.class_id && a.score == b.score &&
                          a.x1 == b.x1 && a.y1 == b.y1 && a.x2 == b.x2 && a.y2 == b.y2);
                }
            };
            check_same(qh, high);
            check_same(ql, low);
            if (!collect) std::fill(qc.begin(), qc.end(), -128);
        }
        CHECK(qh.empty() && ql.empty());
    }
    std::cout << "threshold_test OK\n";
}
