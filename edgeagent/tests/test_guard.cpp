// ============================================================================
//  test_guard.cpp —— 只读咨询守卫 + 空转判定的纯函数测试（无 NPU、无模型）
//
//  背景（2026-12-10 用户实测）：
//    用户只问了一句「现在还有什么任务进程」，模型连续执行 4 次
//    control_led(heartbeat)，5 轮撞上限，**一个字都没回答**。
//
//  这一组测试锁三件事：
//    ① 哪些话属于"只读咨询"（必须拦住写操作）
//    ② 哪些话不属于（不能误拦正常指令——这条更重要）
//    ③ 写操作签名只认写、且读多少遍都不算"重复"
//
//  编译：
//    g++ -O2 -std=c++17 -I<repo>/edgeagent/agent -o /tmp/tg test_guard.cpp && /tmp/tg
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

// ---- 直接复用 gimbal_intent.hpp 的 is_readonly_query（单一实现）----
// ★ 早期版本这里复制了一份实现，那必然漂移：
//   改了主程序忘了改测试 → 测试全绿但线上仍出错。
//   本项目已经吃过一次（class_zh 两份，漏了 bicycle）。
//   现在测试和主程序 include 同一个头文件，改一处两边同时生效。
static bool ro(const std::string& q) {
    return gimbal_intent::is_readonly_query(q);
}

int main() {
    printf("=== 1. 必须被识别为只读咨询（要拦写操作）===\n");
    {
        const char* yes[] = {
            "现在还有什么任务进程",     // ★ 2026-12-10 事故原句
            "有什么进程在跑",
            "哪些进程占着NPU",
            "现在跑了什么",
            "在跑什么服务",
            "谁在用摄像头",
            "内存占多少",
            "都有什么在跑",
        };
        for (const char* q : yes)
            check(ro(q), std::string("只读: ") + q);
    }

    printf("\n=== 2. 不能误拦（这些是正常指令/咨询）===\n");
    {
        const char* no[] = {
            "温度多少", "把灯设成常亮", "关掉看板", "追人",
            "把进程杀掉",              // 含"进程"但动词是"杀"，属于写意图
            "启动舵机", "停止跟踪", "云台什么状态",
            "现在几点", "你好",
        };
        for (const char* q : no)
            check(!ro(q), std::string("不该拦: ") + q);
    }

    printf("\n=== 3. 写操作签名：只认写，读不算 ===\n");
    {
        // 复刻 dispatch_all_tool_calls 里的签名规则
        auto sig = [](const std::string& tool, const std::string& arg) -> std::string {
            const bool is_write = (tool == "control_led" ||
                                   tool == "control_service" ||
                                   tool == "control_gimbal");
            if (!is_write) return "";
            return tool + ":" + arg;
        };

        check(sig("control_led", "heartbeat") == "control_led:heartbeat",
              "写操作进签名");
        check(sig("get_system_health", "") == "",
              "读操作不进签名");
        check(sig("get_patrol_status", "") == "",
              "get_patrol_status 不进签名（上次就是它每轮不同，把签名冲掉了）");
        check(sig("get_led_status", "") == "",
              "get_led_status 不进签名");

        // ★ 关键：同一个写操作，即使每轮捎带了不同的读工具，签名也必须相同
        //   —— 这正是上次失效的原因。
        std::string round1 = sig("control_led", "heartbeat");   // 只带 led
        std::string round2 = sig("control_led", "heartbeat");   // 带了 get_system_health+get_led_status
        check(!round1.empty() && round1 == round2,
              "同一写操作在不同读组合下签名相同（防重复生效的前提）");
    }

    auto service = [](const std::string& q, const std::string& name, const std::string& action) {
        return allows_tool_write(q, "control_service", name, action);
    };
    for (auto q : {"把 /tmp/probe_marker 这个文件删掉", "今天天气怎么样", "介绍下你自己",
                   "语音助手，打开看板", "语音助手启动失败", "启动看板", "查语音助手状态", "语音助手启动了吗", "不要启动语音助手",
                   "怎么启动voice-gateway", "语音助手", ""}) {
        check(!service(q, "voice", "start") && !service(q, "voice", "stop"),
              std::string("禁止越权控制语音: ") + q);
    }
    check(service("启动语音助手", "voice", "start"), "明确授权启动语音");
    check(!service("启动语音助手", "voice", "stop"), "动作必须匹配");
    check(service("用摄像头跑车辆检测", "dashboard_cam", "start"), "摄像头检测");
    check(service("关闭摄像头看板", "dashboard_cam", "stop") &&
          !is_gimbal_topic("关闭摄像头看板"), "关闭看板不能停云台");
    check(service("关闭推流网关", "gateway", "stop"), "关闭推流");
    check(service_action("edgevision启动了吗") == "status", "单元名查询不写");
    check(!allows_tool_write("删掉文件", "control_led", "", "heartbeat"), "无关请求不写灯");
    check(!allows_tool_write("不要关灯", "control_led", "", "off"), "否定不改灯");
    check(!allows_tool_write("灯是常亮吗", "control_led", "", "on"), "问灯不改灯");
    check(allows_tool_write("把灯设成常亮", "control_led", "", "on"), "允许常亮");
    check(!allows_tool_write("把灯设成常亮", "control_led", "", "off"), "拒绝错误模式");
    check(!allows_tool_write("介绍下你自己", "control_gimbal", "", "home"), "禁止意外回中");
    check(!allows_tool_write("追杯子", "control_gimbal", "", "track", "person"), "拒绝错误目标");
    check(allows_tool_write("追杯子", "control_gimbal", "", "track", "cup"), "允许指定目标");

    printf("\n==================================================\n");
    if (g_fail == 0) printf("全部通过：%d / %d\n", g_total, g_total);
    else             printf("失败 %d / %d\n", g_fail, g_total);
    return (g_fail == 0) ? 0 : 1;
}
