// ============================================================================
//  test_target_select.cpp —— gimbal_target.hpp 的单元测试（无硬件、无 OpenCV）
//
//  编译： g++ -O2 -std=c++17 -Wall -Wextra -I. -o /tmp/test_target_select test_target_select.cpp
//  运行： /tmp/test_target_select        （0 = 全过）
//
//  为什么这些用例是这几条：
//    ① 类别筛选 —— "追不同的目标"最基本的一条，错了就全错
//    ② 迟滞     —— 两人交错时云台来回甩的根因；这是多目标最容易踩的坑
//    ③ 运动补偿 —— 云台一转画面就整体平移，不补偿会把同一目标当成新目标
//    ④ 丢帧容忍 —— 目标被遮挡 0.6s 内不该立刻丢锁（否则一遮挡就飘走）
//    ⑤ 面积门槛 —— 换目标不能随便换小的，否则远处一个小目标就能把云台甩走
// ============================================================================
#include <cstdio>
#include <vector>

#include "gimbal_target.hpp"

using gimbal_target::Box;
using gimbal_target::Config;
using gimbal_target::State;

static int g_fail  = 0;
static int g_total = 0;

static void check(bool cond, const char* msg) {
    ++g_total;
    if (cond) {
        printf("    PASS  %s\n", msg);
    } else {
        printf("    FAIL  %s\n", msg);
        ++g_fail;
    }
}

static Box mk(float x1, float y1, float x2, float y2, int cls = 0, float sc = 0.9f) {
    Box b;
    b.x1 = x1; b.y1 = y1; b.x2 = x2; b.y2 = y2;
    b.class_id = cls; b.score = sc;
    return b;
}

// 1280x720、水平 FOV 60°、垂直 FOV 36°（与主程序默认一致）
static const int   IMG_W = 1280, IMG_H = 720;
static const float FOV_P = 60.f, FOV_T = 36.f;

static gimbal_target::Pick step(State& st, const std::vector<Box>& c, const Config& cfg,
                                float d_pan = 0.f, float d_tilt = 0.f) {
    return gimbal_target::update(st, c, cfg, d_pan, d_tilt,
                                 IMG_W, IMG_H, FOV_P, FOV_T, false, false);
}

