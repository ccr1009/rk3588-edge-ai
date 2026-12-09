// ============================================================================
//  test_class_route.cpp —— 云台意图路由的单元测试（无 NPU、无模型）
//
//  编译（PC 或板端都行）：
//    g++ -O2 -std=c++17 -I<repo>/lab/agent -o /tmp/tcr test_class_route.cpp
//    /tmp/tcr
//
//  为什么需要它：2026-12-09 这一天，云台的关键词表错了五次：
//    ① 漏"停止"      -> 「停止舵机」答了一句状态
//    ② 漏裸"追"      -> 「追杯子」去调了 get_led_status，汇报变成灯
//    ③ "车"在"卡车"前 -> 「追卡车」实际追 car
//    ④ 没有"启动"组   -> 「启动舵机」答了句现状，启动不了
//    ⑤ 没有 trap 表   -> 「追认」被当成追踪，反问"要转向谁"
//  每次都要起模型跑 10 秒才验出来。这个测试 0.1 秒扫完整张表。
//
//  ★ 加用例的规矩：发现一个新说法，**加一条用例**，不是加一个词。
//    用例是回归资产，词是临时补丁。
// ============================================================================
#include <cstdio>
#include <string>

#include "gimbal_intent.hpp"

using namespace gimbal_intent;

static int g_fail = 0;
static int g_total = 0;

static void check(bool cond, const std::string& msg) {
    ++g_total;
    if (cond) {
        printf("    PASS  %s\n", msg.c_str());
    } else {
        printf("    FAIL  %s\n", msg.c_str());
        ++g_fail;
    }
}

struct Case { const char* q; const char* expect; };

int main() {
    printf("=== 1. 云台话题识别 ===\n");
    {
        const char* yes[] = {
            "舵机云台接入了吗", "云台现在什么状态", "追杯子", "追那个人",
            "别追了", "停止舵机", "跟着它", "gimbal status",
            // 2026-12-09 晚补：用"跟"字而非"追"的说法
            "开始跟踪", "追踪那个人", "跟住它", "锁定它", "盯住那个",
        };
        for (const char* q : yes) check(is_gimbal_topic(q), std::string("应命中: ") + q);

        const char* no[] = {
            "温度多少", "把灯设成常亮", "看板在跑吗", "你好",
            // 2026-12-09 晚补：含"追"但不是跟踪
            "追认这笔账", "追问一下", "追剧", "追星", "追尾了",
        };
        for (const char* q : no) check(!is_gimbal_topic(q), std::string("不应命中: ") + q);
    }

    printf("\n=== 2. trap 表（含\"追\"但非跟踪）===\n");
    {
        const char* traps[] = {
            "追认这笔账", "追问一下细节", "在追剧", "追星族", "追债",
            "追尾了", "追查原因", "追悼会", "追加一条", "追平比分",
            "追忆往事", "追求卓越", "追梦", "追思",
        };
        for (const char* q : traps) {
            ++g_total;
            if (is_track_trap(q)) printf("    PASS  trap: %s\n", q);
            else { printf("    FAIL  trap 漏了: %s\n", q); ++g_fail; }
        }
        // 反向：真正的跟踪不能进 trap
        const char* not_trap[] = {"追踪那个人", "追杯子", "追人", "追车", "追卡车"};
        for (const char* q : not_trap) {
            ++g_total;
            if (!is_track_trap(q)) printf("    PASS  非 trap: %s\n", q);
            else { printf("    FAIL  误判 trap: %s\n", q); ++g_fail; }
        }
    }

    printf("\n=== 3. 疑问 / 祈使 / 否定 / 状态切换 ===\n");
    {
        check(is_question("云台现在在追什么"), "「在追什么」判为疑问句");
        check(!is_question("追杯子"), "「追杯子」判为祈使句");
        check(!wants_action("云台现在在追什么"), "疑问句不算 action");
        check(wants_action("追杯子"), "祈使句算 action");
        check(wants_action("开始跟踪"), "「开始跟踪」算 action");
        check(wants_hold("停止舵机"), "「停止舵机」判为 hold");
        check(wants_hold("别追了"), "「别追了」判为 hold");
        check(!wants_hold("云台现在什么状态"), "状态询问不是 hold");
        check(wants_home("云台回中"), "「云台回中」判为 home");

        // ★ 2026-12-09 晚新增：状态切换组
        check(wants_start("启动舵机"), "「启动舵机」判为 start");
        check(wants_start("启动舵机追踪"), "「启动舵机追踪」判为 start");
        check(wants_start("开始跟踪"), "「开始跟踪」判为 start");
        check(wants_start("继续追"), "「继续追」判为 start");
        check(wants_start("恢复追踪"), "「恢复追踪」判为 start");
        check(!wants_start("停止舵机"), "「停止舵机」不是 start");
        check(!wants_start("云台什么状态"), "状态询问不是 start");
        // 关键：start 和 action 要能分开（槽位要求不同）
        check(!wants_action("启动舵机"), "「启动舵机」不含目标 → 不算 action");
        check(wants_action("启动舵机追车"), "「启动…追车」有目标 → 也算 action");
    }

    printf("\n=== 4. 类别提取：具体词必须胜过宽泛词 ===\n");
    {
        Case cases[] = {
            {"追卡车", "truck"},    {"追货车", "truck"},
            {"追公交车", "bus"},    {"追大巴", "bus"},
            {"追自行车", "bicycle"},{"追单车", "bicycle"},
            {"追摩托车", "motorcycle"},
            {"追汽车", "car"},      {"追那辆车", "car"},  {"追车", "car"},
            {"追人", "person"},     {"追那个人", "person"},
            {"追手机", "cell phone"},
            {"追杯子", "cup"},      {"追水杯", "cup"},
            {"追瓶子", "bottle"},   {"追保温杯", "bottle"},
            {"追椅子", "chair"},
            {"追狗", "dog"},        {"追猫", "cat"},
            {"追那个", ""}, {"追外卖员", ""}, {"追穿红衣服的", ""},
            {"启动舵机", ""},        // 没有目标
            {"track truck", "truck"},
            {"track person", "person"},
        };
        printf("    %-18s %-12s %-12s\n", "输入", "期望", "实际");
        printf("    ------------------------------------------------\n");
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

    printf("\n=== 5. 能力边界（必须早于类别空判断）===\n");
    {
        const char* oos[] = {
            "追外卖员", "追穿红衣服的", "追戴帽子的", "追保安",
            "追那个男的", "追背书包的", "追司机",
        };
        for (const char* q : oos) check(is_out_of_scope_desc(q), std::string("能力外: ") + q);

        const char* in_scope[] = {"追人", "追车", "追杯子", "追那个人", "追它"};
        for (const char* q : in_scope)
            check(!is_out_of_scope_desc(q), std::string("能力内: ") + q);
    }

    printf("\n=== 6. 中文类别名（防中英混说）===\n");
    {
        check(class_zh("person") == "人", "person -> 人");
        check(class_zh("cell phone") == "手机", "cell phone -> 手机");
        check(class_zh("cup") == "杯子", "cup -> 杯子");
        check(class_zh("truck") == "卡车", "truck -> 卡车");
        check(class_zh("bicycle") == "自行车", "bicycle -> 自行车");
        check(class_zh("motorcycle") == "摩托车", "motorcycle -> 摩托车");
        check(class_zh("unknown_cls") == "unknown_cls", "未知类别原样返回");
    }

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return (g_fail == 0) ? 0 : 1;
}
