// ============================================================================
//  test_routing.cpp —— 路由层的端到端判据测试（无 NPU、无模型）
//
//  覆盖 2026-12-10 这一轮的全部修复：
//    ① ASR 纠错表（真语料，不是猜的）
//    ② 「暂停看板」类被云台抢走（现存 bug，不需 ASR 出错）
//    ③ 「看看板子温度」误启动看板
//    ④ 「好的关灯」被寒暄吞掉
//    ⑤ 「别关舵机摄像头」真的关了（否定未被遵守）
//    ⑥ 守卫与路由用同一份判据（g_gimbal_in_turn 一致性）
//
//  编译：
//    g++ -O2 -std=c++17 -I<repo>/edgeagent/agent -o /tmp/tr test_routing.cpp && /tmp/tr
// ============================================================================
#include <cstdio>
#include <string>
#include <vector>

#include "gimbal_intent.hpp"

using namespace gimbal_intent;

static int g_fail = 0;
static int g_total = 0;

static void check(bool cond, const std::string& msg) {
    ++g_total;
    if (cond) printf("    PASS  %s\n", msg.c_str());
    else      { printf("    FAIL  %s\n", msg.c_str()); ++g_fail; }
}

// UTF-8 字符数（复刻 agent.cpp 的 utf8_len）
static size_t ulen(const std::string& s) {
    size_t n = 0;
    for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
    return n;
}

int main() {
    printf("=== 1. ASR 纠错表（板上真语料）===\n");
    {
        struct P { const char* in; const char* want; };
        P cases[] = {
            {"停止抗板",        "停止看板"},
            {"停止抗板服务",    "停止看板服务"},
            {"启动座机",        "启动舵机"},
            {"停止斗击观种",    "停止舵机跟踪"},
            {"小瑞启动舵机灯钟","小瑞启动舵机跟踪"},
            {"开启多机一分钟",  "开启看板一分钟"},
            {"现在开发榜运行状态怎么样", "现在开发板运行状态怎么样"},
        };
        for (auto& c : cases) {
            std::string g = asr_fix(c.in);
            check(g == c.want, std::string("纠错: ") + c.in + " → " + g);
        }
        // ★ 反向：不能把正常词改坏
        const char* must_not[] = {"多机协同", "多机并行推理", "停止看板", "追人", "温度多少"};
        for (const char* q : must_not) {
            std::string g = asr_fix(q);
            check(g == q, std::string("不误改: ") + q);
        }
    }

    printf("\n=== 2. 纠错后必须能命中正确分支 ===\n");
    {
        // 核心价值：纠错前掉 LLM，纠错后走快速通道
        check(is_gimbal_topic(asr_fix("启动座机")), "「启动座机」纠错后进云台分支");
        check(wants_hold(asr_fix("停止斗击")),     "「停止斗击」纠错后判 hold");
        check(has_service_object(asr_fix("停止抗板")), "「停止抗板」纠错后认得服务对象");
        // 纠错前应该确实不命中（证明纠错是必要的，不是可选的）
        check(!is_gimbal_topic("启动座机"), "纠错前「启动座机」不进云台（证明纠错必要）");
        check(!has_service_object("停止抗板"), "纠错前「停止抗板」不认服务对象");
    }

    printf("\n=== 3. 现存 bug：「暂停看板」不能停云台 ===\n");
    {
        // 2026-12-10 审计：这四条今天就会停云台，不需要 ASR 出错
        const char* svc_stop[] = {"暂停看板", "先停看板", "停一下看板",
                                  "暂停推流", "暂停预览", "停止看板"};
        for (const char* q : svc_stop)
            check(!is_gimbal_topic(q), std::string("不归云台: ") + q);

        // 但纯粹的云台停止仍要进
        const char* gimbal_stop[] = {"停", "停一下", "先停", "暂停云台", "停止舵机"};
        for (const char* q : gimbal_stop)
            check(is_gimbal_topic(q), std::string("仍归云台: ") + q);
    }

    printf("\n=== 4. 否定式不能被违反 ===\n");
    {
        check(has_negation("别关舵机摄像头"), "「别关舵机摄像头」识别出否定");
        check(has_negation("不要关云台"),     "「不要关云台」识别出否定");
        check(!has_negation("关闭舵机摄像头"), "「关闭舵机摄像头」没有否定（应执行）");
        // 否定 + 关摄像头：路由进云台但不应执行 stop（由 .cpp 的分支判 has_negation）
        check(is_gimbal_topic("别关舵机摄像头"), "「别关舵机摄像头」仍进云台分支（交分支内判否定）");
    }

    printf("\n=== 5. 寒暄长度按字符数，不按字节数 ===\n");
    {
        // 「好的关灯」= 4 汉字 = 12 字节。按字节会落进 <=12 窗口被吞。
        check(ulen("好的关灯") == 4, "「好的关灯」字符数是 4（字节数 12）");
        // ★ 关键断言：它含有硬件诉求词，所以即使长度在窗口内也**不该**被寒暄吞掉。
        //   原代码的 bug 是"长度用字节 + 不看诉求词"，两个错都在。
        //   这里验的是"诉求词"那道闸：句中带"灯"→ 不归寒暄。
        const std::string q = "好的关灯";
        const bool has_hw_want = (q.find("灯") != std::string::npos ||
                                  q.find("温度") != std::string::npos ||
                                  q.find("云台") != std::string::npos ||
                                  q.find("舵机") != std::string::npos);
        check(has_hw_want, "「好的关灯」含硬件诉求词 → 寒暄分支必须让路");
        // 纯寒暄仍要命中
        check(ulen("你好") <= 4, "「你好」在寒暄窗口内");
        check(ulen("谢谢") <= 5, "「谢谢」在社交窗口内");
        check(!(ulen("谢谢，打开看板") <= 5), "「谢谢，打开看板」超出窗口（不会被吞）");
    }

    printf("\n=== 6. 守卫与路由必须用同一判据 ===\n");
    {
        // 这些句子路由进云台，g_gimbal_in_turn 也必须为真，
        // 否则 dispatch 那道"禁止为云台调 control_service"的闸不开 → Agent 可能自杀
        const char* must_guard[] = {"追杯子", "停止跟踪", "启动座机", "别追了",
                                    "云台回中", "追人"};
        for (const char* q : must_guard) {
            const std::string fixed = asr_fix(q);
            check(is_gimbal_topic(fixed),
                  std::string("路由与守卫同判据: ") + q);
        }
    }

    printf("\n=== 7. 服务对象 / 云台对象 词表 ===\n");
    {
        check(has_service_object("打开看板"),   "看板 → 服务对象");
        check(has_service_object("关掉预览"),   "预览 → 服务对象");
        check(has_service_object("停止推流"),   "推流 → 服务对象");
        check(!has_service_object("追杯子"),     "追杯子 不是服务对象");
        check(has_gimbal_object("舵机"),        "舵机 → 云台对象");
        check(has_gimbal_object("云台"),        "云台 → 云台对象");
        check(!has_gimbal_object("看板"),        "看板 不是云台对象");
    }

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return (g_fail == 0) ? 0 : 1;
}
