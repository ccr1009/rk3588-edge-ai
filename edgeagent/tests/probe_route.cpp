// ============================================================================
//  probe_route.cpp —— 把一句话的云台路由决策全部打出来（无 NPU、无模型）
//
//  为什么要有它：2026-12-10 用户实测的 8 条指令里 4 条"没执行、答成现状"，
//  光看回复文本看不出是哪一层的判据挂了（topic / hold / start / action /
//  class 五层的组合出的结果）。这个程序直接把五层的布尔值并排打出来。
//
//  编译：
//    g++ -O2 -std=c++17 -I<repo>/edgeagent/agent -o /tmp/pr probe_route.cpp && /tmp/pr
// ============================================================================
#include <cstdio>
#include <string>
#include <vector>

#include "gimbal_intent.hpp"

using namespace gimbal_intent;

static std::string YN(bool b) { return b ? "T" : "."; }

int main() {
    // 2026-12-10 端到端实测的真实输入（原样抄，不改写）
    std::vector<std::string> qs = {
        "关闭舵机跟踪",
        "追人",
        "停止跟踪",
        "关闭舵机摄像头",
        "启动跟踪",
        "启动舵机追车",
        "控制舵机上下点头",
        "控制舵机左右摆头",
        // 上一轮日志里的
        "停止抗板", "停止看板", "停止抗板服务", "启动座机", "瓶子看板",
        "开启多机一分钟",
        // 对照组：应该走服务分支的
        "关闭车辆检测", "停止预览", "关闭推流网关", "停一下",
    };

    printf("%-22s %-5s %-5s %-5s %-5s %-5s %-12s %s\n",
           "输入", "话题", "停", "启动", "追", "回中", "类别", "推断走向");
    printf("--------------------------------------------------------------------------------------\n");
    for (const auto& q : qs) {
        bool topic  = is_gimbal_topic(q);
        bool hold   = wants_hold(q);
        bool start  = wants_start(q);
        bool action = wants_action(q);
        bool home   = wants_home(q);
        bool aim    = has_aim_verb(q);
        std::string cls = extract_class(q);

        // 复刻主程序的分支顺序（hold → aim → 关摄像头 → start → action/home → 状态汇报）
        std::string route;
        const bool close_cam = q.find("关闭") != std::string::npos &&
                               (q.find("摄像头") != std::string::npos ||
                                q.find("相机") != std::string::npos) &&
                               (q.find("舵机") != std::string::npos ||
                                q.find("云台") != std::string::npos);
        if (!topic)                              route = "不进云台分支";
        else if (hold)                           route = "SET MODE hold";
        else if (aim)                            route = "明确拒绝(做不到)";
        else if (close_cam)                      route = "停 gimbal 服务(放摄像头)";
        else if (start && !home && !(action && !cls.empty()))
                                                 route = "SET MODE track(沿用类别)";
        else if (action || home)                 route = cls.empty() ? "报现状+给选项(无类别)" : ("SET CLASS " + cls);
        else                                     route = "纯状态汇报";

        printf("%-22s %-5s %-5s %-5s %-5s %-5s %-12s %s\n",
               q.c_str(), YN(topic).c_str(), YN(hold).c_str(), YN(start).c_str(),
               YN(action).c_str(), YN(home).c_str(),
               cls.empty() ? "(空)" : cls.c_str(), route.c_str());
    }
    return 0;
}
