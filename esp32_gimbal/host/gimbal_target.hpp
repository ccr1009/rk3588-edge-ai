#ifndef EDGEVISION_GIMBAL_TARGET_HPP
#define EDGEVISION_GIMBAL_TARGET_HPP

// ============================================================================
//  gimbal_target.hpp —— 云台"追哪一个"的纯函数实现
//
//  为什么单独抽一个头文件（而不是写在主程序里）：
//    1. 主程序 3000 行、依赖 OpenCV/RKNN，测试没法 include。抽出来以后
//       test_target_select.cpp 可以**直接编译同一份实现**做断言。
//    2. 这个项目吃过"测试自己抄一份公式"的亏（README 踩坑 #3）：
//       主程序把符号改对了、测试里那份没改，测试全绿但测的是过期逻辑。
//
//  为什么需要"锁定迟滞"：
//    原来的判据是"同一类别里取面积最大的"。画面里有两个人时，谁大就追谁，
//    两人一交错（框面积差 <5%）云台就开始在两个目标之间来回甩。
//    这是"多目标"最容易踩的坑，且现象很像"控制参数没调好"，容易查错方向。
//
//  为什么需要"相机运动补偿"：
//    云台自己一转，画面里的所有东西都平移。不减掉这部分位移，
//    同一个目标的框会被判成"新目标"，迟滞判据直接失效。
//    业界常用做法是光流估全局运动（BoT-SORT 的 GMC）；这里不用光流——
//    云台转了多少度是我们自己下发的，已知量比估计量准，还省 30ms 的 CPU。
// ============================================================================

#include <cmath>
#include <cstdint>
#include <vector>

namespace gimbal_target {

struct Box {
    float x1 = 0.f, y1 = 0.f, x2 = 0.f, y2 = 0.f;
    int   class_id = -1;
    float score = 0.f;

