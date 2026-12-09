// ============================================================================
//  test_class_route.cpp —— 云台意图路由的单元测试（无 NPU、无模型）
//
//  编译（PC 或板端都行）：
//    g++ -O2 -std=c++17 -I<repo>/lab/agent -o /tmp/tcr test_class_route.cpp
//    /tmp/tcr
//
//  为什么需要它：2026-12-09 这一天，云台的关键词表错了三次：
//    ① 漏"停止"     -> 「停止舵机」答了一句状态
//    ② 漏裸"追"     -> 「追杯子」去调了 get_led_status，汇报变成灯
//    ③ "车"在"卡车"前 -> 「追卡车」实际追 car
//  每次都要起模型跑 10 秒才验出来。这个测试 0.1 秒扫完整张表。
// ============================================================================
#include <cstdio>
#include <string>
#include <vector>

#include "gimbal_intent.hpp"

using namespace gimbal_intent;

static int g_fail = 0;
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

struct Case { const char* q; const char* expect; };

int main() {
    printf("=== 1. 云台话题识别（is_gimbal_topic）===\n");
    {
        const char* yes[] = {"舵机云台接入了吗", "云台现在什么状态", "追杯子", "追那个人",
                             "别追了", "停止舵机", "跟着它", "gimbal status"};
        for (const char* q : yes)
            check(is_gimbal_topic(q), q);
        const char* no[] = {"温度多少", "把灯设成常亮", "看板在跑吗", "你好"};
        for (const char* q : no) {
            char buf[128];
            snprintf(buf, sizeof(buf), "非云台话题不应命中: %s", q);
            check(!is_gimbal_topic(q), buf);
        }
    }

    printf("\n=== 2. 疑问句 vs 祈使句 ===\n");
    {
        check(is_question("云台现在在追什么"), "「在追什么」判为疑问句");
        check(!is_question("追杯子"), "「追杯子」判为祈使句");
        check(!wants_action("云台现在在追什么"), "疑问句不算 action");
        check(wants_action("追杯子"), "祈使句算 action");
        check(wants_hold("停止舵机"), "「停止舵机」判为 hold");
        check(wants_hold("别追了"), "「别追了」判为 hold");
        check(!wants_hold("云台现在什么状态"), "状态询问不是 hold");
        check(wants_home("云台回中"), "「云台回中」判为 home");
    }

    printf("\n=== 3. 类别提取：具体词必须胜过宽泛词 ===\n");
    {
        Case cases[] = {
            // 具体车型（都含"车"字，必须优先于 car）
            {"追卡车", "truck"},    {"追货车", "truck"},
            {"追公交车", "bus"},    {"追大巴", "bus"},
            {"追自行车", "bicycle"},{"追单车", "bicycle"},
            {"追摩托车", "motorcycle"},
            // 然后才是宽泛的"车"
            {"追汽车", "car"},      {"追那辆车", "car"},  {"追车", "car"},
            // 其他类别
            {"追人", "person"},     {"追那个人", "person"},
            {"追手机", "cell phone"},
            {"追杯子", "cup"},      {"追水杯", "cup"},
            {"追瓶子", "bottle"},   {"追保温杯", "bottle"},
            {"追椅子", "chair"},
            {"追狗", "dog"},        {"追猫", "cat"},
            // 认不出来（应返回空，由调用方反问）
            {"追那个", ""}, {"追外卖员", ""}, {"追穿红衣服的", ""},
            // 英文
            {"track truck", "truck"},
            {"track person", "person"},
        };
        printf("    %-18s %-12s %-12s\n", "输入", "期望", "实际");
        printf("    " "------------------------------------------------\n");
        for (const auto& c : cases) {
            std::string got = extract_class(c.q);
            bool ok = (got == c.expect);
            printf("    %-18s %-12s %-12s %s\n", c.q,
                   c.expect[0] ? c.expect : "(空)",
                   got.empty() ? "(空)" : got.c_str(), ok ? "PASS" : "FAIL");
            ++g_total;
            if (!ok) ++g_fail;
        }
    }

    printf("\n=== 4. 中文类别名 ===\n");
    {
        check(class_zh("person") == "人", "person -> 人");
        check(class_zh("cell phone") == "手机", "cell phone -> 手机");
        check(class_zh("cup") == "杯子", "cup -> 杯子");
        check(class_zh("truck") == "卡车", "truck -> 卡车");
        check(class_zh("unknown_cls") == "unknown_cls", "未知类别原样返回");
    }

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return (g_fail == 0) ? 0 : 1;
}