// ---------------------------------------------------------------------------
int main() {
    printf("=== gimbal_target 单元测试 ===\n");

    // ---- ① 类别筛选 --------------------------------------------------------
    {
        Config cfg; cfg.class_id = 2;      // car
        State st;
        std::vector<Box> c = { mk(100, 100, 400, 400, 0),    // 人，面积最大
                               mk(600, 300, 800, 450, 2) };  // 车，面积小
        auto p = step(st, c, cfg);
        check(p.found && p.box.class_id == 2, "只追指定类别：人再大也不追，追车");
        check(p.found && p.box.x1 == 600, "追的确实是车那个框");
    }
    {
        Config cfg; cfg.class_id = 2;
        State st;
        std::vector<Box> c = { mk(100, 100, 400, 400, 0) };  // 只有人
        auto p = step(st, c, cfg);
        check(!p.found, "画面里没有目标类别 -> found=false（不乱追别的东西）");
    }
    {
        Config cfg; cfg.class_id = 0; cfg.min_score = 0.5f;
        State st;
        std::vector<Box> c = { mk(100, 100, 400, 400, 0, 0.4f) };
        auto p = step(st, c, cfg);
        check(!p.found, "置信度低于阈值 -> 不追");
    }

    // ---- ② 迟滞：两人交错，不来回甩 ---------------------------------------
    {
        Config cfg; cfg.class_id = 0; cfg.switch_frames = 8;
        cfg.switch_min_area_ratio = 0.50f; cfg.iou_gate = 0.30f;
        State st;
        Box A = mk(100, 100, 400, 400);      // 面积 90000
        Box B = mk(600, 100, 900, 400);      // 面积 90000，与 A 不重叠

        auto p = step(st, {A, B}, cfg);
        check(p.found && p.box.x1 == 100, "首帧：追面积最大（并列时取先出现的 A）");

        Box A2 = mk(120, 110, 380, 390);     // 面积 72800，与 A IoU 0.81
        Box B2 = mk(590, 90, 910, 410);      // 面积 102400
        p = step(st, {A2, B2}, cfg);
        check(p.found && p.box.x1 == 120, "A 与上一帧 IoU 高 -> 继续追 A，不被更大的 B 抢走");

        int switches_before = st.switches;
        for (int i = 0; i < 7; ++i) {
            Box a = mk(120, 110, 380, 390);
            Box b = mk(590, 90, 910, 410);
            p = step(st, {a, b}, cfg);
            check(p.box.x1 == 120, "A 一直在：维持锁定");
        }
        check(st.switches == switches_before, "7 帧内 0 次切换（迟滞生效）");
    }

    // ---- ②b A 真的消失后，B 连续 8 帧才接管 ------------------------------
    {
        Config cfg; cfg.class_id = 0; cfg.switch_frames = 8; cfg.lost_frames = 60;
        cfg.switch_min_area_ratio = 0.50f;
        State st;
        (void)step(st, {mk(100, 100, 400, 400)}, cfg);   // 锁定 A

        int switched_at = -1;
        for (int i = 1; i <= 12; ++i) {
            auto p = step(st, {mk(600, 100, 900, 400)}, cfg);
            if (p.switched) { switched_at = i; break; }
        }
        check(switched_at == 8, "A 消失后第 8 帧才切到 B（观察期 8 帧，不抢跳）");
    }

    // ---- ②c 太小的目标不能接管 -------------------------------------------
    {
        Config cfg; cfg.class_id = 0; cfg.switch_frames = 3; cfg.lost_frames = 60;
        cfg.switch_min_area_ratio = 0.50f;
        State st;
        (void)step(st, {mk(100, 100, 400, 400)}, cfg);   // A: 90000
        bool ever = false;
        for (int i = 0; i < 20; ++i) {
            auto p = step(st, {mk(600, 300, 700, 400)}, cfg);  // 10000 = A 的 1/9
            if (p.switched) ever = true;
        }
        check(!ever, "远处小目标（面积 < 旧目标一半）不接管，避免云台猛甩");
    }

    // ---- ③ 相机运动补偿 ---------------------------------------------------
    {
        Box b = mk(400, 200, 800, 500);
        gimbal_target::shift_for_camera_motion(b, 1.f, 0.f, IMG_W, IMG_H,
                                               FOV_P, FOV_T, false, false);
        const float dx = b.x1 - 400.f;
        check(dx < -21.f && dx > -21.7f, "pan+1 度（右转）-> 画面向左移约 -21.33 px");

        Box b2 = mk(400, 200, 800, 500);
        gimbal_target::shift_for_camera_motion(b2, -2.f, 0.f, IMG_W, IMG_H,
                                               FOV_P, FOV_T, false, false);
        check(b2.x1 > 442.f && b2.x1 < 443.f, "pan-2 度 -> 向右移约 +42.67 px");

        Box b3 = mk(400, 200, 800, 500);
        gimbal_target::shift_for_camera_motion(b3, 0.f, 1.f, IMG_W, IMG_H,
                                               FOV_P, FOV_T, false, false);
        check(b3.y1 > 219.9f && b3.y1 < 220.1f, "tilt+1 度（抬头）-> 画面向下移约 +20 px");

        Box b4 = mk(400, 200, 800, 500);
        gimbal_target::shift_for_camera_motion(b4, 1.f, 0.f, IMG_W, IMG_H,
                                               FOV_P, FOV_T, true, false);
        check(b4.x1 > 421.f, "invert_pan=true 时符号翻转（+21.33 px）");
    }

    // ---- ③b 端到端：云台转动后，同一目标仍被认成同一个 -------------------
    {
        Config cfg; cfg.class_id = 0;
        State st;
        Box tgt = mk(700, 300, 900, 500);
        auto p = step(st, {tgt}, cfg);
        check(p.found, "初始锁定");

        // 云台右转 7 度，目标在画面里左移 7*(1280/60) = 149.33 px
        const float SHIFT = 149.33f;
        Box moved = mk(700 - SHIFT, 300, 900 - SHIFT, 500);
        p = step(st, {moved}, cfg, /*d_pan=*/7.f, 0.f);
        check(p.found && !p.switched, "云台转 7 度后，仍认作同一目标（补偿生效）");

        // 对照：不补偿的话，同一目标在新旧坐标系里的 IoU 是多少
        Box raw_prev = mk(700, 300, 900, 500);
        const float raw_iou = gimbal_target::iou(raw_prev, moved);
        printf("        (不补偿时 IoU = %.3f，补偿后 = %.3f)\n", raw_iou,
               gimbal_target::iou(st.locked, moved));
        check(raw_iou < 0.20f,
              "对照实验：不补偿时 IoU < 0.20（低于 iou_gate，会误判成新目标）");
    }

    // ---- ④ 丢帧容忍 -------------------------------------------------------
    {
        Config cfg; cfg.class_id = 0; cfg.lost_frames = 15;
        State st;
        (void)step(st, {mk(100, 100, 400, 400)}, cfg);
        for (int i = 0; i < 14; ++i) {
            auto p = step(st, {}, cfg);
            check(!p.found, "遮挡期间 found=false（不拿旧框算控制量）");
        }
        check(st.has, "14 帧遮挡后仍保持锁定状态");
        (void)step(st, {}, cfg);            // miss=15
        check(st.has, "第 15 帧仍在容忍范围内（判据是 > lost_frames）");
        (void)step(st, {}, cfg);            // miss=16 -> 超
        check(!st.has, "超过 lost_frames 才真正丢锁");
    }

    // ---- ⑤ 面积门槛：目标没消失时，大框抖一下不该换 ----------------------
    {
        Config cfg; cfg.class_id = 0; cfg.switch_frames = 3;
        cfg.switch_min_area_ratio = 0.50f;
        State st;
        Box A = mk(100, 100, 400, 400);
        (void)step(st, {A}, cfg);
        Box Ashift = mk(120, 120, 420, 420);            // 与 A IoU 0.68 -> 仍算同一目标
        Box Bsmall = mk(600, 100, 850, 350);            // 62500，A 的 0.69 倍
        auto p = step(st, {Ashift, Bsmall}, cfg);
        check(p.box.x1 == 120, "IoU 匹配成功 -> 直接续锁，压根不进入换目标流程");
        check(st.challenger_hits == 0, "挑战者计数保持 0（没有误触发观察期）");
    }

    // ---- ⑥ 重置 -----------------------------------------------------------
    {
        Config cfg; cfg.class_id = 0;
        State st;
        (void)step(st, {mk(100, 100, 400, 400)}, cfg);
        gimbal_target::reset(st);
        check(!st.has && st.miss == 0 && st.switches == 0, "reset 清空全部状态");
    }

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return (g_fail == 0) ? 0 : 1;
}