    float w() const { return x2 - x1; }
    float h() const { return y2 - y1; }
    float area() const { return (x2 > x1 && y2 > y1) ? (x2 - x1) * (y2 - y1) : 0.f; }
    float cx() const { return 0.5f * (x1 + x2); }
    float cy() const { return 0.5f * (y1 + y2); }
};

inline float iou(const Box& a, const Box& b) {
    const float ix1 = std::fmax(a.x1, b.x1);
    const float iy1 = std::fmax(a.y1, b.y1);
    const float ix2 = std::fmin(a.x2, b.x2);
    const float iy2 = std::fmin(a.y2, b.y2);
    const float iw = ix2 - ix1, ih = iy2 - iy1;
    if (iw <= 0.f || ih <= 0.f) return 0.f;
    const float inter = iw * ih;
    const float uni = a.area() + b.area() - inter;
    return (uni > 0.f) ? inter / uni : 0.f;
}

// ---------------------------------------------------------------------------
// 相机自身转动导致的画面平移（像素）。把"相机在动"从"目标在动"里减掉。
//
// 符号推导（与主程序 compute_control 的约定一致，改之前先读主程序那段的注释）：
//   pan 增大 = 相机向右转 = 画面内容向左移    ⇒ Δx = -k·Δpan   (invert_pan=false)
//   invert_pan=true 时物理方向相反             ⇒ Δx = +k·Δpan
//   tilt 减小 = 相机低头 = 画面内容向上移      ⇒ Δy = +k·Δtilt  (invert_tilt=false)
//   invert_tilt=true 时相反                    ⇒ Δy = -k·Δtilt
//
// k = 图像宽/高 ÷ 视场角（像素每度）。用的是**相机**的 FOV（fov_pan/fov_tilt），
// 不是云台行程——这里换算的是"画面里移动了多少像素"。
// ---------------------------------------------------------------------------
inline void shift_for_camera_motion(Box& b, float d_pan, float d_tilt,
                                    int img_w, int img_h,
                                    float fov_pan, float fov_tilt,
                                    bool invert_pan, bool invert_tilt) {
    if (img_w > 0 && fov_pan > 1e-3f && d_pan != 0.f) {
        const float k  = (float)img_w / fov_pan;
        const float s  = invert_pan ? 1.f : -1.f;
        const float dx = s * k * d_pan;
        b.x1 += dx; b.x2 += dx;
    }
    if (img_h > 0 && fov_tilt > 1e-3f && d_tilt != 0.f) {
        const float k  = (float)img_h / fov_tilt;
        const float s  = invert_tilt ? -1.f : 1.f;
        const float dy = s * k * d_tilt;
        b.y1 += dy; b.y2 += dy;
    }
}

struct Config {
    int   class_id           = 0;      // COCO80 下标；0 = person
    float min_score          = 0.40f;
    float iou_gate           = 0.30f;  // 与已锁定框 IoU ≥ 此值 → 认为是同一个目标
    int   switch_frames      = 8;      // 换目标要连续多少帧都看到它（≈0.3s @25fps）
    float switch_min_area_ratio = 0.50f; // 换成的新目标面积至少是旧目标的这么多倍
    int   lost_frames        = 15;     // 连续多少帧找不到才真正丢锁（≈0.6s）
};

struct State {
    bool  has              = false;
    Box   locked{};
    int   miss             = 0;        // 连续未匹配帧数
    bool  has_challenger   = false;
    Box   challenger{};
    int   challenger_hits  = 0;
    int   switches         = 0;        // 累计切换次数（给 /status 观察用）
    bool  last_shift_valid = false;    // 首帧没有 Δangle，别拿 0 当补偿量
};

struct Pick {
    bool found     = false;
    Box  box{};
    bool switched  = false;   // 本次是否发生了"换目标"
};

inline void reset(State& st) {
    st = State{};
}

inline bool passes(const Box& b, const Config& c) {
    return b.class_id == c.class_id && b.score >= c.min_score && b.area() > 1.f;
}

// 核心：给一组候选框，返回这一帧该追哪个。
//   d_pan/d_tilt：上一帧到这一帧**下发给云台**的角度变化（不是画面变化）
// 返回 found=false 时，调用方应当保持当前姿态（不要拿旧框继续算控制量）。
inline Pick update(State& st,
                   const std::vector<Box>& cands,
                   const Config& cfg,
                   float d_pan, float d_tilt,
                   int img_w, int img_h,
                   float fov_pan, float fov_tilt,
                   bool invert_pan, bool invert_tilt) {
    Pick out;

    // 先把"上一帧的锁定框"按相机转动量预测到这一帧的坐标系
    if (st.has && st.last_shift_valid &&
        (d_pan != 0.f || d_tilt != 0.f)) {
        shift_for_camera_motion(st.locked, d_pan, d_tilt, img_w, img_h,
                                fov_pan, fov_tilt, invert_pan, invert_tilt);
    }
    st.last_shift_valid = true;

    // 1) 按类别/置信度过滤
    std::vector<Box> ok;
    ok.reserve(cands.size());
    for (const auto& b : cands) {
        if (passes(b, cfg)) ok.push_back(b);
    }

    if (ok.empty()) {
        st.miss++;
        if (st.miss > cfg.lost_frames) {
            st.has = false;
            st.has_challenger = false;
            st.challenger_hits = 0;
        }
        return out;                       // found=false：保持姿态
    }

    // 2) 已锁定 → 先找"同一个目标"
    if (st.has) {
        int best = -1;
        float best_iou = 0.f;
        for (size_t i = 0; i < ok.size(); ++i) {
            const float v = iou(st.locked, ok[i]);
            if (v > best_iou) { best_iou = v; best = (int)i; }
        }
        if (best >= 0 && best_iou >= cfg.iou_gate) {
            st.locked = ok[(size_t)best];
            st.miss = 0;
            st.has_challenger = false;
            st.challenger_hits = 0;
            out.found = true;
            out.box = st.locked;
            return out;
        }
    }

    // 3) 没匹配上 → 选面积最大的当"挑战者"
    int big = 0;
    for (size_t i = 1; i < ok.size(); ++i) {
        if (ok[i].area() > ok[(size_t)big].area()) big = (int)i;
    }
    const Box& cand = ok[(size_t)big];

    if (!st.has) {                        // 首次捕获：直接追
        st.has = true;
        st.locked = cand;
        st.miss = 0;
        st.has_challenger = false;
        st.challenger_hits = 0;
        out.found = true;
        out.box = cand;
        return out;
    }

    // 已有锁定但这一帧没匹配上 → 目标可能被别人挡住了，也可能真的走了。
    // 三条判据按"证据强度"排，别合并：
    //   ① 只缺 1~N 帧（N=lost_frames）：留着锁，保持姿态不动。遮挡是常态。
    //   ② 画面里出现了别的同类别目标，且连续 switch_frames 帧都在：
    //      说明旧目标多半真的走了 → 换过去。闸门是"够大"（≥ 旧目标的一半），
    //      防止远处一个小目标把云台猛甩过去。
    //   ③ 一个都没有，且超过 lost_frames：彻底丢锁。
    st.miss++;
    if (st.miss > cfg.lost_frames) {
        st.has = false;
        st.has_challenger = false;
        st.challenger_hits = 0;
        return out;
    }

    const bool big_enough = cand.area() >= st.locked.area() * cfg.switch_min_area_ratio;
    if (!big_enough) {
        st.has_challenger = false;
        st.challenger_hits = 0;
        return out;
    }

    if (st.has_challenger && iou(st.challenger, cand) >= 0.30f) {
        st.challenger_hits++;
        st.challenger = cand;
    } else {
        st.has_challenger = true;
        st.challenger = cand;
        st.challenger_hits = 1;
    }

    if (st.challenger_hits >= cfg.switch_frames) {
        st.has = true;
        st.locked = cand;
        st.miss = 0;
        st.has_challenger = false;
        st.challenger_hits = 0;
        st.switches++;
        out.found = true;
        out.box = cand;
        out.switched = true;
        return out;
    }

    return out;                           // 还在观察期：不动
}

}  // namespace gimbal_target

#endif  // EDGEVISION_GIMBAL_TARGET_HPP
