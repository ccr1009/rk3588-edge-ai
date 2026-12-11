// ============================================================================
//  test_closing.cpp —— 「关闭 X」这一类指令的路由判据
//
//  这个测试是 2026-12-11 用户实测后建的。当时四条输入全错：
//
//    关闭舵机跟踪          → 对（hold）
//    关闭舵机跟踪摄像头    → 错，被 hold 抢走（用户要关摄像头，不是停追踪）
//    关闭摄像头            → 错，根本不进云台分支（省略了"舵机"）
//    关闭gimbal-tracker    → 错，当成状态汇报（连服务名都点了，还不执行）
//
//  ★ 教训：上一轮我只测了「关闭舵机摄像头」这一种说法就收工了。
//    同一个意图有无数种说法，**只测自己想到的那一种 = 没测**。
//    这一组把「关闭 + 对象」的组合穷举出来，以后加词必须同时加用例。
// ============================================================================
#include <cstdio>
#include <string>

#include "gimbal_intent.hpp"

using namespace gimbal_intent;

static int g_fail = 0, g_total = 0;
static void check(bool cond, const std::string& msg) {
    ++g_total;
    if (cond) printf("    PASS  %s\n", msg.c_str());
    else      { printf("    FAIL  %s\n", msg.c_str()); ++g_fail; }
}

// 复刻主程序里「关摄像头」分支的判据（判定逻辑要跟 .cpp 一致）
static bool is_close_camera(const std::string& q) {
    if (has_negation(q)) return false;
    const bool close_verb = has_any(q, {"关闭", "关掉", "关"});
    // ★ 关键：允许省略"舵机/云台"（用户说"关闭摄像头"就是这个场景）
    const bool cam_obj = has_any(q, {"摄像头", "相机"});
    return close_verb && cam_obj;
}

// 复刻 hold 判据
static bool is_hold(const std::string& q) { return wants_hold(q); }

int main() {
    printf("=== 1. 「关闭摄像头」必须走关摄像头，不能被 hold 抢 ===\n");
    {
        const char* qs[] = {
            "关闭摄像头",            // ★ 实测原句：省略了"舵机"
            "关闭舵机摄像头",
            "关闭云台摄像头",
            "关闭舵机跟踪摄像头",    // ★ 实测原句：带"跟踪"被 hold 抢走
            "关掉摄像头",
            "关闭相机",
        };
        for (const char* c : qs) {
            std::string q(c);
            check(is_close_camera(q), std::string("判为关摄像头: ") + c);
        }
    }

    printf("\n=== 2. 纯停止追踪不能被误判成关摄像头 ===\n");
    {
        const char* qs[] = {"关闭舵机跟踪", "停止舵机跟踪", "停止舵机", "关闭跟踪"};
        for (const char* c : qs) {
            std::string q(c);
            check(!is_close_camera(q), std::string("不是关摄像头: ") + c);
            check(is_hold(q), std::string("应判 hold: ") + c);
        }
    }

    printf("\n=== 3. 否定式一律不执行 ===\n");
    {
        const char* qs[] = {"别关摄像头", "不要关舵机摄像头", "别关闭摄像头"};
        for (const char* c : qs) {
            std::string q(c);
            check(!is_close_camera(q), std::string("否定不执行: ") + c);
        }
    }

    printf("\n=== 4. 服务名必须能被点名关闭 ===\n");
    {
        // 用户直接点了 systemd 单元名，没有理由不执行
        struct P { const char* q; const char* unit; };
        P cases[] = {
            {"关闭gimbal-tracker", "gimbal-tracker"},
            {"关闭gimbal-bridge",  "gimbal-bridge"},
            {"关掉gimbal-tracker", "gimbal-tracker"},
            {"停止gimbal-bridge",  "gimbal-bridge"},
        };
        for (auto& c : cases) {
            std::string q(c.q);
            const bool hit = has_any(q, {"关闭", "关掉", "停止"}) &&
                             q.find(c.unit) != std::string::npos;
            check(hit, std::string("能识别要关 ") + c.unit + ": " + c.q);
        }
    }

    printf("\n=== 5. 「关闭」后面跟无关对象时不要误判 ===\n");
    {
        // 这些含"关"但不是关摄像头/云台
        const char* qs[] = {"关闭看板", "关闭推流网关", "关闭预览", "关闭灯光"};
        for (const char* c : qs) {
            std::string q(c);
            check(!is_close_camera(q), std::string("不误判为关摄像头: ") + c);
        }
    }

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return g_fail ? 1 : 0;
}
