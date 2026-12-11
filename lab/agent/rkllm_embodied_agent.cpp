#include <iostream>
#include <string>
#include <sstream>
#include <fstream>
#include <vector>
#include <map>
#include <cstring>
#include <cstdlib>
#include <algorithm>
#include <cerrno>
#include <ctime>
#include <sys/wait.h>
#include <unistd.h>
#include <csignal>
#include <signal.h>   // sigaction (POSIX, C++ <csignal> 不保证提供)
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include "rkllm.h"
// 云台意图路由（关键词表 / 类别提取）—— 纯函数，单独抽出是为了让
// test_class_route.cpp 能直接测**真实实现**，而不是在测试里再抄一份。
// 这张表在 2026-12-09 一天内错了三次（漏"停止"、漏裸"追"、"车"吃掉"卡车"），
// 每次都要起模型跑 10 秒才验出来，抽出来以后 0.1 秒扫完全表。
#include "gimbal_intent.hpp"

// -------------------------------------------------------------
// 全局状态与输出缓冲
// -------------------------------------------------------------
static std::string g_step_output;
// --no-led 模式: 巡检守护拥有 LED 写权, Agent 降级为只读 (task-6)
static bool g_no_led_mode = false;

// 预热时抑制输出：预热只为把 system prompt 编码进 KV cache，不需要看模型回答
static bool g_quiet = false;

// SIGTERM/SIGINT → 只置标志，让主循环自然退出。
//
// 为什么必须有这个：rkllm 释放 NPU 那 2 GB 映射靠的是 rkllm_destroy(handle)。
// 没有 handler 时，进程收到 SIGTERM 会被内核直接干掉，永远走不到 destroy，
// IOVA 映射就留在驱动里 —— 表现就是"用完 kill 一下，下次启动 errno 14"，
// 只能重启板子复位（这个坑今晚踩了三次）。
static volatile sig_atomic_t g_stop = 0;
static void on_term_signal(int) { g_stop = 1; }

// 每轮对话里已执行过几次 control_service(start)。
// 用途：拦住模型"顺手把别的服务也启动"的越权行为 ——
// 实测它会把"打开看板"扩展成"看板 + 巡检守护"一起启动。
// prompt 里写了约束但它仍会犯，所以在代码层硬拦：一轮最多启动一个服务。
static int g_start_in_turn = 0;

// 本轮是否已经在操作"服务"。用于拦住模型的语义泛化：
// 实测说"打开车辆看板"时它会同时调 control_led(mode=heartbeat) ——
// 因为它把"打开"理解成了"开灯"。灯控和服务控制是两件完全不同的事，
// 一轮里既然在处理服务请求，就不该再动灯。
static bool g_service_in_turn = false;

// 本轮是否在操作"舵机/云台"。用于代码级拦"把云台请求误当成 voice 服务"
// —— prompt 里写了约束，但 2B 模型照样会犯（2026-11-12 实测 Agent 自杀）。
// 按本仓库的既定原则：B 类问题（模型行为）**必须落到代码上**，不能只靠 prompt。
static bool g_gimbal_in_turn = false;

// 本轮是不是**只读咨询**（问"有什么进程/谁在占用/跑了什么"这类）。
//
// ★ 为什么单独一个标志（2026-12-10 用户实测）：
//   用户只问了一句「现在还有什么任务进程」，模型连续执行了 **4 次 control_led(heartbeat)**
//   —— 它把 get_patrol_status 返回的 verdict 里"没有任何进程会自动根据温度切换 LED"
//   这句话当成了"我应该去把 LED 设好"的理由。
//
//   现有的四道闸（g_service_in_turn / g_gimbal_in_turn / g_start_in_turn / 灯控守卫）
//   全都拦不住它 —— 因为这些闸的触发条件是"本轮在聊某个具体对象"，
//   而"问进程"这句话里**一个硬件名词都没有**。
//
//   判据不能枚举"用户可能怎么问进程"（那永远漏），要抓**提问的性质**：
//   用户要的是"读一份清单"，不是"改一台设备"。
//   所以这里定义成：**只要命中只读咨询的表述，本轮所有写操作一律拒绝**。
//   读操作（get_*）全部放行 —— 它本来就要读。
static bool g_readonly_query = false;

int callback(RKLLMResult *result, void *userdata, LLMCallState state) {
    if (state == RKLLM_RUN_NORMAL) {
        if (!g_quiet) std::cout << result->text << std::flush;
        g_step_output += result->text;
    } else if (state == RKLLM_RUN_FINISH) {
        if (!g_quiet) {
            std::cout << std::endl;
            // 把 prefill 和 generate 分开打点。
            // 这两个数字必须分开看：prefill 反映"读进去多快"（受 prompt 长度主导），
            // generate 反映"吐出来多快"（受 NPU 算力和争用主导）。
            // 混在一起说"响应变快了"会让人误以为是吞吐提升，实际上多数时候只是工作量减少。
            const RKLLMPerfStat& p = result->perf;
            if (p.prefill_tokens > 0 || p.generate_tokens > 0) {
                double pf = (p.prefill_time_ms > 0.01f)
                                ? p.prefill_tokens * 1000.0 / p.prefill_time_ms : 0.0;
                double dg = (p.generate_time_ms > 0.01f)
                                ? p.generate_tokens * 1000.0 / p.generate_time_ms : 0.0;
                std::cout << "[perf] prefill " << (int)p.prefill_time_ms << " ms / "
                          << p.prefill_tokens << " tok = " << (int)pf << " tok/s"
                          << "  |  generate " << (int)p.generate_time_ms << " ms / "
                          << p.generate_tokens << " tok = " << (int)dg << " tok/s"
                          << "  |  peak " << (int)p.memory_usage_mb << " MB"
                          << std::endl;
            }
        }
    }
    return 0;
}

static std::string read_file_string(const std::string& path) {
    std::ifstream file(path);
    if (!file.is_open()) return "";
    std::stringstream ss;
    ss << file.rdbuf();
    std::string s = ss.str();
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' '))
        s.pop_back();
    return s;
}

// -------------------------------------------------------------
// UTF-8 合法性校验与清洗
// 背景（2026-10-29 实测）：Agent 的 stdin 来自终端，若客户端终端编码不是 UTF-8
// （Windows PowerShell 默认 GBK），中文会以非法字节序列送达。rkllm 的 tokenizer
// 收到非法 UTF-8 会抛 std::invalid_argument，此前无人捕获 → terminate / Aborted。
// 现象：输入 "led改为常亮" 回显成 "?led改为常?亮"，紧接着进程 abort。
// 结论：外部输入一律不可信。这里把非法字节替换为 '?'，并把"发生过替换"告诉调用方，
//       让它能提示用户去改终端编码，而不是静默带着乱码去推理。
// -------------------------------------------------------------
static bool sanitize_utf8(std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool changed = false;
    size_t i = 0;
    while (i < s.size()) {
        const unsigned char c = (unsigned char)s[i];
        size_t len = 0;
        if (c < 0x80)                 len = 1;                              // ASCII
        else if ((c & 0xE0) == 0xC0)  len = 2;
        else if ((c & 0xF0) == 0xE0)  len = 3;
        else if ((c & 0xF8) == 0xF0)  len = 4;
        else { changed = true; out += '?'; ++i; continue; }                 // 非法首字节

        if (i + len > s.size()) { changed = true; out += '?'; break; }      // 截断的多字节
        bool ok = true;
        for (size_t k = 1; k < len; ++k) {
            if (((unsigned char)s[i + k] & 0xC0) != 0x80) { ok = false; break; }  // 续字节不合法
        }
        if (!ok) { changed = true; out += '?'; ++i; continue; }

        out.append(s, i, len);
        i += len;
    }
    s.swap(out);
    return changed;
}

static bool write_file_string(const std::string& path, const std::string& val) {
    std::ofstream file(path);
    if (!file.is_open()) return false;
    file << val;
    // 显式检查流状态: sysfs 写入可能因权限/节点不存在静默失败
    file.flush();
    if (!file.good()) return false;
    return true;
}

// -------------------------------------------------------------
// LED 驱动辅助函数
// -------------------------------------------------------------
// 用户态爆闪是否正在运行(本进程的 control_led alarm 或巡检守护共用同一 pid 文件)。
// 为什么必须查这个: 本板内核没有 CONFIG_LEDS_TRIGGER_TIMER, alarm 只能靠用户态
// shell 循环翻转 brightness 实现, 此时 trigger 恒为 "none"。若只看 trigger+brightness,
// 恰好在灭相(0)采样就会把正在爆闪的报警灯误判成 "off" —— 实测踩过: Agent 因此
// 向用户汇报「LED 始终熄灭, 导致过热保护被抑制」的完全错误结论。
static bool led_user_blink_alive();

std::string get_led_current_mode() {
    // 最高优先级: 用户态爆闪在跑 → 就是报警态, 与 trigger 内容无关
    if (led_user_blink_alive()) return "alarm_blink";

    std::string trig = read_file_string("/sys/class/leds/work/trigger");
    size_t l = trig.find('[');
    size_t r = trig.find(']');
    if (l != std::string::npos && r != std::string::npos && r > l) {
        std::string mode = trig.substr(l + 1, r - l - 1);
        if (mode == "none") {
            // 兜底: pid 文件缺失/被清理时, 多点采样识别 100ms 翻转(单次读会踩灭相)
            int hi = 0, lo = 0;
            for (int i = 0; i < 12; ++i) { // 12 x 15ms = 180ms, 覆盖 1.8 个爆闪周期
                std::string s = read_file_string("/sys/class/leds/work/brightness");
                if (s == "0") lo++; else hi++;
                if (hi > 0 && lo > 0) return "alarm_blink";
                usleep(15000);
            }
            return (hi > 0) ? "on" : "off";
        }
        if (mode == "timer") return "alarm";
        if (mode == "default-on") return "on";
        return mode; // e.g. "heartbeat"
    }
    return "unknown";
}

// -------------------------------------------------------------
// 工具 1: 物理硬件状态与温区采集
// -------------------------------------------------------------
std::string tool_get_system_health() {
    double soc_temp = 0.0;
    double npu_temp = 0.0;
    std::string t0 = read_file_string("/sys/class/thermal/thermal_zone0/temp");
    std::string t1 = read_file_string("/sys/class/thermal/thermal_zone1/temp");
    std::string t2 = read_file_string("/sys/class/thermal/thermal_zone2/temp");
    if (!t0.empty()) soc_temp = std::stod(t0) / 1000.0;
    if (!t2.empty()) npu_temp = std::stod(t2) / 1000.0;
    else npu_temp = soc_temp;

    // NPU 负载
    std::string npu_raw = read_file_string("/sys/kernel/debug/rknpu/load");
    int c0 = 0, c1 = 0, c2 = 0;
    if (!npu_raw.empty()) {
        sscanf(npu_raw.c_str(), "NPU load: Core0: %d%%, Core1: %d%%, Core2: %d%%", &c0, &c1, &c2);
    }

    // 内存
    std::ifstream meminfo("/proc/meminfo");
    long total_kb = 0, avail_kb = 0;
    std::string line;
    while (std::getline(meminfo, line)) {
        if (line.rfind("MemTotal:", 0) == 0) sscanf(line.c_str(), "MemTotal: %ld", &total_kb);
        if (line.rfind("MemAvailable:", 0) == 0) sscanf(line.c_str(), "MemAvailable: %ld", &avail_kb);
    }

    std::string led_mode = get_led_current_mode();

    std::stringstream ss;
    ss << "[{"
       << "\"soc_temp_c\": " << soc_temp << ", "
       << "\"npu_temp_c\": " << npu_temp << ", "
       << "\"npu_load\": \"core0:" << c0 << "%, core1:" << c1 << "%, core2:" << c2 << "%\","
       << "\"mem_avail_mb\": " << (avail_kb / 1024) << ", "
       << "\"current_led_mode\": \"" << led_mode << "\", "
       << "\"hardware_model\": \"Rockchip RK3588 (8GB)\", "
       // 这里刻意不再输出 normal_optimal / high_temperature_warning 这类「结论」字段。
       // 原因: 旧版写死 soc_temp > 75.0 判定, 而告警阈值实际由巡检守护的命令行参数决定
       // (验收时是 20C)。二者不一致时, 模型只看到 status=normal_optimal 就直接回
       // 「温度正常所以不会报警」, 把一个错误前提当成了事实。
       // 现在只给原始温度, 并把「会不会报警」明确指给 get_patrol_status。
       << "\"temp_warning_note\": \"本字段只给原始温度读数, 不含告警判断。"
       << "是否触发告警取决于巡检守护当前生效阈值, 请调用 get_patrol_status 查询。\""
       << "}]";
    return ss.str();
}

// -------------------------------------------------------------
// 工具 2: 查询当前 LED 状态 (读操作)
// -------------------------------------------------------------
// 采样一个时间窗内「亮」的比例(0~100%)。
// 为什么不能直接回填瞬时 brightness: heartbeat 由内核 trigger 周期性翻转,
// 实测占空比只有 20~25%(灭相占 75% 以上), 单点读 0 的概率约 78%。
// 旧版直接把裸 brightness 给模型, 模型据此答「亮度 0（关闭）」,
// 与同一句里的「正常呼吸闪烁」自相矛盾 —— 这是采样假象, 不是灯灭了。
// 采样窗必须 >= 1.2 个最慢周期(heartbeat 约 1s): 20 x 60ms = 1.2s。
// 判读参考(实测): heartbeat 20~25% / 用户态爆闪约 50% / 常亮 100% / 关闭 0%。
static int sample_brightness_duty_pct(int samples, int interval_us) {
    int hi = 0;
    for (int i = 0; i < samples; ++i) {
        std::string s = read_file_string("/sys/class/leds/work/brightness");
        if (!s.empty() && s != "0") hi++;
        usleep(interval_us);
    }
    if (samples <= 0) return -1;
    return (int)((long)hi * 100 / samples);
}

std::string tool_get_led_status() {
    std::string mode = get_led_current_mode();
    std::string br = read_file_string("/sys/class/leds/work/brightness");

    // 周期驱动的模式(心跳/爆闪)只报占空比; 静态模式(常亮/关闭)才报瞬时亮度。
    bool periodic = (mode == "heartbeat" || mode == "alarm" || mode == "alarm_blink");
    int duty = periodic ? sample_brightness_duty_pct(20, 60000) : -1;

    std::string desc = (mode == "heartbeat" ? "正常呼吸闪烁"
                      : (mode == "alarm" ? "100ms急闪报警"
                      : (mode == "alarm_blink" ? "100ms急闪报警(用户态爆闪运行中)"
                      : (mode == "on" ? "常亮模式" : "熄灭关闭"))));

    std::stringstream ss;
    ss << "[{"
       << "\"led_name\": \"work\", "
       << "\"current_mode\": \"" << mode << "\", "
       << "\"description\": \"" << desc << "\", ";
    if (periodic) {
        ss << "\"brightness_duty_pct\": " << duty << ", "
           << "\"brightness_note\": \"该模式由内核触发器/用户态爆闪周期性翻转, 瞬时亮度读数为 0 属正常"
              "(心跳的灭相占 75% 以上), 不代表关闭。判定请看 brightness_duty_pct: "
              "心跳约 20~25%, 爆闪报警约 50%, 常亮 100%, 关闭 0%。\"";
    } else {
        ss << "\"brightness\": " << (br.empty() ? "0" : br);
    }
    ss << "}]";
    return ss.str();
}

// -------------------------------------------------------------
// 工具 3: 控制板载物理 LED 执行器 (写操作, P0 加固版)
//   - 模式白名单校验, 非法值不触碰任何 sysfs 节点
//   - 每一步写入都检查结果, 任一失败立即上报 failed_node
//   - 写后回读 actual_mode / brightness, 与请求不符则报 readback_mismatch
//
//   硬件事实(实测): 本板内核 5.10.110 出厂未编 CONFIG_LEDS_TRIGGER_TIMER,
//   trigger 列表里没有 timer, 写 "timer" 返回 EINVAL(旧的静默假成功即来源于此)。
//   因此 alarm 模式改为用户态爆闪: fork 一个 setsid 守护子进程,
//   以 100ms 周期翻转 brightness; 切换到其他模式时先 kill 该子进程。
// -------------------------------------------------------------
#define LED_ALARM_PID_FILE "/tmp/edgevision_led_alarm.pid"
#define LED_ALARM_PERIOD_US 100000 // 100ms

// 判定用户态爆闪子进程是否存活。pid 文件由本进程(control_led alarm)与
// 巡检守护(edgevision_patrol_daemon)共用, 因此这里读到 alive 也可能是守护在闪灯
// —— 对只读查询来说这正是我们想要的: 无论谁在闪, 物理上就是报警态。
static bool led_user_blink_alive() {
    std::ifstream pf(LED_ALARM_PID_FILE);
    if (!pf.is_open()) return false;
    pid_t pid = 0;
    pf >> pid;
    pf.close();
    if (pid <= 1) return false;
    // kill(pid,0) 成功仅代表"有权限发信号且进程存在", 还需排除僵尸与 pid 复用:
    // 读 /proc/<pid>/cmdline 确认仍是那个 while 循环爆闪命令。
    if (kill(pid, 0) != 0) {
        // 进程已死但 pid 文件残留(实测: 回归脚本收尾/异常退出会留下陈旧 pid 文件)。
        // 顺手清掉, 避免文件长期堆积误导人工排查。
        ::unlink(LED_ALARM_PID_FILE);
        return false;
    }
    std::string cmd = read_file_string("/proc/" + std::to_string((long)pid) + "/cmdline");
    if (cmd.find("brightness") == std::string::npos) {
        // pid 被内核复用给了别的进程 —— 同样视为爆闪已停, 并清掉陈旧 pid 文件
        ::unlink(LED_ALARM_PID_FILE);
        return false;
    }
    return true;
}

// 停掉 alarm 爆闪子进程(若在跑)。返回 true = 确认已停(或本就没在跑)
static bool led_alarm_stop() {
    std::ifstream pf(LED_ALARM_PID_FILE);
    if (!pf.is_open()) return true;
    pid_t pid = 0;
    pf >> pid;
    pf.close();
    if (pid <= 1) return true;
    if (kill(pid, SIGTERM) == 0) {
        // 给子进程一点时间退出, 避免竞态残留
        for (int i = 0; i < 20; ++i) {
            if (kill(pid, 0) != 0) break;
            usleep(10000);
        }
        if (kill(pid, 0) == 0) kill(pid, SIGKILL); // 兜底强杀
    }
    unlink(LED_ALARM_PID_FILE);

    // 兜底: 无论 pid 文件状态如何, 都把 LED 拉回已知态, 防止爆闪残留
    write_file_string("/sys/class/leds/work/trigger", "none");
    write_file_string("/sys/class/leds/work/brightness", "0");
    return true;
}

// alarm 爆闪子进程主体: 100ms 亮 / 100ms 灭循环。
// 必须用 exec (/bin/sh 循环) 而不是在本进程内直接循环:
// fork 会继承父进程(RKLLM Agent)的全部 NPU 内存映射与设备 fd,
// 子进程不死就会把 NPU 内存钉死, 导致后续 rkllm_init 申请 205MB NPU 内存失败
// (实测 errno 14 Bad address)。exec 重建地址空间, 彻底释放继承的映射。
static const char* LED_ALARM_SH_CMD =
    "while true; do"
    " echo 255 > /sys/class/leds/work/brightness; sleep 0.1;"
    " echo 0 > /sys/class/leds/work/brightness; sleep 0.1;"
    " done";

// 启动 alarm 爆闪子进程。返回 true = 子进程成功起来并确认在闪
static bool led_alarm_start(std::string& err_node) {
    // 前置: trigger 必须先切到 none(heartbeat 等 trigger 会覆盖 brightness)
    if (!write_file_string("/sys/class/leds/work/trigger", "none")) {
        err_node = "/sys/class/leds/work/trigger";
        return false;
    }
    // 幂等: 若已有爆闪进程, 先停
    led_alarm_stop();

    pid_t pid = fork();
    if (pid < 0) {
        err_node = "fork()";
        return false;
    }
    if (pid == 0) {
        // 子进程: 脱离会话 + exec, 父进程退出后继续闪, 且不持有 NPU 映射
        setsid();
        // 【必须】把 0/1/2 全部重定向到 /dev/null:
        // 否则子进程继承父进程的 stdout/stderr 管道, 即使父进程已退出,
        // 管道写端仍被这个永不退出的 while 循环持有 → 上游(回归脚本/ssh/
        // shell 管道)永远读不到 EOF, 表现为"命令卡死不返回"直到超时强杀。
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDOUT_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > STDERR_FILENO) close(devnull);
        }
        execl("/bin/sh", "sh", "-c", LED_ALARM_SH_CMD, (char*)nullptr);
        _exit(1); // exec 失败才会到这里
    }
    // 父进程: 记录 pid, 稍等确认子进程活着
    std::ofstream pf(LED_ALARM_PID_FILE);
    pf << pid;
    pf.close();
    usleep(50000); // 50ms 后确认子进程没有立即暴毙
    if (kill(pid, 0) != 0) {
        err_node = "/sys/class/leds/work/brightness";
        unlink(LED_ALARM_PID_FILE);
        return false;
    }
    return true;
}

// JSON 字符串转义(回填给 RKLLM 的 JSON 不能出现裸引号/反斜杠)
static std::string json_escape(const std::string& in) {
    std::string out;
    out.reserve(in.size() + 8);
    for (unsigned char c : in) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) { // 其余控制字符直接丢弃, 保证 JSON 合法
                    continue;
                }
                out += (char)c;
        }
    }
    return out;
}

std::string tool_control_led(const std::string& mode_raw) {
    const std::string led_base     = "/sys/class/leds/work";
    const std::string trigger_path = led_base + "/trigger";
    const std::string bright_path  = led_base + "/brightness";
    const std::string delay_on     = led_base + "/delay_on";
    const std::string delay_off    = led_base + "/delay_off";

    // 去除首尾空白, 得到模型实际请求的模式原文
    std::string clean_mode = mode_raw;
    while (!clean_mode.empty() && (clean_mode.back() == '\n' || clean_mode.back() == '\r' || clean_mode.back() == ' ' || clean_mode.back() == '\t'))
        clean_mode.pop_back();
    while (!clean_mode.empty() && (clean_mode.front() == '\n' || clean_mode.front() == '\r' || clean_mode.front() == ' ' || clean_mode.front() == '\t'))
        clean_mode.erase(clean_mode.begin());

    std::stringstream ss;
    ss << "[{";

    // 0. --no-led 只读模式: 巡检守护拥有 LED 写权, Agent 一律拒绝且不碰任何 sysfs
    //    (放在白名单校验之前: 只读模式下即使合法模式也直接拒绝, 硬件零接触)
    if (g_no_led_mode) {
        ss << "\"success\": false, "
           << "\"error\": \"led_readonly_mode\", "
           << "\"note\": \"patrol daemon owns LED; agent is read-only\", "
           // 明确告诉模型别再换别的模式重试: 实测它会把 heartbeat/on/alarm/off 挨个试一遍,
           // 白白多跑 4 轮 NPU 推理(每轮约 10s)还污染上下文。
           << "\"hint\": \"do NOT retry control_led with another mode; "
              "the gate rejects every mode in read-only mode\"}]";
        return ss.str();
    }

    // 1. 白名单校验: 非法模式绝不写任何 sysfs
    if (clean_mode != "heartbeat" && clean_mode != "alarm" && clean_mode != "on" && clean_mode != "off") {
        ss << "\"success\": false, "
           << "\"error\": \"invalid_mode\", "
           << "\"requested_mode\": \"" << json_escape(mode_raw) << "\"";
        ss << "}]";
        return ss.str();
    }

    // 2. 逐步写入 + 检查返回值
    //    off  = trigger none    + brightness 0
    //    on   = trigger none    + brightness 255 (回读报实际值)
    //    alarm= 用户态爆闪子进程 100ms 周期翻转 brightness (本内核无 timer trigger)
    //    heartbeat = trigger heartbeat
    if (clean_mode == "alarm") {
        std::string err_node;
        if (!led_alarm_start(err_node)) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << err_node << "\"}]";
            return ss.str();
        }
    } else if (clean_mode == "on") {
        led_alarm_stop(); // 先停掉可能存在的爆闪, 再切模式
        // 先熄 trigger 再写亮度, 避免受旧 trigger 干扰; 默认亮度 255
        if (!write_file_string(trigger_path, "none")) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << trigger_path << "\"}]";
            return ss.str();
        }
        if (!write_file_string(bright_path, "255")) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << bright_path << "\"}]";
            return ss.str();
        }
    } else if (clean_mode == "off") {
        led_alarm_stop();
        // off = trigger none + brightness 0, 两者都写, 只清 trigger 会被 default-on 亮度残留点亮
        if (!write_file_string(trigger_path, "none")) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << trigger_path << "\"}]";
            return ss.str();
        }
        if (!write_file_string(bright_path, "0")) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << bright_path << "\"}]";
            return ss.str();
        }
    } else { // heartbeat
        led_alarm_stop();
        if (!write_file_string(trigger_path, "heartbeat")) {
            ss << "\"success\": false, \"error\": \"sysfs_write_failed\", \"failed_node\": \"" << trigger_path << "\"}]";
            return ss.str();
        }
    }

    // 3. 写后回读, 上报实际状态并与请求比对
    std::string actual_mode = get_led_current_mode();
    std::string br_str      = read_file_string(bright_path);
    int brightness = 0;
    if (!br_str.empty()) brightness = atoi(br_str.c_str());

    // 白名单语义态 -> sysfs 回读态的期望映射
    //   on  -> none(常亮靠 brightness 保持)   off -> none + 0
    //   alarm -> 爆闪子进程在跑, 回读呈 none+瞬时亮度, 以 pid 活性为准
    bool mismatch = false;
    if (clean_mode == "alarm") {
        std::ifstream pf(LED_ALARM_PID_FILE);
        pid_t apid = 0;
        pf >> apid;
        pf.close();
        if (apid <= 1 || kill(apid, 0) != 0) mismatch = true; // 爆闪进程没活着 = alarm 未生效
        if (!mismatch) {
            actual_mode = "alarm";
            brightness = -1; // 爆闪中, 瞬时亮度无意义, 用字符串报
        }
    } else {
        if (clean_mode == "heartbeat" && actual_mode != "heartbeat") mismatch = true;
        if (clean_mode == "on" && !(actual_mode == "on" && brightness > 0)) mismatch = true;
        if (clean_mode == "off" && !(actual_mode == "off" || (actual_mode == "on" && brightness == 0))) mismatch = true;
    }

    ss << "\"success\": " << (mismatch ? "false" : "true") << ", "
       << "\"requested_mode\": \"" << clean_mode << "\", "
       << "\"actual_mode\": \"" << actual_mode << "\", ";
    if (brightness >= 0) ss << "\"brightness\": " << brightness;
    else ss << "\"brightness\": \"blinking(100ms)\"";
    if (mismatch) ss << ", \"warning\": \"readback_mismatch\"";
    ss << "}]";
    return ss.str();
}

// -------------------------------------------------------------
// 工具 4: 视觉检测数据采集 (从本地 9000 端口抓取最新目标)
// -------------------------------------------------------------
#define MAX_BBOXES 10
#pragma pack(push, 1)
struct BBox {
    int32_t class_id;
    float   score;
    float   x, y, w, h;
};
struct DetectionHeader {
    uint32_t frame_id;
    uint32_t bbox_count;
};
struct FrameResult {
    DetectionHeader header;
    BBox boxes[MAX_BBOXES];
};
#pragma pack(pop)

static const char* COCO80_NAMES[] = {
    "person", "bicycle", "car", "motorcycle", "airplane", "bus", "train", "truck", "boat", "traffic light",
    "fire hydrant", "stop sign", "parking meter", "bench", "bird", "cat", "dog", "horse", "sheep", "cow",
    "elephant", "bear", "zebra", "giraffe", "backpack", "umbrella", "handbag", "tie", "suitcase", "frisbee",
    "skis", "snowboard", "sports ball", "kite", "baseball bat", "baseball glove", "skateboard", "surfboard", "tennis racket", "bottle",
    "wine glass", "cup", "fork", "knife", "spoon", "bowl", "banana", "apple", "sandwich", "orange",
    "broccoli", "carrot", "hot dog", "pizza", "donut", "cake", "chair", "couch", "potted plant", "bed",
    "dining table", "toilet", "tv", "laptop", "mouse", "remote", "keyboard", "cell phone", "microwave", "oven",
    "toaster", "sink", "refrigerator", "book", "clock", "vase", "scissors", "teddy bear", "hair drier", "toothbrush"
};

// 从 9000 网关收满一帧 248 字节 FrameResult
// 返回值: 0=收满成功; -1=连接失败; -2=收满前超时; -3=收满前连接断开(半帧)
static int recv_full_frame(FrameResult& frame) {
    int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return -1;

    struct timeval tv;
    tv.tv_sec  = 0;
    tv.tv_usec = 80000; // 80ms 单次 recv 超时
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof tv);

    struct sockaddr_in serv_addr;
    memset(&serv_addr, 0, sizeof(serv_addr));
    serv_addr.sin_family = AF_INET;
    serv_addr.sin_port   = htons(9000);
    inet_pton(AF_INET, "127.0.0.1", &serv_addr.sin_addr);

    if (connect(sock, (struct sockaddr*)&serv_addr, sizeof(serv_addr)) < 0) {
        close(sock);
        return -1; // 网关离线
    }

    // 循环 recv 直到收满 sizeof(FrameResult), 防止单次 recv 拿到半帧
    char* buf = reinterpret_cast<char*>(&frame);
    size_t total = 0;
    while (total < sizeof(FrameResult)) {
        ssize_t n = recv(sock, buf + total, sizeof(FrameResult) - total, 0);
        if (n > 0) {
            total += (size_t)n;
            continue;
        }
        if (n == 0) { // 对端 orderly shutdown -> 半帧
            close(sock);
            return -3;
        }
        // n < 0: 超时(EAGAIN) 或真错误
        close(sock);
        if (total > 0) return -3; // 收了一半断流/超时
        return -2;                // 一字节都没收到, 视为超时
    }
    close(sock);
    return 0;
}

std::string tool_get_vision_telemetry() {
    FrameResult f1;
    int r1 = recv_full_frame(f1);
    if (r1 == -1) {
        return "[{\"status\": \"offline\", \"msg\": \"EdgeVision NPU vision gateway (port 9000) is currently offline or standby\"}]";
    }
    if (r1 == -2) {
        return "[{\"status\": \"timeout\", \"msg\": \"Connected to vision gateway but no frame data arrived within timeout\"}]";
    }
    if (r1 == -3) {
        return "[{\"status\": \"partial_frame\", \"msg\": \"Frame stream broke before a full 248-byte frame arrived\"}]";
    }

    // bbox_count 越界校验: 超过 MAX_BBOXES 视为畸形帧, 只报头不读框, 严禁越界读
    uint32_t raw_count = f1.header.bbox_count;
    if (raw_count > MAX_BBOXES) {
        std::stringstream ss;
        ss << "[{\"status\": \"malformed_frame\", "
           << "\"frame_id\": " << f1.header.frame_id << ", "
           << "\"bbox_count\": " << raw_count
           << ", \"msg\": \"bbox_count exceeds protocol limit, detections dropped\"}]";
        return ss.str();
    }

    // 双采样判新鲜: 立即重连再抓一帧, 比较 frame_id
    //   两次成功且 frame_id 相同 -> fresh=false (网关可能停推)
    //   两次成功且 frame_id 不同 -> fresh=true  (数据流活跃)
    //   第二次失败              -> fresh=unknown (以第一次为准)
    FrameResult f2;
    int r2 = recv_full_frame(f2);
    const char* fresh = "unknown";
    if (r2 == 0) {
        fresh = (f2.header.frame_id != f1.header.frame_id) ? "true" : "false";
    }

    std::stringstream ss;
    ss << "[{"
       << "\"status\": \"online\", "
       << "\"frame_id\": " << f1.header.frame_id << ", "
       << "\"fresh\": \"" << fresh << "\", "
       << "\"detected_count\": " << raw_count << ", "
       << "\"detections\": [";
    for (uint32_t i = 0; i < raw_count; ++i) {
        if (i > 0) ss << ", ";
        int cid = f1.boxes[i].class_id;
        std::string name = (cid >= 0 && cid < 80) ? COCO80_NAMES[cid] : "unknown";
        ss << "{\"class\": \"" << name << "\", \"confidence\": " << f1.boxes[i].score
           << ", \"x\": " << f1.boxes[i].x << ", \"y\": " << f1.boxes[i].y
           << ", \"w\": " << f1.boxes[i].w << ", \"h\": " << f1.boxes[i].h << "}";
    }
    ss << "]}]";
    return ss.str();
}

// -------------------------------------------------------------
// 工具 5: 读取巡检守护事件日志 (task-6: Agent 只读不写灯, 研判靠读守护黑匣子)
//   来源: /root/patrol/patrol_events.log (黑匣子全量)
//        /root/patrol/llm_pending.jsonl  (慢层契约, 仅 PERSON_ALERT/THERMAL_ALERT/RECOVER)
//   日志可能被 logrotate 轮转成 .1 (每份可达 5MB+), 因此严禁整文件读进内存:
//   用 seekg 从文件尾部只回退 (tail_n_lines * MAX_LINE_BYTES) 字节再取尾部 N 行。
//   两文件按 ts 排序合并去重后取最近 tail 条, 每条输出 ts/type/summary。
// -------------------------------------------------------------
#define PATROL_EVENT_LOG  "/root/patrol/patrol_events.log"
#define PATROL_LLM_LOG    "/root/patrol/llm_pending.jsonl"
#define PATROL_MAX_LINE_BYTES 1024 // 单行超过 1KB 视为畸形截断, 跳过

// 从文件尾部取最后 n 行(可能不足)。文件不存在/为空返回空列表。
// 只回退 n * PATROL_MAX_LINE_BYTES 字节, 内存占用 O(n), 与文件总大小无关。
static std::vector<std::string> read_tail_lines(const char* path, int n) {
    std::vector<std::string> lines;
    if (n <= 0) return lines;
    std::ifstream f(path, std::ios::binary);
    if (!f.is_open()) return lines; // 文件不存在: 调用方报 "no patrol events yet"

    f.seekg(0, std::ios::end);
    std::streamoff fsize = f.tellg();
    if (fsize <= 0) return lines;

    std::streamoff back_bytes = (std::streamoff)n * PATROL_MAX_LINE_BYTES;
    if (back_bytes > fsize) back_bytes = fsize;
    f.seekg(fsize - back_bytes, std::ios::beg);

    // 若回退点落在行中间, 丢弃第一个不完整行(读到第一个 \n 之前的部分)
    if (back_bytes < fsize) {
        std::string partial;
        std::getline(f, partial); // 丢弃
    }

    std::string line;
    while (std::getline(f, line)) {
        while (!line.empty() && (line.back() == '\r'))
            line.pop_back();
        if (line.empty() || line.size() >= PATROL_MAX_LINE_BYTES) continue; // 畸形行跳过
        lines.push_back(line);
    }
    if ((int)lines.size() > n)
        lines.erase(lines.begin(), lines.end() - n);
    return lines;
}

// 极简 JSON 行字段抽取: 找 "key":"value" 或 "key":123, 返回值字符串。
// 守护日志为受控机器生成(固定键序/无嵌套转义同名键), 字符串搜索足够可靠。
static std::string extract_json_field(const std::string& line, const char* key) {
    std::string pat = "\"" + std::string(key) + "\":";
    size_t p = line.find(pat);
    if (p == std::string::npos) return "";
    p += pat.size();
    // 跳过多余空白：JSON 里常见 "key": "value"（冒号后有空格）。
    // 不跳过的话 line[p] 是空格而不是引号，会误走下面的"数值字面量"分支，
    // 提取出带引号的原值（"heartbeat"），导致按值分支判断全部失效。
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
    if (p < line.size() && line[p] == '"') {
        size_t e = line.find('"', p + 1);
        if (e == std::string::npos) return "";
        return line.substr(p + 1, e - p - 1);
    }
    // 数值/布尔/null 字面量
    size_t e = line.find_first_of(",}", p);
    if (e == std::string::npos) e = line.size();
    std::string v = line.substr(p, e - p);
    while (!v.empty() && (v.front() == ' ')) v.erase(v.begin());
    while (!v.empty() && (v.back() == ' ')) v.pop_back();
    return v;
}

// -------------------------------------------------------------
// 工具 6: 读取巡检守护的「运行态」 (读操作)
//   与 get_patrol_events 的分工:
//     - get_patrol_events: 过去发生过什么(黑匣子/历史), 只能研判历史
//     - get_patrol_status: 现在谁在控灯、阈值多少、还活着吗(运行态), 决定「会不会报警」
//   为什么必须单开一个工具: 没有它时 Agent 只能拿到历史事件里那句「超过20C阈值」,
//   却无法区分这条是「正在生效」还是「三天前的旧记录」, 于是退回去用 prompt 里写死的
//   75C 默认值当当前阈值 —— 实测因此给出「44C 远低于 75C, 不会报警」的错误结论,
//   而当时守护正是用 20C 阈值在跑, 灯其实应该在闪。
// -------------------------------------------------------------
#define PATROL_STATE_FILE "/root/patrol/patrol_state.json"

static std::string tool_get_patrol_status() {
    std::string raw = read_file_string(PATROL_STATE_FILE);
    if (raw.empty()) {
        return "[{\"running\": false, \"reason\": \"state_file_missing\", "
               "\"verdict\": \"巡检守护从未启动或快照未生成, 当前没有任何进程会自动控制 LED, "
               "因此不会因温度/人员自动报警。\"}]";
    }

    // 新鲜度: updated_at 距今超过 stale_after_s 即判定失联。
    // 守护正常运行时每周期刷新一次; 被 kill -9 后文件就停住不再更新,
    // 这是「进程已死」唯一可靠的信号(锁文件也会随内核释放, 但没有时间戳可比)。
    // 手写 sscanf 解析而不上 strptime: strptime 要 _XOPEN_SOURCE 宏, 板上 g++ 下易踩未声明。
    long age_s = -1;
    std::string upd = extract_json_field(raw, "updated_at");
    if (!upd.empty()) {
        int Y = 0, M = 0, D = 0, h = 0, mi = 0, se = 0;
        if (sscanf(upd.c_str(), "%d-%d-%d %d:%d:%d", &Y, &M, &D, &h, &mi, &se) == 6) {
            struct tm tmv;
            memset(&tmv, 0, sizeof(tmv));
            tmv.tm_year = Y - 1900; tmv.tm_mon = M - 1; tmv.tm_mday = D;
            tmv.tm_hour = h; tmv.tm_min = mi; tmv.tm_sec = se;
            tmv.tm_isdst = -1;
            time_t t_event = mktime(&tmv);
            if (t_event != (time_t)-1) age_s = (long)(time(nullptr) - t_event);
        }
    }

    long stale_after = 15; // 兜底: 快照里没写就按 15s 判
    std::string sa = extract_json_field(raw, "stale_after_s");
    if (!sa.empty()) { long v = atol(sa.c_str()); if (v > 0) stale_after = v; }

    bool file_running = (extract_json_field(raw, "running").find("true") != std::string::npos);
    bool fresh        = (age_s >= 0 && age_s <= stale_after);

    // 双重校验: 时间戳新鲜 且 pid 还活着 才算真的在跑。
    // 只看时间戳会漏「进程刚死但快照还没过期」的两三个周期窗口;
    // 只看 pid 会漏「pid 被内核复用给了别的进程」。
    bool pid_alive = false;
    std::string pid_s = extract_json_field(raw, "pid");
    if (!pid_s.empty()) {
        pid_t pid = (pid_t)atol(pid_s.c_str());
        if (pid > 1 && kill(pid, 0) == 0) pid_alive = true;
    }
    bool running = file_running && fresh && pid_alive;

    std::string reason;
    if (!file_running)      reason = "daemon_stopped";
    else if (!fresh)        reason = "snapshot_stale";
    else if (!pid_alive)    reason = "pid_gone";
    else                    reason = "running";

    std::string state   = extract_json_field(raw, "state");
    std::string temp    = extract_json_field(raw, "soc_temp_c");
    std::string enter_c = extract_json_field(raw, "temp_enter_c");
    std::string exit_c  = extract_json_field(raw, "temp_exit_c");
    std::string score   = extract_json_field(raw, "person_score_th");
    std::string led     = extract_json_field(raw, "led");
    std::string mode    = extract_json_field(raw, "mode");
    std::string itv     = extract_json_field(raw, "interval_s");

    std::stringstream ss;
    ss << "[{"
       << "\"running\": " << (running ? "true" : "false") << ", "
       << "\"reason\": \"" << reason << "\", "
       << "\"snapshot_age_s\": " << (age_s < 0 ? -1 : age_s) << ", "
       << "\"pid\": " << (pid_s.empty() ? "0" : pid_s.c_str()) << ", "
       << "\"mode\": \"" << (mode.empty() ? "unknown" : mode.c_str()) << "\", "
       << "\"interval_s\": " << (itv.empty() ? "0" : itv.c_str()) << ", "
       // 这三个是「当前真正生效」的阈值, 必须与日志里历史事件的阈值区分开
       << "\"active_thresholds\": {"
       <<   "\"soc_temp_enter_c\": " << (enter_c.empty() ? "0" : enter_c.c_str()) << ", "
       <<   "\"soc_temp_exit_c\": " << (exit_c.empty() ? "0" : exit_c.c_str()) << ", "
       <<   "\"person_score\": " << (score.empty() ? "0" : score.c_str())
       << "}, "
       << "\"last_state\": \"" << (state.empty() ? "unknown" : state.c_str()) << "\", "
       << "\"soc_temp_c\": " << (temp.empty() || temp == "null" ? "0" : temp.c_str()) << ", "
       << "\"led_target\": \"" << (led.empty() ? "unknown" : led.c_str()) << "\", "
       << "\"updated_at\": \"" << upd << "\", "
       << "\"verdict\": \"";

    if (!running) {
        ss << "巡检守护当前未运行(" << reason << "), 没有任何进程会自动根据温度/人员切换 LED; "
              "LED 停留在守护最后一次写入的状态。设备温度本身仍可正常读取, 但不会自动报警。";
    } else if (state == "THERMAL_ALERT") {
        ss << "巡检守护正在运行, 且当前处于温度告警态: SOC 温度已超过 active_thresholds.soc_temp_enter_c, "
              "LED 应为报警快闪。";
    } else if (state == "PERSON_ALERT") {
        ss << "巡检守护正在运行, 且当前处于人员告警态, LED 应为报警快闪。";
    } else {
        ss << "巡检守护正在运行, 当前无告警, LED 应在心跳呼吸态。";
    }
    ss << "\"}]";
    return ss.str();
}

// -------------------------------------------------------------
// 子系统服务控制（systemctl 包装）
// -------------------------------------------------------------
// 执行命令并抓 stdout。只用于 systemctl 这类受控命令 ——
// 服务名来自下方枚举白名单，不接受模型自由输入，所以不存在注入面。
static std::string run_cmd(const std::string& cmd) {
    std::string out;
    FILE* f = popen(cmd.c_str(), "r");
    if (!f) return out;
    char buf[512];
    while (fgets(buf, sizeof(buf), f)) out += buf;
    pclose(f);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

// 端口/HTTP 探针：判断"服务真的能用"，而不是"systemd 认为它在跑"。
// 实测（2026-10-31）：NPU 内存不足时推流网关会先报 active，7 秒后才因模型加载失败退出；
// 那一刻 is-active 仍是 active —— Agent 于是对用户说"已打开"，用户连上去什么都没有。
static bool http_ok(const char* port, int tries) {
    for (int i = 0; i < tries; ++i) {
        std::string code = run_cmd(std::string("curl -s -o /dev/null -w '%{http_code}' "
                                               "--max-time 2 http://127.0.0.1:") + port + "/ 2>/dev/null");
        if (code == "200") return true;
        sleep(1);
    }
    return false;
}

static bool port_ok(const char* port, int tries) {
    for (int i = 0; i < tries; ++i) {
        std::string n = run_cmd(std::string("ss -tln 2>/dev/null | grep -c ':") + port + " '");
        if (!n.empty() && n != "0") return true;
        sleep(1);
    }
    return false;
}

struct ServiceEntry { const char* alias; const char* unit; const char* desc; };
static const ServiceEntry kServices[] = {
    {"dashboard", "edgevision-dashboard", "车辆实时检测看板 (HTTP :8090, 读 mp4 不占摄像头)"},
    {"gateway",   "edgevision",           "TCP 推流网关 (定长帧 :9000, 摄像头见 /etc/default/edgevision 或 drop-in)"},
    {"patrol",    "edgevision-patrol",    "巡检守护 (快层, 纯 C 循环, 不占 NPU)"},
    {"voice",     "voice-gateway",        "语音交互网关 (本体: ASR + Agent + TTS)"},
    // 2026-11-12 新增：8080 摄像头实时预览。
    // 在此之前它是**手动进程**（./w4_edgevision_preview_real /dev/video83 0.25），
    // Agent 完全管不到 —— 用户说"打开预览"只能得到一句"请自己敲命令"。
    {"preview",   "edgevision-preview",   "摄像头实时预览 (HTTP :8080, MJPEG + 3D 框 + BEV 雷达)"},
    // 2026-11-12 新增：8090 看板的**摄像头模式**（原 8090 只跑 mp4）。
    // 为什么要两个：mp4 模式和摄像头模式效果不同（摄像头模式有真 3D 框 + 距离标注，
    // 实测 29.5 fps，比 mp4 还快），而 --cam 参数原先没接进 unit，
    // Agent 只能开 mp4。两个独立 unit 让用户能明确选"视频"还是"摄像头"。
    {"dashboard_cam", "edgevision-dashboard-cam", "车辆检测看板-摄像头模式 (HTTP :8090, 真 3D 框 + BEV 雷达)"},
    // 2026-12-09 新增：云台追踪。
    // 为什么这次必须进服务表：2026-11-12 那次 Agent 自杀事故的根因就是
    // **服务表里没有舵机**，模型只能从 6 个里挑一个最像的，挑中了 voice。
    // 把它放进表里是"根因级"的修法；只在 prompt 里写"不许调"是"症状级"的。
    // 操作云台用专用工具 control_gimbal（追哪类/回中/指角度），
    // 这里的 alias 只负责 start/stop/status 这个进程。
    {"gimbal",    "gimbal-tracker",       "云台追踪 (2轴舵机 + NPU 检测 + :9101 控制面, 独占摄像头)"},
};
static const int kServiceCount = (int)(sizeof(kServices) / sizeof(kServices[0]));

// 板子自己的局域网 IP。工具返回里要带上，否则模型会编 "localhost" ——
// 用户在**另一台电脑**上开浏览器，localhost 指向他自己的机器，必然打不开。
static std::string local_ip() {
    static std::string cached;
    if (!cached.empty()) return cached;
    cached = run_cmd("hostname -I 2>/dev/null | awk '{print $1}'");
    if (cached.empty()) cached = "127.0.0.1";
    return cached;
}

// 判断"我是不是语音网关拉起的子进程"（父进程 comm 为 voice_gateway）。
// 这个区分决定了 voice 的 start/stop 语义：
//   在网关内 → 说的是"我自己"，stop 要延迟自杀
//   在控制台里 → 说的是"另一个进程"，且控制台自己占着 NPU，必须先让出
static bool in_voice_gateway() {
    std::ifstream f("/proc/" + std::to_string((long)getppid()) + "/comm");
    std::string comm;
    if (!(f >> comm)) return false;
    return comm.find("voice_gateway") != std::string::npos;
}

// -------------------------------------------------------------
// 摄像头争用检测（2026-11-12）
// -------------------------------------------------------------
// 为什么必须在 Agent 层做，而不是靠 systemd 的 Conflicts=：
//   preview(8080) 与 gateway(9000) 抢同一个 V4L2 设备。
//   靠 Conflicts= 会在"用户只想看预览"时静默 stop 掉 7×24 网关 ——
//   用户完全不知道自己的推流断了。这正是本项目最忌讳的"悄悄改变状态"。
//   所以改成：启动前主动探测，把冲突如实告诉用户，让用户决定。
//
// 探针用 fuser 而不是 pgrep：
//   设备真正被谁 open 着，只有 V4L2 说得清。pgrep 只能猜"进程在不在"，
//   猜不到"它开的是哪个设备"。
static std::string cam_holder(const char* dev) {
    // fuser 把 PID 打到 stderr，且以空格分隔；无占用时返回空串
    std::string pids = run_cmd(std::string("fuser ") + dev + " 2>/dev/null");
    while (!pids.empty() && (pids.back() == ' ' || pids.back() == '\n')) pids.pop_back();
    while (!pids.empty() && pids.front() == ' ') pids.erase(pids.begin());
    return pids;
}

// 取某服务当前命令行里用的摄像头设备（从 /proc/<pid>/cmdline 读真值，
// 不去解析 unit 文件 —— unit 可能被 drop-in 覆盖，解析文件容易读到旧值）。
static std::string service_cam(const char* unit) {
    std::string pids = run_cmd(std::string("systemctl show -p MainPID --value ") + unit + " 2>/dev/null");
    if (pids.empty() || pids == "0") return "";
    std::string path = "/proc/" + pids + "/cmdline";
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::string raw;
    char c;
    while (f.get(c)) raw += (c == '\0' ? ' ' : c);
    size_t p = raw.find("/dev/video");
    if (p == std::string::npos) return "";
    size_t e = raw.find(' ', p);
    return raw.substr(p, (e == std::string::npos) ? std::string::npos : e - p);
}

// preview 自己的设备从 EnvironmentFile 读（它可能还没启动，没有 PID 可查）
static std::string preview_cam_from_env() {
    std::ifstream f("/etc/default/edgevision-preview");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("PREVIEW_CAM=", 0) == 0) {
            std::string v = line.substr(12);
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
    }
    return "/dev/video83";   // 与 default 文件保持一致的兜底
}

// 8090 看板摄像头模式的设备，同样从 EnvironmentFile 读。
// 注意它可能压根就是 mp4 模式 —— 但那个走的是另一个 unit（edgevision-dashboard），
// 这里的 unit 只用于摄像头模式，所以 DASH_CAM 为空时才回退。
static std::string dashboard_cam_from_env() {
    std::ifstream f("/etc/default/edgevision-dashboard-cam");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("DASH_CAM=", 0) == 0) {
            std::string v = line.substr(9);
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
    }
    return "/dev/video83";
}

// 云台追踪读的摄像头设备，同样从 EnvironmentFile 读。
// 为什么不能复用 service_cam("edgevision")：gimbal 有自己的 /etc/default 文件，
// 两者可以是不同设备（实测就是 —— 网关用 video83，云台也用 video83，
// 但如果哪天把网关挪到 video81，这里不能跟着变）。
static std::string gimbal_cam_from_env() {
    std::ifstream f("/etc/default/gimbal-tracker");
    std::string line;
    while (std::getline(f, line)) {
        if (line.rfind("GIMBAL_CAM=", 0) == 0) {
            std::string v = line.substr(11);
            while (!v.empty() && (v.back() == '\r' || v.back() == ' ')) v.pop_back();
            return v;
        }
    }
    return "/dev/video83";
}

std::string tool_control_service(const std::string& name, const std::string& action) {
    const ServiceEntry* svc = nullptr;
    for (int i = 0; i < kServiceCount; ++i)
        if (name == kServices[i].alias) { svc = &kServices[i]; break; }

    if (!svc)
        return "[{\"success\": false, \"error\": \"unknown_service\", "
               "\"note\": \"可用服务: dashboard / gateway / patrol / voice\"}]";
    if (action != "start" && action != "stop" && action != "status")
        return "[{\"success\": false, \"error\": \"invalid_action\", "
               "\"note\": \"只接受 start / stop / status\"}]";

    std::stringstream ss;
    ss << "[{\"service\": \"" << svc->alias << "\", \"unit\": \"" << svc->unit
       << "\", \"action\": \"" << action << "\", \"description\": \"" << svc->desc << "\", ";

    // ---- 自我指涉：语音网关把自己的启停当成"另一个服务"会出三种错 ----
    // ① 在网关内说 stop：等于杀掉正在说话的自己 → 先回应，3 秒后再执行
    // ② 在网关内说 start：它本来就在跑 → 直接说"已经在运行"
    // ③ 在手动控制台里说 start：控制台自己占着 2 GB NPU，再起网关必定 errno 14
    //    → 交接：本进程先退出释放 NPU，8 秒后由 systemd 拉起网关
    //
    // 两种启动方式都要覆盖：
    //   systemd 托管 → systemctl stop
    //   voice_start.sh 手动起 → systemctl 停不掉，必须 pkill
    if (std::string(svc->alias) == "voice") {
        const bool inside = in_voice_gateway();
        const bool alive  = (run_cmd("systemctl is-active voice-gateway 2>&1") == "active") ||
                            !run_cmd("pgrep -x voice_gateway 2>/dev/null").empty();

        if (action == "start" && (inside || alive)) {
            ss << "\"success\": true, \"active\": \"active\", \"already\": true, "
               << "\"note\": \"语音助手已经在运行，不需要再启动。\"}]";
            return ss.str();
        }

        if (action == "start" && !inside) {
            pid_t pid = fork();
            if (pid == 0) {
                setsid();                          // 脱离会话：父进程退出不影响自己
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                sleep(8);                          // 等本进程把 2 GB NPU 映射释放干净
                execl("/bin/systemctl", "systemctl", "start", svc->unit, (char*)nullptr);
                _exit(0);
            }
            g_stop = 1;                            // 主循环退出 → rkllm_destroy 释放 NPU
            ss << "\"success\": true, \"active\": \"handover\", \"handover\": true, "
               << "\"note\": \"控制权交接中：本控制台即将退出以释放 NPU，8 秒后语音助手自动启动"
               << "(约需 70 秒就绪，之后直接喊「小瑞」)。\"}]";
            return ss.str();
        }

        if (action == "stop" && !inside && !alive) {
            ss << "\"success\": true, \"active\": \"inactive\", \"already\": true, "
               << "\"note\": \"语音助手本来就没在运行。\"}]";
            return ss.str();
        }

        // 控制台里 stop：立即停，并且**按 pid 兜底**。
        // 为什么不能只靠 systemctl：voice_start.sh 手动起的实例 systemd 管不到，
        // systemctl stop 返回 0、is-active 也是 inactive，于是报"已停止"——但实际上进程还活着（假成功）。
        // 也不用 pkill -f：run_cmd 的 sh 命令行里含同样的字符串，会误杀自己（第 9 条）。
        if (action == "stop" && !inside && alive) {
            run_cmd("systemctl stop voice-gateway 2>&1");
            for (int i = 0; i < 12; ++i) {
                std::string pids = run_cmd("pgrep -x voice_gateway 2>/dev/null");
                if (pids.empty()) break;
                std::stringstream ps(pids);
                std::string one;
                while (ps >> one) {
                    pid_t p = (pid_t)atoi(one.c_str());
                    if (p > 0) kill(p, SIGTERM);
                }
                sleep(1);
            }
            bool gone = run_cmd("pgrep -x voice_gateway 2>/dev/null").empty();
            ss << "\"success\": " << (gone ? "true" : "false")
               << ", \"active\": \"" << (gone ? "inactive" : "active") << "\", \"note\": \""
               << (gone ? "语音助手已停止。" : "停止失败，进程仍在运行。") << "\"}]";
            return ss.str();
        }

        if (action == "stop" && inside) {
            pid_t pid = fork();
            if (pid == 0) {
                setsid();                          // 脱离会话：父进程死了不影响自己
                int dn = open("/dev/null", O_RDWR);
                if (dn >= 0) { dup2(dn, 0); dup2(dn, 1); dup2(dn, 2); if (dn > 2) close(dn); }
                sleep(3);
                execl("/bin/sh", "sh", "-c",
                      "systemctl stop voice-gateway 2>/dev/null; pkill -TERM -f voice_gatewa",
                      (char*)nullptr);
                _exit(0);
            }
            ss << "\"success\": true, \"active\": \"active\", "
               << "\"note\": \"将在 3 秒后关闭语音网关(包含我自己)。这是预期行为，会说完整句话再退出。\"}]";
            return ss.str();
        }
        // 控制台里 stop 且网关在跑：交给下面的通用路径（systemctl stop 是真有效的）
    }

    // 记录操作前的状态：用来区分"真的停了"和"本来就没在跑"。
    // 否则 systemctl stop 一个未运行的服务也返回 0，会被报成"已停止"（假成功）。
    std::string prev = (action == "status")
                     ? "" : run_cmd(std::string("systemctl is-active ") + svc->unit + " 2>&1");

    // ---- 摄像头争用前置检查（只对 preview / gateway / dashboard_cam 有意义）----
    // 这三个服务抢同一个 V4L2 设备。硬启动会导致：
    //   ① 后启动的那个 open() 成功但永远 DQBUF 不到帧（静默假死，最坑）
    //   ② 或直接花屏/掉帧
    // 所以先探测"目标设备现在被谁占着"，占着就直接拒绝并说明怎么办，
    // 绝不静默 stop 掉另一个服务。
    if (action == "start") {
        const std::string alias = svc->alias;
        const bool uses_cam = (alias == "preview" || alias == "gateway" ||
                               alias == "dashboard_cam" || alias == "gimbal");
        if (uses_cam) {
            std::string want_dev;
            if (alias == "preview")            want_dev = preview_cam_from_env();
            else if (alias == "dashboard_cam") want_dev = dashboard_cam_from_env();
            else if (alias == "gimbal")        want_dev = gimbal_cam_from_env();
            else                               want_dev = service_cam("edgevision");

            // 目标设备标定不出来时不做拦截（可能是改成 mp4 文件了，不再抢摄像头）
            if (!want_dev.empty() && want_dev.rfind("/dev/video", 0) == 0) {
                std::string holder = cam_holder(want_dev.c_str());
                // 自己已经在跑时 holder 里会有自己的 PID —— 那不算冲突
                std::string self_pids;
                {
                    std::string p = run_cmd(std::string("systemctl show -p MainPID --value ")
                                            + svc->unit + " 2>/dev/null");
                    if (!p.empty() && p != "0") self_pids = p;
                }
                bool conflict = false;
                if (!holder.empty()) {
                    if (self_pids.empty() || holder.find(self_pids) == std::string::npos)
                        conflict = true;
                }

                if (conflict) {
                    // 查清"是谁占着"，好让回答具体可操作
                    std::string by = "未知进程";
                    const char* cands[] = {"edgevision", "edgevision-preview",
                                           "edgevision-dashboard-cam", "gimbal-tracker"};
                    for (const char* c : cands) {
                        if (run_cmd(std::string("systemctl is-active ") + c + " 2>&1") == "active") {
                            by = std::string("服务 ") + c;
                            break;
                        }
                    }
                    // 告诉用户该停谁：把"占着摄像头的那个"翻成它的别名
                    std::string other_alias = "gateway";
                    if (by.find("edgevision-preview") != std::string::npos)         other_alias = "preview";
                    else if (by.find("edgevision-dashboard-cam") != std::string::npos) other_alias = "dashboard_cam";
                    else if (by.find("gimbal-tracker") != std::string::npos)        other_alias = "gimbal";

                    ss << "\"success\": false, \"error\": \"camera_busy\", "
                       << "\"camera\": \"" << want_dev << "\", "
                       << "\"held_by\": \"" << by << "\", "
                       << "\"holder_pids\": \"" << holder << "\", "
                       << "\"note\": \"" << want_dev << " 已被 " << by << " 占用，"
                       << "无法启动 " << alias << "。这几个服务抢同一个摄像头，物理上不能同时开。"
                       << "需要先停掉它（control_service name=" << other_alias
                       << " action=stop），再启动本服务。我不会替你自动停——"
                       << "停掉 7×24 推流/预览会造成你看不到的断流。\"}]";
                    return ss.str();
                }
            }
        }

        // 8090 端口冲突：dashboard(mp4) 与 dashboard_cam 同端口，物理上不能共存
        // unit 里虽写了 Conflicts=（systemd 会处理），但那是**静默 stop**，
        // 用户不知道自己的 mp4 看板被顶掉了。所以这里先拦一道，让用户自己决定。
        if (alias == "dashboard" || alias == "dashboard_cam") {
            const char* other = (alias == "dashboard") ? "edgevision-dashboard-cam"
                                                       : "edgevision-dashboard";
            const char* other_alias = (alias == "dashboard") ? "dashboard_cam" : "dashboard";
            if (run_cmd(std::string("systemctl is-active ") + other + " 2>&1") == "active") {
                ss << "\"success\": false, \"error\": \"port_busy\", "
                   << "\"port\": 8090, \"held_by\": \"服务 " << other << "\", "
                   << "\"note\": \"8090 端口已被 " << other << " 占用（它可能是 mp4 模式或摄像头模式，"
                   << "两者同端口）。要切换得先停掉它（control_service name=" << other_alias
                   << " action=stop）。我不会自动停——否则你会看到看板突然变成另一种输入源。\"}]";
                return ss.str();
            }
        }
    }

    std::string out = run_cmd("systemctl " + action + " " + svc->unit + " 2>&1");

    // ★ start 前先 reset-failed（2026-12-09 实测踩到）。
    //
    //   gimbal-tracker 有 StartLimitBurst=5 / StartLimitIntervalSec=120。
    //   相机节点变了 → 连续失败 5 次 → systemd 进入 "Start request repeated
    //   too quickly" 状态 → **之后连手动 start 都直接失败**，
    //   用户说"开启"，得到的永远是"起不来"，而且状态是 failed 不是 inactive。
    //
    //   这时必须 reset-failed 才能重新尝试。放在 start **失败之后**做重试，
    //   而不是无条件先 reset —— 否则会把 start 限流这个保护机制废掉
    //   （它本来就是为了防止"相机坏了无限重启刷爆 journal"）。
    if (action == "start" && out.find("repeated too quickly") != std::string::npos) {
        run_cmd(std::string("systemctl reset-failed ") + svc->unit + " 2>&1");
        out = run_cmd("systemctl " + action + " " + svc->unit + " 2>&1");
    }

    // start/stop 是异步的：systemctl 返回不代表服务真的起来了。
    // 等 3 秒再查真实状态，否则会把"启动失败"报成成功（LED trigger 那次的教训）。
    if (action != "status") sleep(3);
    std::string active = run_cmd(std::string("systemctl is-active ") + svc->unit + " 2>&1");

    bool ok;
    if (action == "start")      ok = (active == "active");
    else if (action == "stop")  ok = (active != "active");
    else                        ok = true;

    // start 的判据再进一步：**端口/HTTP 真的通了**才算起来。
    // 只看 is-active 会在"进程活着但模型没加载成功"的窗口里误报成功（见上方探针注释）。
    bool not_ready = false;
    if (action == "start" && ok) {
        const std::string a = svc->alias;
        if      (a == "dashboard")     ok = http_ok("8090", 10);
        else if (a == "dashboard_cam") ok = http_ok("8090", 15);
        else if (a == "gateway")       ok = port_ok("9000", 10);
        // preview 用 HTTP 探针：它起来后 HTTP 线程要等主循环产出第一帧，
        // 相机没帧时端口开了也不响应 —— 必须验到有响应体才算成功。
        else if (a == "preview")       ok = http_ok("8080", 15);
        // ★ 云台用 9101 控制面探针（2026-12-09 补）：
        //   只查 is-active 会在"进程活着但 NPU 模型没加载/相机打不开"的窗口里
        //   误报成功。9101 是 tracker 主循环起来后才 listen 的，它通不通
        //   才是"云台能不能控"的真判据。
        else if (a == "gimbal")        ok = port_ok("9101", 20);
        if (!ok) not_ready = true;
    }

    ss << "\"success\": " << (ok ? "true" : "false") << ", \"active\": \"" << active << "\"";
    if (!out.empty() && !ok)
        ss << ", \"error_detail\": \"" << out.substr(0, 160) << "\"";

    if (not_ready)
        ss << ", \"note\": \"进程起来了但端口没通——多半是 NPU 内存不足导致模型加载失败"
              "或摄像头没出帧。建议先关掉语音助手或看板再试。\"";
    else if (action == "stop" && ok && prev != "active")
        ss << ", \"note\": \"本来就没在运行。\"";
    // 看板占 NPU，必须让模型主动告知用户"之后我会变慢"
    else if (std::string(svc->alias) == "dashboard" && ok)
        ss << ", \"note\": \"" << (action == "start"
                 ? "看板已启动(:8090)。视觉推理会占用 NPU，我之后的响应会变慢，这是正常的资源争用。"
                 : "看板已停止，NPU 已释放，响应速度恢复正常。") << "\"";
    else if (std::string(svc->alias) == "dashboard_cam" && ok)
        ss << ", \"note\": \"" << (action == "start"
                 ? "摄像头看板已启动(:8090，实时摄像头输入)。占用 NPU 且独占摄像头，我之后的响应会变慢。"
                 : "摄像头看板已停止，摄像头与 NPU 已释放。") << "\"";
    else if (std::string(svc->alias) == "preview" && ok)
        ss << ", \"note\": \"" << (action == "start"
                 ? "预览已启动(:8080)，同样占用 NPU，我之后的响应会变慢。"
                 : "预览已停止，NPU 已释放。") << "\"";
    else if (ok && action == "start")
        ss << ", \"note\": \"" << svc->desc << " 已启动。\"";

    // 访问地址必须由工具给出，不能让模型自己编 ——
    // 模型默认会说 localhost，而用户在另一台电脑上访问 localhost 就是他自己的机器。
    if (std::string(svc->alias) == "dashboard" ||
        std::string(svc->alias) == "dashboard_cam") {
        ss << ", \"url\": \"http://" << local_ip() << ":8090/\", "
           << "\"url_note\": \"这是用户在自己电脑浏览器里该打开的地址。"
              "不要说 localhost 或 127.0.0.1，那个指向用户自己的机器。\"";
    } else if (std::string(svc->alias) == "gateway") {
        ss << ", \"url\": \"tcp://" << local_ip() << ":9000\", "
           << "\"url_note\": \"TCP 定长帧协议，不是网页，不能直接用浏览器打开。\"";
    } else if (std::string(svc->alias) == "preview") {
        ss << ", \"url\": \"http://" << local_ip() << ":8080/\", "
           << "\"endpoints\": {"
           << "\"index\": \"http://" << local_ip() << ":8080/\", "
           << "\"stream\": \"http://" << local_ip() << ":8080/stream\", "
           << "\"snapshot\": \"http://" << local_ip() << ":8080/snapshot\"}, "
           << "\"url_note\": \"这是用户在自己电脑浏览器里该打开的地址。"
              "不要说 localhost 或 127.0.0.1，那个指向用户自己的机器。\"";
    }

    ss << "}]";
    return ss.str();
}

// -------------------------------------------------------------
// 工具 8/9: 舵机云台（2026-12-09 新增）
//
// 为什么这次必须重写：原来（2026-11-12 起）代码里写死了一句
//   "舵机云台还没接入，现在控制不了。需要 ESP32-S3 通过 USB 连上板子…"
// 并 return true 把整个 LLM 路径短路掉，system prompt 里还禁止为云台调
// 任何 control_service。那是当时的**正确止血**（实测说"启动舵机跟随"时，
// 2B 模型去调了 control_service(name=voice)，把 Agent 自己关掉了）。
//
// 但 2026-11-17 云台就接上并跑通了，代码里这句话没人回来删 ——
// 结果 2026-12-08 用户问云台，Agent 斩钉截铁地说"还没接入"，
// 而当时 gimbal-tracker / gimbal-bridge 两个服务都已经跑了 1 小时 12 分。
//
// 教训：**不要把"运行时会变的事实"写成代码常量**。硬件在不在、服务起没起，
// 每次都要现查。下面这个探针就是那个"现查"。
// -------------------------------------------------------------
#define GIMBAL_CTL_PORT 9101

// 从控制面取一行 JSON。返回 "" 表示连不上（服务没跑 / 端口没开 / 进程崩了）。
// 80ms 超时：控制面是本机 loopback，实测 0.7ms 返回，80ms 已经极宽松。
static std::string gimbal_ctl_query(const std::string& cmd, int timeout_ms = 80) {
    const int sock = socket(AF_INET, SOCK_STREAM, 0);
    if (sock < 0) return "";

    struct timeval tv;
    tv.tv_sec  = timeout_ms / 1000;
    tv.tv_usec = (timeout_ms % 1000) * 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof tv);
    setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof tv);

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port   = htons(GIMBAL_CTL_PORT);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(sock, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(sock);
        return "";
    }
    const std::string line = cmd + "\n";
    if (send(sock, line.c_str(), line.size(), 0) < 0) {
        close(sock);
        return "";
    }
    std::string out;
    char buf[512];
    // 控制面回一行就关连接，所以读一次通常就够；循环是为了兜住被拆成两个 TCP 段的情况
    for (int i = 0; i < 4; ++i) {
        const ssize_t n = recv(sock, buf, sizeof(buf) - 1, 0);
        if (n <= 0) break;
        buf[n] = '\0';
        out += buf;
        if (!out.empty() && out.back() == '\n') break;
    }
    close(sock);
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

// 三态判定：alive / degraded / unplugged
//
// 为什么要三态而不是两态（2026-12-09 现场就有"degraded"这一档）：
//   服务 active 但控制面连不上 → 进程活着但卡住了（比如相机预热失败、
//   控制面端口被别人占了）。这时说"没接入"是错的，说"正常"更是错的。
static std::string gimbal_probe() {
    // USB 枚举：ESP32-S3 的 VID:PID = 303a:1001。
    // 这是"物理上插着没有"的判据，与 systemd 无关。
    const std::string usb = run_cmd("lsusb 2>/dev/null | grep -c '303a:1001'");
    const bool usb_ok = (usb == "1" || (usb.size() > 1 && usb[0] != '0'));

    const std::string tracker = run_cmd("systemctl is-active gimbal-tracker 2>&1");
    const std::string bridge  = run_cmd("systemctl is-active gimbal-bridge 2>&1");

    const std::string st = gimbal_ctl_query("GET STATUS");

    std::stringstream ss;
    ss << "[{\"device\": \"ESP32-S3 云台（2 轴 DS3120，USB CDC 直连）\", ";

    if (!st.empty() && st[0] == '{') {
        // ── alive：控制面应答了，数据是真的 ───────────────────────
        const std::string pan     = extract_json_field(st, "pan");
        const std::string tilt    = extract_json_field(st, "tilt");
        const std::string locked  = extract_json_field(st, "locked");
        const std::string hvt     = extract_json_field(st, "has_target");
        const std::string cls     = extract_json_field(st, "target_class_name");
        const std::string mode    = extract_json_field(st, "mode");
        const std::string det     = extract_json_field(st, "det_count");
        const std::string rej     = extract_json_field(st, "rejected");
        const std::string why     = extract_json_field(st, "reject_reason");
        const std::string state   = extract_json_field(st, "state");
        const std::string sent    = extract_json_field(st, "sent");
        const std::string errs    = extract_json_field(st, "errors");
        const std::string fps     = extract_json_field(st, "fps");
        const std::string npu     = extract_json_field(st, "npu_ms");

        ss << "\"status\": \"alive\", "
           << "\"tracker_service\": \"" << tracker << "\", "
           << "\"bridge_service\": \"" << bridge << "\", "
           << "\"usb_enum\": " << (usb_ok ? "true" : "false") << ", "
           << "\"pan\": " << (pan.empty() ? "0" : pan.c_str()) << ", "
           << "\"tilt\": " << (tilt.empty() ? "0" : tilt.c_str()) << ", "
           << "\"mode\": \"" << mode << "\", "
           << "\"target_class\": \"" << cls << "\", "
           << "\"has_target\": " << (hvt == "true" ? "true" : "false") << ", "
           << "\"locked\": " << (locked == "true" ? "true" : "false") << ", "
           << "\"det_count\": " << (det.empty() ? "0" : det.c_str()) << ", "
           << "\"rejected\": " << (rej.empty() ? "0" : rej.c_str()) << ", "
           << "\"reject_reason\": \"" << why << "\", "
           << "\"state\": \"" << state << "\", "
           << "\"cmds_sent\": " << (sent.empty() ? "0" : sent.c_str()) << ", "
           << "\"errors\": " << (errs.empty() ? "0" : errs.c_str()) << ", "
           << "\"fps\": " << (fps.empty() ? "0" : fps.c_str()) << ", "
           << "\"npu_ms\": " << (npu.empty() ? "0" : npu.c_str()) << ", "
           << "\"verdict\": \"云台在运行";
        if (hvt != "true") {
            ss << "，但当前没有可追的 " << cls << " 目标";
            if (rej != "0" && !why.empty() && why != "-") {
                ss << "（画面里检出 " << rej << " 个框被质量筛选拒掉，原因: " << why
                   << "；最常见是目标离镜头太近、头部出画）";
            }
        } else if (locked == "true") {
            ss << "，已把 " << cls << " 锁在画面中心（pan " << pan << "°, tilt " << tilt << "°）";
        } else {
            ss << "，正在追踪 " << cls << "（pan " << pan << "°, tilt " << tilt << "°）";
        }
        ss << "\"}]";
        return ss.str();
    }

    // ── 控制面不应答。分三种情况，别混成一句"没接入" ───────────────
    //
    // ★ 判据的主次（2026-12-09 实测踩到）：**tracker 才是"能不能控"的决定项**，
    //   bridge 只是 USB 那一段。实测场景：tracker=inactive、bridge=active
    //   （bridge 有 Restart=on-failure，tracker 是 Restart=no），
    //   这时云台其实完全不可控 —— 原来写成"至少一个在跑=degraded"是错的，
    //   会把"根本没在跑"说成"卡住了"，把人往预热/卡死方向带。
    //   所以：tracker 不是 active → stopped；tracker active 但没应答 → degraded。
    if (tracker != "active") {
        ss << "\"status\": \"stopped\", "
           << "\"tracker_service\": \"" << tracker << "\", "
           << "\"bridge_service\": \"" << bridge << "\", "
           << "\"usb_enum\": " << (usb_ok ? "true" : "false") << ", "
           << "\"verdict\": \"";
        if (usb_ok) {
            ss << "ESP32-S3 已插在 USB 上（lsusb 可见 303a:1001），"
                  "但 gimbal-tracker 服务没在跑（tracker=" << tracker
               << (bridge == "active" ? "，bridge 虽然还在跑，但光有 bridge 控不了云台" : "")
               << "）。板上服务一律不开机自启，要动云台得先手动起。";
        } else {
            ss << "gimbal-tracker 没在跑，而且 lsusb 里也看不到 ESP32-S3 —— "
                  "云台确实没接（或 USB 线没插好）。";
        }
        ss << "\"}]";
        return ss.str();
    }

    {
        ss << "\"status\": \"degraded\", "
           << "\"tracker_service\": \"" << tracker << "\", "
           << "\"bridge_service\": \"" << bridge << "\", "
           << "\"usb_enum\": " << (usb_ok ? "true" : "false") << ", "
           << "\"verdict\": \"gimbal-tracker 服务在跑，但控制面 127.0.0.1:9101 在 80ms 内没有应答。"
              "可能是还在预热摄像头、或进程卡住了。这不是'没接入'——服务在，只是控制通道暂时不通。\"}]";
        return ss.str();
    }
}

// -------------------------------------------------------------
// 工具 9: 控制云台（追什么 / 怎么追）
//
// 设计原则和 control_service 一致：**工具返回只给事实，不下结论**。
// 所有成功/失败都以"控制面回读到的值"为准，绝不按"我发了一条命令"报成功。
// -------------------------------------------------------------
static const char* kCoco80NamesAgent[] = {
    "person","bicycle","car","motorcycle","airplane","bus","train","truck","boat","traffic light",
    "fire hydrant","stop sign","parking meter","bench","bird","cat","dog","horse","sheep","cow",
    "elephant","bear","zebra","giraffe","backpack","umbrella","handbag","tie","suitcase","frisbee",
    "skis","snowboard","sports ball","kite","baseball bat","baseball glove","skateboard","surfboard",
    "tennis racket","bottle","wine glass","cup","fork","knife","spoon","bowl","banana","apple",
    "sandwich","orange","broccoli","carrot","hot dog","pizza","donut","cake","chair","couch",
    "potted plant","bed","dining table","toilet","tv","laptop","mouse","remote","keyboard",
    "cell phone","microwave","oven","toaster","sink","refrigerator","book","clock","vase",
    "scissors","teddy bear","hair drier","toothbrush"
};

// 中文别名 → COCO 类名。只收演示里真会说的词，不做全量翻译：
// 翻得越全，越容易把"外卖员"这种不在 80 类里的说法硬映射到 person，
// 然后对用户撒谎说"我在追外卖员"。宁可明确拒掉。
static std::string agent_class_alias(const std::string& cn) {
    if (cn == "人" || cn == "行人" || cn == "人员" || cn == "人形") return "person";
    if (cn == "车" || cn == "汽车" || cn == "轿车" || cn == "小汽车") return "car";
    if (cn == "卡车" || cn == "货车")   return "truck";
    if (cn == "公交" || cn == "公交车" || cn == "大巴") return "bus";
    if (cn == "摩托" || cn == "摩托车") return "motorcycle";
    if (cn == "自行车" || cn == "单车") return "bicycle";
    if (cn == "手机")                   return "cell phone";
    if (cn == "杯子" || cn == "水杯")   return "cup";
    if (cn == "瓶子" || cn == "水瓶")   return "bottle";
    if (cn == "椅子" || cn == "凳子")   return "chair";
    if (cn == "狗" || cn == "小狗")     return "dog";
    if (cn == "猫" || cn == "小猫")     return "cat";
    return "";
}


// -------------------------------------------------------------
// 工具 10: 读视觉检测列表（9000 端口）
//
// 为什么不直接上 VLM：
//   VLM（Qwen3.5-2B + 668MB 视觉编码器）单次推理要 1.5~2 秒、
//   额外占 668MB IOVA，而 9000 端口**本来就有** YOLO 的检测结果，
//   读一个 TCP 包只要几毫秒。
//
//   用户问"画面里有什么"，YOLO 的检测列表已经能答 80%。
//   VLM 的价值在"那个蓝色的东西是什么"这种开放词汇问题，
//   但那要另外的工程（见 docs/tech_notes/VLM_FEASIBILITY.md）。
// -------------------------------------------------------------
static std::string tool_get_vision_objects(int max_age_ms = 500) {
    // 协议常量（与 lab/vision/edgevision_gateway.cpp 一致）
    const size_t FRAME = 248;
    const int MAX_BOX = 10;

    static const char* kCoco[] = {
        "person","bicycle","car","motorcycle","airplane","bus","train","truck","boat","traffic light",
        "fire hydrant","stop sign","parking meter","bench","bird","cat","dog","horse","sheep","cow",
        "elephant","bear","zebra","giraffe","backpack","umbrella","handbag","tie","suitcase","frisbee",
        "skis","snowboard","sports ball","kite","baseball bat","baseball glove","skateboard","surfboard",
        "tennis racket","bottle","wine glass","cup","fork","knife","spoon","bowl","banana","apple",
        "sandwich","orange","broccoli","carrot","hot dog","pizza","donut","cake","chair","couch",
        "potted plant","bed","dining table","toilet","tv","laptop","mouse","remote","keyboard",
        "cell phone","microwave","oven","toaster","sink","refrigerator","book","clock","vase",
        "scissors","teddy bear","hair drier","toothbrush"
    };

    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return "[{\"success\": false, \"error\": \"socket 创建失败\"}]";

    // 短超时：这个工具是"顺手看一眼"，不能把一轮拖住
    struct timeval tv{};
    tv.tv_sec = 0;
    tv.tv_usec = max_age_ms * 1000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(9000);
    inet_pton(AF_INET, "127.0.0.1", &addr.sin_addr);

    if (connect(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
        close(fd);
        return "[{\"success\": false, \"error\": \"edgevision_offline\", "
               "\"note\": \"9000 端口连不上，说明视觉检测服务没在跑。"
               "先用 control_service 启动 gateway 或 gimbal。\"}]";
    }

    // 读一帧（248 字节定长）
    unsigned char buf[FRAME];
    size_t got = 0;
    while (got < FRAME) {
        ssize_t r = read(fd, buf + got, FRAME - got);
        if (r <= 0) break;
        got += (size_t)r;
    }
    close(fd);

    if (got < FRAME) {
        return "[{\"success\": false, \"error\": \"no_frame\", "
               "\"note\": \"连上了但没读到完整帧，视觉服务可能在启动中。\"}]";
    }

    uint32_t frame_id = 0, n_box = 0;
    memcpy(&frame_id, buf, 4);
    memcpy(&n_box, buf + 4, 4);
    if (n_box > (uint32_t)MAX_BOX) n_box = MAX_BOX;

    std::stringstream ss;
    ss << "[{\"success\": true, \"frame_id\": " << frame_id
       << ", \"count\": " << n_box << ", \"objects\": [";

    for (uint32_t i = 0; i < n_box; ++i) {
        int32_t cls = 0;
        float score = 0, x = 0, y = 0, w = 0, h = 0;
        const unsigned char* p = buf + 8 + i * 24;
        memcpy(&cls, p, 4);
        memcpy(&score, p + 4, 4);
        memcpy(&x, p + 8, 4);
        memcpy(&y, p + 12, 4);
        memcpy(&w, p + 16, 4);
        memcpy(&h, p + 20, 4);

        // 中文名（TTS 要念，不能出现 "cell phone"）
        std::string cn = (cls >= 0 && cls < 80) ? kCoco[cls] : "unknown";
        if (cn == "person") cn = "人";
        else if (cn == "car") cn = "车";
        else if (cn == "truck") cn = "卡车";
        else if (cn == "bus") cn = "公交";
        else if (cn == "bicycle") cn = "自行车";
        else if (cn == "motorcycle") cn = "摩托车";
        else if (cn == "cup") cn = "杯子";
        else if (cn == "bottle") cn = "瓶子";
        else if (cn == "chair") cn = "椅子";
        else if (cn == "cell phone") cn = "手机";
        else if (cn == "dining table") cn = "桌子";
        else if (cn == "couch") cn = "沙发";
        else if (cn == "laptop") cn = "笔记本";
        else if (cn == "book") cn = "书";

        if (i) ss << ", ";
        ss << "{\"class\": \"" << cn << "\", \"score\": " << score
           << ", \"x\": " << (int)x << ", \"y\": " << (int)y
           << ", \"w\": " << (int)w << ", \"h\": " << (int)h << "}";
    }
    ss << "], \"note\": \"这是 YOLOv8n 在 640 输入下的检测结果，"
          "只覆盖 COCO 80 类。画面里的小物体（水杯、手机）经常检不出。\"}]";

    return ss.str();
}

std::string tool_control_gimbal(const std::string& action, const std::string& target) {
    std::string a = action;
    while (!a.empty() && (a.back() == '\n' || a.back() == ' ')) a.pop_back();
    while (!a.empty() && (a.front() == '\n' || a.front() == ' ')) a.erase(a.begin());

    // 控制面连不上 = 服务没起。**不要**在这里悄悄 systemctl start ——
    // 起云台会独占摄像头（/dev/video83 与 9000 网关、8080 预览互斥），
    // 静默顶掉别人正在跑的东西是本项目明令禁止的"悄悄改变状态"。
    const std::string st = gimbal_ctl_query("GET STATUS");
    if (st.empty() || st[0] != '{') {
        return "[{\"success\": false, \"error\": \"gimbal_offline\", "
               "\"note\": \"云台控制面 127.0.0.1:9101 连不上，说明 gimbal-tracker 服务没在跑。"
               "要动云台得先启动它（先用 get_gimbal_status 看清是没插、没起、还是在跑但卡住）。\"}]";
    }

    if (action == "status") {
        // 直接复用探针的完整字段
        std::string p = gimbal_probe();
        // gimbal_probe 已经把 status/pan/tilt/... 都给全了，这里补一个 success
        size_t pos = p.find('{');
        if (pos != std::string::npos) p.insert(pos + 1, "\"success\": true, ");
        return p;
    }

    // 允许的动作：track（追某类） / hold（冻结） / home（回启动姿态） / point（指到某个角度）
    if (a != "track" && a != "hold" && a != "home" && a != "point") {
        return "[{\"success\": false, \"error\": \"invalid_action\", "
               "\"note\": \"只接受 track / hold / home / point / status\"}]";
    }

    std::string cmd;
    if (a == "hold") {
        cmd = "SET MODE hold";
    } else if (a == "home") {
        cmd = "SET MODE home";
    } else if (a == "track") {
        std::string t = target;
        while (!t.empty() && (t.back() == '\n' || t.back() == ' ')) t.pop_back();
        while (!t.empty() && (t.front() == '\n' || t.front() == ' ')) t.erase(t.begin());
        if (t.empty()) {
            return "[{\"success\": false, \"error\": \"need_target\", "
                   "\"note\": \"action=track 需要 target（COCO 80 类名）\"}]";
        }
        // 中文别名先翻一道；再交给控制面做权威校验
        const std::string mapped = agent_class_alias(t);
        if (!mapped.empty()) t = mapped;

        const std::string r = gimbal_ctl_query("SET CLASS " + t);
        if (r.rfind("OK", 0) != 0) {
            // 控制面回 ERR 2 unknown_class：把这个事实原样告诉模型，
            // 并给出**能力边界**（只认 COCO 80 类），否则它会换个说法继续试。
            std::stringstream ss;
            ss << "[{\"success\": false, \"error\": \"unknown_class\", "
               << "\"requested\": \"" << t << "\", "
               << "\"note\": \"云台只能追 COCO 80 类里的类别（检测器就输出这 80 类），"
                  "不支持用自然语言描述目标（如'外卖员''穿红衣服的人'）。"
                  "常用可选: person/car/bus/truck/motorcycle/bicycle/cell phone/cup/bottle/chair/dog/cat。"
                  "要追人就说 person。\"}]";
            return ss.str();
        }
        cmd = "SET MODE track";
    } else if (a == "point") {
        // point 的 target 形如 "10,-15"
        float p = 0.f, t = 0.f;
        std::string s = target;
        for (auto& c : s) if (c == ',') c = ' ';
        if (sscanf(s.c_str(), "%f %f", &p, &t) != 2) {
            return "[{\"success\": false, \"error\": \"bad_angles\", "
                   "\"note\": \"action=point 需要 target 形如 \\\"10,-15\\\"（pan,tilt 角度）\"}]";
        }
        if (p < -90.f || p > 90.f || t < -45.f || t > 45.f) {
            return "[{\"success\": false, \"error\": \"out_of_range\", "
                   "\"note\": \"pan 必须在 ±90，tilt 必须在 ±45（固件硬限位）\"}]";
        }
        char buf[64];
        snprintf(buf, sizeof(buf), "SET ANGLES %.2f %.2f", p, t);
        cmd = buf;
    }

    const std::string resp = gimbal_ctl_query(cmd);
    if (resp.rfind("OK", 0) != 0) {
        std::stringstream ss;
        ss << "[{\"success\": false, \"error\": \"ctl_rejected\", "
           << "\"sent\": \"" << cmd << "\", "
           << "\"reply\": \"" << (resp.empty() ? "(no reply)" : resp.c_str()) << "\"}]";
        return ss.str();
    }

    // ★ 写后回读：把控制面刚生效的状态再读一遍给模型看。
    //   这和 control_led 的 readback 是同一个规矩 —— "命令发出去了"
    //   和"状态真的变了"是两件事。
    const std::string after = gimbal_ctl_query("GET STATUS");

    std::stringstream ss;
    ss << "[{\"success\": true, \"action\": \"" << a << "\", "
       << "\"ctrled\": \"" << resp << "\", ";
    if (!after.empty() && after[0] == '{') {
        const std::string cls   = extract_json_field(after, "target_class_name");
        const std::string mode  = extract_json_field(after, "mode");
        const std::string pan   = extract_json_field(after, "pan");
        const std::string tilt  = extract_json_field(after, "tilt");
        const std::string hvt   = extract_json_field(after, "has_target");
        ss << "\"readback\": {\"mode\": \"" << mode << "\", \"target_class\": \"" << cls
           << "\", \"pan\": " << (pan.empty() ? "0" : pan.c_str())
           << ", \"tilt\": " << (tilt.empty() ? "0" : tilt.c_str())
           << ", \"has_target\": " << (hvt == "true" ? "true" : "false") << "}, ";
    }
    ss << "\"note\": \"命令已生效并回读确认。";
    if (a == "track") {
        ss << "现在开始追 " << target
           << "；画面里暂时没有该类目标时云台会保持不动（不会乱转）。";
    }
    ss << "\"}]";
    return ss.str();
}

std::string tool_get_patrol_events(const std::string& tail_raw) {
    // 参数 tail: 默认 10, 上限 50, 非法值回退默认
    int tail_n = 10;
    {
        std::string t = tail_raw;
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r' || t.back() == ' ' || t.back() == '\t'))
            t.pop_back();
        while (!t.empty() && (t.front() == '\n' || t.front() == '\r' || t.front() == ' ' || t.front() == '\t'))
            t.erase(t.begin());
        if (!t.empty()) {
            int v = atoi(t.c_str());
            if (v > 0) tail_n = v;
        }
        if (tail_n > 50) tail_n = 50;
    }

    // 两路日志合并: patrol_events.log 的 "event" 字段映射为统一的 "type"
    std::vector<std::string> raw = read_tail_lines(PATROL_EVENT_LOG, tail_n);
    std::vector<std::string> raw_llm = read_tail_lines(PATROL_LLM_LOG, tail_n);
    raw.insert(raw.end(), raw_llm.begin(), raw_llm.end());

    if (raw.empty()) {
        return "[{\"note\": \"no patrol events yet\"}]";
    }

    // 按 ts 字符串排序(ISO 格式字典序即时间序), 取最近 tail_n 条, 旧的在前
    std::sort(raw.begin(), raw.end(), [](const std::string& a, const std::string& b) {
        return extract_json_field(a, "ts") < extract_json_field(b, "ts");
    });
    if ((int)raw.size() > tail_n)
        raw.erase(raw.begin(), raw.end() - tail_n);

    std::stringstream ss;
    ss << "[";
    bool first = true;
    // Observation 体积熔断: 回填给模型的 JSON 超过 1500 字节就丢弃更老的行,
    // 否则多工具轮次里事件列表会把 8192 上下文里的历史/汇报挤爆(context not enough)
    const size_t PATROL_OBS_MAX_BYTES = 1500;
    size_t used_bytes = 1; // 已含开头的 '['
    for (const auto& line : raw) {
        std::string ts      = extract_json_field(line, "ts");
        std::string type    = extract_json_field(line, "type");
        std::string summary = extract_json_field(line, "summary");
        if (type.empty()) type = extract_json_field(line, "event"); // 黑匣子行用 event 键
        if (summary.empty()) summary = extract_json_field(line, "detail");
        if (!summary.empty() && summary.front() == '{')
            summary = ""; // detail 是嵌套对象, 拍平无意义(如 DAEMON_START), 置空留给 type 表意
        // DAEMON_START 的阈值/间隔只存在 detail 对象里(该行根本没有 summary 键),
        // 直接置空就丢掉了「这轮守护按什么阈值启动」这条唯一线索 —— 曾因此让 Agent
        // 以为阈值就是默认 75C。这里显式把关键配置重建成一句话。
        if (type == "DAEMON_START" && summary.empty()) {
            std::string te = extract_json_field(line, "temp_enter_c");
            std::string tx = extract_json_field(line, "temp_exit_c");
            std::string iv = extract_json_field(line, "interval_s");
            summary = std::string("巡检守护启动: 温度告警阈值 ") + (te.empty() ? "?" : te) +
                      "C(恢复 " + (tx.empty() ? "?" : tx) + "C), 采样间隔 " +
                      (iv.empty() ? "?" : iv) + "s";
        }
        if (summary.size() > 200) summary = summary.substr(0, 200); // 控制回填体积
        if (ts.empty() && type.empty()) continue; // 既无 ts 也无 type 的行丢弃

        std::stringstream item;
        item << ((first) ? "" : ", ")
             << "{\"ts\": \"" << json_escape(ts) << "\", "
             << "\"type\": \"" << json_escape(type) << "\", "
             << "\"summary\": \"" << json_escape(summary) << "\"}";
        if (used_bytes + item.str().size() + 1 > PATROL_OBS_MAX_BYTES) {
            ss << ", {\"note\": \"older events truncated to fit context\"}";
            break; // 保留已拼好的较新行, 更老的全部丢弃
        }
        ss << item.str();
        used_bytes += item.str().size() + 1;
        first = false;
    }
    ss << "]";
    if (first) return "[{\"note\": \"no patrol events yet\"}]"; // 全是畸形行或首条就超限
    return ss.str();
}

// -------------------------------------------------------------
//  只读咨询的写操作守卫（2026-12-10）
//
//  为什么放在这里（dispatch 之前）：三个写工具分支都要用它，
//  而它依赖的 g_readonly_query 是全局的；放在 try_fast_path 里会
//  造成"先用后定义"，编译直接报 not declared。
//
//  判据见 g_readonly_query 的注释：抓"提问的性质"，不枚举"怎么问"。
// -------------------------------------------------------------
static std::string readonly_write_guard(const char* tool) {
    if (!g_readonly_query) return "";
    return std::string("[{\"success\": false, \"error\": \"rejected_by_guard\", "
                       "\"note\": \"本轮用户在问现状（要一份清单/一个数字），不是让你改设备。"
                       "工具 ") + tool + " 属于写操作，已被拒绝。"
                       "请直接用已有读操作的结果回答用户的问题，不要再调用任何写工具。\"}]";
}

// -------------------------------------------------------------
// 具身调度器: 解析模型输出中的所有 <tool_call> 并批量执行
// -------------------------------------------------------------
bool dispatch_all_tool_calls(const std::string& model_output, std::string& combined_observation_json,
                             std::string* tools_sig = nullptr) {
    size_t pos = 0;
    std::vector<std::string> results;

    while (true) {
        size_t call_start = model_output.find("<tool_call>", pos);
        if (call_start == std::string::npos) break;

        size_t fn_start = model_output.find("<function=", call_start);
        if (fn_start == std::string::npos) break;
        fn_start += 10;
        size_t fn_end = model_output.find(">", fn_start);
        if (fn_end == std::string::npos) break;

        std::string tool_name = model_output.substr(fn_start, fn_end - fn_start);

        size_t call_end = model_output.find("</tool_call>", fn_end);
        if (call_end == std::string::npos) call_end = model_output.length();

        // 提取该 tool_call 内部的参数
        std::string call_body = model_output.substr(fn_end, call_end - fn_end);
        std::string param_mode = "heartbeat";
        size_t p_start = call_body.find("<parameter=mode>");
        if (p_start != std::string::npos) {
            p_start += 16;
            size_t p_end = call_body.find("</parameter>", p_start);
            if (p_end != std::string::npos) {
                param_mode = call_body.substr(p_start, p_end - p_start);
                // 模型输出常把参数值包在换行里(如 "\nalarm\n"), 必须去首尾空白:
                // ① 否则打印成 "mode = " 换行接 "alarm", 人/回归脚本都读不到值;
                // ② 白名单比较也会因 "\nalarm\n" != "alarm" 被误判成非法模式。
                size_t b = param_mode.find_first_not_of(" \t\r\n");
                size_t e = param_mode.find_last_not_of(" \t\r\n");
                param_mode = (b == std::string::npos)
                                 ? std::string()
                                 : param_mode.substr(b, e - b + 1);
            }
        }

        std::string param_tail = "10"; // get_patrol_events 默认取最近 10 条
        size_t t_start = call_body.find("<parameter=tail>");
        if (t_start != std::string::npos) {
            t_start += 16;
            size_t t_end = call_body.find("</parameter>", t_start);
            if (t_end != std::string::npos) {
                param_tail = call_body.substr(t_start, t_end - t_start);
                size_t b = param_tail.find_first_not_of(" \t\r\n");
                size_t e = param_tail.find_last_not_of(" \t\r\n");
                param_tail = (b == std::string::npos)
                                 ? std::string("10")
                                 : param_tail.substr(b, e - b + 1);
            }
        }

        // 通用参数提取（control_service 需要 name + action 两个）
        auto get_param = [&](const char* key, const char* dflt) -> std::string {
            std::string tag = std::string("<parameter=") + key + ">";
            size_t s = call_body.find(tag);
            if (s == std::string::npos) return dflt;
            s += tag.size();
            size_t e = call_body.find("</parameter>", s);
            if (e == std::string::npos) return dflt;
            std::string v = call_body.substr(s, e - s);
            size_t b = v.find_first_not_of(" \t\r\n");
            size_t en = v.find_last_not_of(" \t\r\n");
            return (b == std::string::npos) ? std::string(dflt) : v.substr(b, en - b + 1);
        };
        std::string param_name   = get_param("name", "");
        std::string param_action = get_param("action", "");
        // control_gimbal 的两个参数（2026-12-09）：
        //   action ∈ track/hold/home/point/status
        //   target  在 track 时是类名，在 point 时是 "pan,tilt"
        // 注意和 control_service 的 action 分开取名，别复用 —— 两个工具的
        // 合法取值完全不同（service 的 start/stop vs gimbal 的 track/hold），
        // 复用一个变量名迟早写错分支。
        std::string param_action_str = get_param("action", "");
        std::string param_target     = get_param("target", "");

        std::cout << "\n========================================================" << std::endl;
        std::cout << "⚙️  [Agent 决策] 触发物理硬件工具: " << tool_name << std::endl;

        std::string obs;
        if (tool_name == "get_system_health") {
            obs = tool_get_system_health();
        } else if (tool_name == "get_led_status") {
            obs = tool_get_led_status();
        } else if (tool_name == "control_led") {
            std::cout << "   -> 设定参数: mode = " << param_mode << std::endl;
            // ★ 只读咨询守卫（2026-12-10）：用户只在问现状时，绝不许改灯。
            //   这一道必须排在 g_service_in_turn 之前 —— 上次漏的就是这里，
            //   因为"问进程"那句话里一个服务名词都没有，g_service_in_turn 是 false。
            const std::string guard = readonly_write_guard("control_led");
            if (!guard.empty()) {
                obs = guard;
            } else if (g_service_in_turn) {
                obs = "[{\"success\": false, \"error\": \"rejected_by_guard\", "
                      "\"note\": \"本轮正在处理服务启停请求，与指示灯无关，灯控已被拒绝。\"}]";
            } else {
                obs = tool_control_led(param_mode);
            }
        } else if (tool_name == "get_vision_telemetry") {
            obs = tool_get_vision_telemetry();
        } else if (tool_name == "get_patrol_events") {
            std::cout << "   -> 设定参数: tail = " << param_tail << std::endl;
            obs = tool_get_patrol_events(param_tail);
        } else if (tool_name == "get_patrol_status") {
            obs = tool_get_patrol_status();
        } else if (tool_name == "control_service") {
            std::cout << "   -> 设定参数: name = " << param_name
                      << ", action = " << param_action << std::endl;
            // 硬拦越权：一轮里只允许启动一个服务。
            // 实测模型会把"打开看板"扩展成"看板 + 巡检守护"一起启动。
            // 另加一道（2026-12-09）：本轮在处理云台请求时，绝不许碰 control_service。
            //   —— 2026-11-12 就是这条没拦，模型为了"启动舵机"去调了 voice，把 Agent 关了。
            // 再加一道（2026-12-10）：只读咨询轮次，只许 status，不许 start/stop。
            const std::string sguard = readonly_write_guard("control_service");
            if (!sguard.empty() && param_action != "status") {
                obs = sguard;
            } else if (g_gimbal_in_turn) {
                obs = "[{\"success\": false, \"error\": \"rejected_by_guard\", "
                      "\"note\": \"本轮在处理云台/舵机请求，与板载服务无关，control_service 已被拒绝。"
                      "云台只能用 control_gimbal 操作。\"}]";
            } else if (param_action == "start" && g_start_in_turn >= 1) {
                obs = "[{\"success\": false, \"error\": \"rejected_by_guard\", "
                      "\"note\": \"本轮已经启动过一个服务，拒绝连带启动其他服务。\""
                      "\"如果用户确实需要，请单独再下达一次指令。\"}]";
            } else {
                if (param_action == "start") ++g_start_in_turn;
                g_service_in_turn = true;
                obs = tool_control_service(param_name, param_action);
            }
        } else if (tool_name == "get_gimbal_status") {
            obs = gimbal_probe();
        } else if (tool_name == "get_vision_objects") {
            obs = tool_get_vision_objects();
        } else if (tool_name == "control_gimbal") {
            std::cout << "   -> 设定参数: action = " << param_action_str
                      << ", target = " << param_target << std::endl;
            // 只读咨询守卫：问"有什么在跑"时不该去动云台（status 除外）
            const std::string gguard = readonly_write_guard("control_gimbal");
            if (!gguard.empty() && param_action_str != "status") {
                obs = gguard;
            } else {
                obs = tool_control_gimbal(param_action_str, param_target);
            }
        } else {
            obs = "[{\"error\": \"Unknown tool requested: " + tool_name + "\"}]";
        }

        std::cout << "🔍 [硬件感知 (Observation)] 返回: " << obs << std::endl;
        std::cout << "========================================================\n" << std::endl;

        // 记录本轮实际触发的工具+参数签名(空转判定用)
        //
        // ★ 只记**写操作**（2026-12-10 修）。
        //
        //   原来记的是"所有工具全名+参数"。这个判据在实测里失效了：
        //   模型每轮都会捎带一个不同的 get_*（get_system_health / get_led_status /
        //   get_patrol_status 轮着来），于是"本轮签名"永远和上一轮不同 →
        //   stall_rounds 永远归零 → 防重复形同不存在 → 一路跑满 5 轮。
        //
        //   判据要抓的是"**它是不是在原地反复改同一个东西**"：
        //   读操作做多少次都无害，重复写同一台设备才是打转。
        //   所以只把写进签名，且**去掉参数里的无关部分**，同一次写就是同一个签名。
        if (tools_sig) {
            const bool is_write = (tool_name == "control_led" ||
                                   tool_name == "control_service" ||
                                   tool_name == "control_gimbal");
            if (is_write) {
                if (!tools_sig->empty()) *tools_sig += "|";
                *tools_sig += tool_name + ":" +
                              (tool_name == "control_led" ? param_mode
                               : (tool_name == "control_gimbal"
                                      ? param_action_str + "/" + param_target
                                      : param_name + "/" + param_action));
            }
        }

        // 去掉前后方括号，提取对象内容以便合并
        if (!obs.empty() && obs.front() == '[' && obs.back() == ']') {
            obs = obs.substr(1, obs.length() - 2);
        }
        results.push_back(obs);

        pos = call_end + 12;
    }

    if (results.empty()) return false;

    // 组装成一个合法的 JSON 数组回传给 RKLLM
    std::stringstream ss;
    ss << "[";
    for (size_t i = 0; i < results.size(); ++i) {
        if (i > 0) ss << ", ";
        ss << results[i];
    }
    ss << "]";
    combined_observation_json = ss.str();
    return true;
}

// -------------------------------------------------------------
// Agent 交互核心流程 (带 ReAct 自主多步循环)
// -------------------------------------------------------------
// -------------------------------------------------------------
// 快速通道（意图路由）
// -------------------------------------------------------------
// 高频固定问题绕开 LLM 直接回答：约 10 s → 0.05 s。
//
// 设计原则：**只匹配明确无歧义的说法，拿不准的一律交回 LLM**。
// 宁可慢一点，也不能答错 —— 用户听到一个"很快但驴唇不对马嘴"的回答，
// 比多等 10 秒糟得多。
//
// 顺序很重要：
//   服务控制 → LED 控制 → LED 状态 → 温度 → 告警 → 时间
// "打开看板" 必须先被服务分支吃掉，否则 "打开" 会被 LED 分支理解成开灯（实测犯过）。
static bool has_any(const std::string& s, std::initializer_list<const char*> ks) {
    for (const char* k : ks)
        if (s.find(k) != std::string::npos) return true;
    return false;
}

// 同一件事准备几种说法轮换，避免每次回答一字不差（听感差别很大）
static const char* pick_variant(std::initializer_list<const char*> vs, size_t seed) {
    size_t n = vs.size();
    if (n == 0) return "";
    return *(vs.begin() + (seed % n));
}

// ---------------------------------------------------------------------------
//  只读咨询判定：这句话是不是"给我读一份清单/一个数字"，而不是"去改一台设备"
//
//  ★ 为什么不能靠"枚举硬件名词"来判（2026-12-10 实测）：
//    用户问「现在还有什么任务进程」，句子里没有看板/灯/云台任何一个名词，
//    四道现有的闸全部走空 → 落到 LLM → 模型连改 4 次 LED。
//
//  ★ 判据选"提问的性质"，不选"句子里有没有某物"：
//    只读咨询的共同特征是**要一份现状**：有什么、谁在用、跑了什么、占多少。
//    这类话里出现"进程/任务/服务/占用"是强信号。
//    反向风险：用户说"把进程杀掉"是写操作，但它含"杀掉"，不属于只读表述，
//    下面的表里没有"杀/停/关"，不会被误判。
// ---------------------------------------------------------------------------
// 只读咨询判定见 gimbal_intent.hpp 的 is_readonly_query()（单一实现，测试 include 同一份）。
// 这里只做一个薄封装，避免每个调用点都写全命名空间。
static bool is_readonly_query_cached(const std::string& q) {
    return gimbal_intent::is_readonly_query(q);
}

// 写操作统一守卫见文件上方 readonly_write_guard()（必须在 dispatch 之前定义）。

bool try_fast_path(const std::string& q, std::string& out) {
    const size_t seed = q.size() * 131 + (q.empty() ? 0 : q[0]);

    // ---- 0.0 用户直接点了 systemd 单元名（2026-12-11 用户实测） ----
    //
    //  「关闭gimbal-tracker」「关掉gimbal-bridge」「停止tts-daemon」
    //  —— 用户把服务名原样说出来了，没有第二种解释，必须直接执行。
    //
    //  原来这类句子会掉进云台分支的"纯状态汇报"（因为含 gimbal），
    //  答一句"云台在跑，pan 1.2 度…" —— 用户点了名要关，系统给他读状态。
    //
    //  ★ 只认**完整单元名**（带连字符的那种），不认裸别名。
    //    裸别名（"gimbal"/"preview"）有歧义，走下面的服务分支。
    {
        struct UnitAlias { const char* unit; const char* zh; };
        static const UnitAlias kUnits[] = {
            {"gimbal-tracker", "云台追踪"},
            {"gimbal-bridge",  "云台桥接"},
            {"tts-daemon",     "TTS 常驻"},
            {"voice-gateway",  "语音网关"},
            {"edgevision-preview",       "摄像头预览"},
            {"edgevision-dashboard",     "车辆看板"},
            {"edgevision-dashboard-cam", "摄像头看板"},
            {"edgevision-patrol",        "巡检守护"},
            {"edgevision",               "推流网关"},
        };
        for (const auto& u : kUnits) {
            if (q.find(u.unit) == std::string::npos) continue;
            if (gimbal_intent::has_negation(q)) {
                out = std::string("好，不动 ") + u.unit + "。";
                return true;
            }
            if (!has_any(q, {"关闭", "关掉", "停止", "停掉", "启动", "开启", "打开",
                             "重启", "状态"})) continue;

            std::string action = "status";
            if (has_any(q, {"关闭", "关掉", "停止", "停掉"}))      action = "stop";
            else if (has_any(q, {"启动", "开启", "打开", "重启"})) action = "start";

            const std::string obs = run_cmd(std::string("systemctl ") + action + " " +
                                            u.unit + " 2>&1");
            sleep(2);
            const std::string now = run_cmd(std::string("systemctl is-active ") + u.unit + " 2>&1");
            const bool ok = (action == "stop") ? (now != "active")
                          : (action == "start") ? (now == "active") : true;
            out = std::string(u.zh) + "（" + u.unit + "）";
            if (action == "stop")       out += ok ? "已停止。" : "停不掉，还在跑。";
            else if (action == "start") out += ok ? "已启动。" : "起不来。";
            else                        out += (now == "active") ? "在运行。" : "没在运行。";
            (void)obs;
            return true;
        }
    }

    // ---- 0. "日志怎么看" 这类元问题 ----
    // 实测踩过：说"语音助手日志怎么看"，被下面的服务分支当成 status 查询，
    // 回了句"正在运行。"——问的是运维方法，答的是运行状态。
    if (q.find("日志") != std::string::npos) {
        out = "语音链路看 journalctl -u voice-gateway -f，Agent 自己的输出也在里面；"
              "旧的滚动日志在 /tmp/vgw.log。";
        return true;
    }

    // ---- 0.1 进程 / 占用清单：真读一份现状，别交给模型 ----
    //
    // ★ 2026-12-10 用户实测：问「现在还有什么任务进程」，
    //   模型连续执行 4 次 control_led(heartbeat)，5 轮后撞上限，一个字的回答都没有。
    //   根因是它把 get_patrol_status 的 verdict（"没有任何进程会自动切换 LED"）
    //   当成了行动指令。这类**纯读**的问题交给 2B 模型是纯亏：
    //   慢（5 轮 ≈ 40s）、且它会去写硬件。
    //
    //   这里直接读 systemd + /proc，拼一句人话。0.05s，且**不可能**改任何设备。
    if (is_readonly_query_cached(q)) {
        // 只列"跟这套系统有关"的服务，不是全量 systemctl（几百个 unit 念不完）
        static const char* kUnits[] = {
            "voice-gateway", "tts-daemon", "gimbal-tracker", "gimbal-bridge",
            "edgevision", "edgevision-preview", "edgevision-dashboard",
            "edgevision-dashboard-cam", "edgevision-patrol",
        };
        std::string running, stopped;
        for (const char* u : kUnits) {
            const std::string st = run_cmd(std::string("systemctl is-active ") + u + " 2>/dev/null");
            if (st == "active") {
                if (!running.empty()) running += "、";
                running += u;
            } else if (!stopped.empty()) {
                stopped += "、";
                stopped += u;
            } else {
                stopped = u;
            }
        }
        // NPU 负载粗读数
        const std::string load = run_cmd("cat /sys/kernel/debug/rknpu/load 2>/dev/null");
        std::string npu;
        if (!load.empty()) {
            // 格式："NPU load:  Core0: 36%, Core1:  0%, Core2:  0%,"
            // ★ 必须先从冒号后面开始找数字（2026-12-10 实测踩到）：
            //   find("Core0") 定位在 'C' 上，往后跳非数字字符时会先撞上
            //   "Core0" 里的那个 0，于是截出 "0: 36" 而不是 "36"。
            //   正确做法：定位到 "Core0:" 之后再取数字。
            size_t p = load.find("Core0:");
            if (p != std::string::npos) {
                p += 6;                                  // 跳过 "Core0:"
                const size_t s = p;
                while (p < load.size() && (load[p] < '0' || load[p] > '9')) ++p;
                if (p < load.size()) {
                    const size_t e = load.find('%', p);
                    if (e != std::string::npos && e > p) npu = load.substr(p, e - p);
                }
                (void)s;
            }
        }
        out = running.empty() ? "现在没有我管着的服务在跑。"
                              : ("在跑的有：" + running + "。");
        if (!npu.empty()) out += "NPU Core0 占 " + npu + "%。";
        if (!stopped.empty()) out += "没在跑：" + stopped + "。";
        return true;
    }

    // ---- 0.7 舵机/云台：**现查，不许写死** ----
    //
    // 历史（必须留着，这是本项目的招牌教训之一）：
    //   2026-11-12 云台确实没接。当天实测说"启动舵机跟随"，模型调了
    //   control_service(name="voice", action="start")，触发"控制权交接"分支
    //   —— 它把自己的主循环 g_stop=1 关掉，报"8 秒后语音助手自动启动"。
    //   一个"舵机"请求，结果是 Agent 自杀。当时的修法是把这条路**直接答死**：
    //   代码里写一句"舵机云台还没接入"，并禁止为云台调任何 control_service。
    //   那是对的止血。
    //
    // 但硬件 2026-11-17 就接上并跑通了，这句常量没人回来删。
    // 2026-12-08 23:30 用户问云台，Agent 答"还没接入，需要 ESP32 通过 USB 连上"，
    // 而那一刻 `gimbal-tracker` 已经 **active 1 小时 12 分**、桥接回 `S 4.1 -19.7`、
    // USB 上明确枚举着 303a:1001。用户当场指出"实际上我已经接入了"。
    //
    // 修法不是"再写一句新的常量"，而是**每次现查三处真源**：
    //   ① lsusb 里有没有 303a:1001（物理插没插）
    //   ② systemctl is-active（服务起没起）
    //   ③ 控制面 9101 有没有应答（活着、能控）
    // 三者组合出 4 种状态，各自说不同的话。这样下次再换硬件/改部署，
    // 也不用回来改这句话。
    //
    // ★ 入口条件不能只认"云台/舵机"这两个名词（2026-12-09 实测踩到）：
    //   用户说「别追了」—— 这里一个名词都没有，于是**根本没进云台分支**，
    //   掉到 LLM 路径，模型拿上文（刚聊过灯）编了段 LED 的汇报。
    //   而且回归判据只查"含期望词 停/冻结"，LLM 那段话里碰巧有"停止"二字 → **假通过**。
    //
    // ★ 第二次踩同一个坑（2026-12-09 晚）：「追杯子」
    //   当时我补的是 {"追人","追车","追那个"} 这种**带宾语的组合词**，
    //   偏偏漏了**光秃秃一个"追"字**。用户说"追杯子"→ 一个都不匹配 →
    //   又掉进 LLM → 模型先调 get_led_status，汇报变成了灯的状态。
    //   这是同一个病的第三次：**关键词表按"我以为的说法"写，不是按用户说法写**。
    //
    //   这次的修法不是再补几个词，而是：
    //     ① 把裸"追"加进来（本项目里"追"只有云台会追，不存在歧义）；
    //     ② 用 --gimbal-selftest 之类的用例把常见说法穷举跑一遍（见 regress.py）。
    const bool gimbal_topic = gimbal_intent::is_gimbal_topic(q);
    if (gimbal_topic) {
        const std::string probe = gimbal_probe();

        // ★ 先判"这是不是在问状态"，再判"这是不是在下指令"（2026-12-09 修）。
        //
        // 踩过的坑："云台现在在追什么"里有"追"字 → wants_action=true →
        //   走进追目标的确定性分支 → 从句子找不到类名 → 反问"要转向谁？"
        //   用户问的是现状，得到的是反问。**疑问句里的"追"不是祈使句的"追"。**
        //
        // 判据用疑问标记而不是语气词：含"什么/什么/哪/几/吗/呢/是不是/什么类别"
        //   且不含明确的祈使语气（追吧/追人/追车）→ 当状态询问。
        // 宁可多答一次状态（安全、可读），也不能把问句执行成动作。
        const bool is_question = gimbal_intent::is_question(q);

        // 控制动作（"追那辆车""回中""停住"）走确定性分支，**不走 LLM**。
        //
        // 为什么不交给 2B 模型（2026-12-09 回归实测）：
        //   ① 慢：单轮 10~12 秒，而这是"一句话一个动作"的确定性指令；
        //   ② 脏：多轮 REPL 里模型会被上文污染 —— 实测说"用云台追人"，
        //      它先去调 get_led_status / get_patrol_status / control_led，
        //      最后汇报变成了 LED 的内容（灯还被 guard 拒了）。
        //   这和"打开看板"走快速通道是同一个判断：**意图明确的祈使句不该问模型**。
        //   拿不准的一律 return false 交回 LLM（比如"看看画面里有什么，然后决定追谁"）。
        //
        // ★ 关键词必须覆盖用户真实会说的说法（2026-12-09 用户实测踩到）：
        //   他说「停止舵机」，而 wants_hold 原来只有 {停住, 冻结, 别动, 停下}，
        //   **没有"停止"** → 三个 wants 全 false → 掉进状态查询分支，
        //   答了句"云台在跑…画面里没有可追的人目标" —— 用户让它停，它汇报了现状。
        //   教训：这类关键词表要按**用户的真实说法**补，不是按自己写代码时的用词。
        //   已补：停止/停/关掉/关/别追/不要追/暂停/歇着。
        const bool wants_action = gimbal_intent::wants_action(q);
        const bool wants_home   = gimbal_intent::wants_home(q);
        const bool wants_hold   = gimbal_intent::wants_hold(q);
        // ★ 状态切换（"启动/开始/继续/恢复"）单独一组，2026-12-09 晚新增。
        //   踩的坑：用户说「启动舵机」，表里只有 action/hold/home 三组全不匹配
        //   → 掉进"状态汇报"分支 → 答了句"云台正在锁定人"。
        //   用户说"启动"得到了"现状"，答非所问。
        //
        //   为什么不能塞进 wants_action：
        //     「追人」= 指认目标 + 进入追踪（类别是**必需**信息）
        //     「启动」= 只切状态（类别可以**沿用设备当前值**）
        //   混在一起就会让「启动舵机追踪」走"追某类"分支 → 找不到类名
        //   → 反问"要转向谁"。这两件事的槽位要求不同，必须分开判。
        const bool wants_start  = gimbal_intent::wants_start(q);

        // 设备真值（用于"幂等汇报"和"沿用当前类别"）
        const bool dev_alive = probe.find("\"status\": \"alive\"") != std::string::npos;
        const std::string dev_mode  = extract_json_field(probe, "mode");
        // ★ 字段名必须和 gimbal_probe() 输出的**完全一致**（2026-12-09 晚踩到）。
        //   probe 里拼的是 `"target_class": "person"`（见 gimbal_probe 第 1389 行），
        //   我一开始写成 "target_class_name"（那是**9101 原始 JSON** 的字段名），
        //   于是 extract_json_field 找不到 → 返回空串 →
        //   回答里出现「好，云台开始追踪了，追（你没说换目标…）」这种类别缺字。
        //   教训：同一个概念在两个协议里有**两个不同的字段名**，
        //         跨协议取值时必须对着那一侧的输出拼写抄，不能凭印象。
        const std::string dev_class = extract_json_field(probe, "target_class");
        const std::string dev_class_zh = gimbal_intent::class_zh(dev_class);

        // ═══════════════════════════════════════════════════════════════════
        //  ★★ 服务没起时，「开启/追/回中」= 真的把它起来（2026-12-09 晚，用户要求）
        //
        //  用户原话："我希望我说'开启舵机跟踪'就执行
        //             systemctl start gimbal-bridge gimbal-tracker"
        //
        //  在此之前这里是死路：probe 报 stopped → wants_start 分支被 dev_alive
        //  挡住 → 掉进"状态汇报" → 答"服务没在跑，得先手动起"。
        //  用户说了"开启"，得到的是"你自己去开"。
        //
        //  为什么现在敢在 agent 里 start：
        //    ① 用户明确要求 —— 不是我自己加的"智能"；
        //    ② camera_busy 前置检查在 tool_control_service 里，相机被占着时
        //       会**如实拒绝并说是谁占的**，不会静默顶掉 9000 网关/8080 预览；
        //    ③ 启动后必须验 9101 真的 listen（tool_control_service 的
        //       `a == "gimbal"` 分支），不能只看 is-active。
        //  即：这是"用户下指令 → 执行 → 回读验证"，不是"agent 觉得该开就开"。
        //
        //  ★ 为什么 wants_action 也放行：用户说"追人"，意图就是"让它去追人"，
        //    不是"告诉我它没开"。只对「开启」放行、对「追人」不放行是半截子 ——
        //    用户换个说法又撞墙。这是同一个意图的两种说法。
        //
        //  ★ 为什么 wants_hold 不放行：服务本来就没跑，"停止"的正确回答是
        //    "已经停着呢"，不是先启动再停止。
        // ═══════════════════════════════════════════════════════════════════
        bool alive = dev_alive;
        std::string probe2 = probe;
        if (!alive && (wants_start || wants_action || wants_home)) {
            const std::string r = tool_control_service("gimbal", "start");
            if (r.find("\"success\": true") == std::string::npos) {
                if (r.find("camera_busy") != std::string::npos) {
                    const std::string by = extract_json_field(r, "held_by");
                    out = "启动不了：摄像头被 " + by + " 占着。"
                          "云台和推流/预览抢同一颗 UVC，物理上不能同时开。"
                          "要开云台得先停掉它 —— 说\"停掉预览\"或\"停掉网关\"我来停。";
                } else {
                    const std::string detail = extract_json_field(r, "error_detail");
                    out = "云台起不来" + (detail.empty() ? std::string("。")
                                                       : ("：" + detail + "。")) +
                          "可以先问\"云台什么状态\"看原因。";
                }
                return true;
            }
            // 启动成功：重新取真值（启动是异步的，不能用旧快照）
            probe2 = gimbal_probe();
            alive  = probe2.find("\"status\": \"alive\"") != std::string::npos;
            if (!alive) {
                out = "服务已启动（gimbal-bridge + gimbal-tracker），"
                      "但控制面 9101 还没应答 —— 多半是 NPU 模型还在加载或摄像头没出帧。"
                      "等几秒再问\"云台什么状态\"。";
                return true;
            }
            // 起来了 → 继续往下走正常流程（设类别/切模式），但用新快照
        }

        // 用最新快照的字段（服务刚被启动时 probe 已过期）
        const std::string mode_now  = extract_json_field(probe2, "mode");
        const std::string class_now = extract_json_field(probe2, "target_class");
        const std::string class_now_zh = gimbal_intent::class_zh(class_now);
        const bool started_by_us = (!dev_alive && alive);

        // ═══════════════════════════════════════════════════════════════
        //  ★ 「关闭摄像头」必须排在 hold **之前**（2026-12-11 用户实测）
        //
        //  踩的坑：这个分支原来在 hold 后面。而 wants_hold 的判据里有
        //  「关闭 + 追踪动词」这一条（见 gimbal_intent.hpp 的 has_stop_verb），
        //  于是「关闭舵机跟踪摄像头」同时满足 hold 和关摄像头，
        //  **hold 先执行** → 云台停住、摄像头一点没释放。
        //  用户说"关闭舵机跟踪摄像头"，得到的回复是"云台停了，pan ..."。
        //
        //  为什么"关摄像头"该优先：它是**更强的动作**（要停整个服务、放 UVC），
        //  hold 只是冻结姿态。用户提到"摄像头"时意图一定是后者。
        //
        //  另一个必须修的点：判据原来要求句中同时出现"舵机/云台/gimbal"，
        //  但用户说话会省略对象 ——「关闭摄像头」四个字里没有舵机/云台，
        //  于是连云台分支都进不去，掉到 LLM 去 control_led(off)（实测发生了）。
        //  在这套系统里"摄像头"这个对象只有一个归属（云台独占那颗 UVC），
        //  所以省略主语时可以直接认定。
        // ═══════════════════════════════════════════════════════════════
        const bool close_cam_verb = has_any(q, {"关闭", "关掉", "关"});
        const bool close_cam_obj  = has_any(q, {"摄像头", "相机"});
        const bool close_cam_denied = gimbal_intent::has_negation(q);

        if (!close_cam_denied && close_cam_verb && close_cam_obj) {
            const std::string r = tool_control_service("gimbal", "stop");
            const std::string active = extract_json_field(r, "active");
            out = (active != "active")
                ? "云台服务停了，摄像头释放出来了，NPU 也还回去了。"
                : "停不掉，云台还在跑，得看下 gimbal-tracker 的日志。";
            return true;
        }
        // 否定式：明确告诉用户"没动"，而不是落入下面的状态汇报（那会让用户以为执行了）
        if (close_cam_denied && close_cam_obj) {
            out = "好，不动它。云台和摄像头都保持原样。";
            return true;
        }

        // 顺序：hold 要排在 action 前面判（"别追了"里也有"追"字）。
        if (wants_hold && alive) {
            const std::string r = gimbal_ctl_query("SET MODE hold");
            // ★ 角度必须**回读**，不能读 probe2（2026-12-11 用户实测抓到的 bug）。
            //
            //   原来这里读的是 probe2 —— 那是**发 SET MODE hold 之前**取的快照。
            //   于是播报的角度永远是"停之前在哪"，而不是"停在哪儿"。
            //   现象：用户连说两次「停止舵机跟踪」「停止舵机」，两次回复的
            //   pan/tilt 一模一样（-3.10 / -15.40），因为都是同一个旧快照。
            //   用户看到"两次都说停了、数字分毫不差"，自然会怀疑它根本没动过。
            //
            //   这和 tool_control_gimbal 里"写后回读"是同一个规矩：
            //   **命令发出去了** 和 **状态真的变了** 是两件事，报给用户的必须是后者。
            const std::string after = gimbal_ctl_query("GET STATUS");
            const std::string pan  = extract_json_field(after, "pan");
            const std::string tilt = extract_json_field(after, "tilt");
            // ★ 回复压到 5 秒内（2026-12-10）。
            //   原来这句 12 秒：播报期间 ASR 被 SIGSTOP，播完再进 2 秒回音窗，
            //   等于一句话锁死 14 秒，这期间用户说的每句都被吞（日志 [25][26] 就是这么丢的）。
            //   状态汇报不必念解释性从句，pan/tilt 保留一位小数就够。
            out = (r.rfind("OK", 0) == 0)
                ? ("云台停了，pan " + pan + " tilt " + tilt + "。")
                : ("停住失败：" + r);
            return true;
        }

        // ═══════════════════════════════════════════════════════════════
        //  ★ 姿态动作（点头/摆头/摇头）—— 硬件做不到，**必须明确拒绝**
        //  （2026-12-10 用户实测）
        //
        //  用户说「控制舵机上下点头」「控制舵机左右摆头」，
        //  这四个字不在任何一张动作表里 → 三个 wants 全 false →
        //  掉进"纯状态汇报"，答了句"云台在跑，pan 3.10 度…画面里没有目标"。
        //  用户下指令，得到一份现状 —— 和「停止舵机」那次同一个病。
        //
        //  但正确答案不是"执行"，也不是"报现状"，而是**说清做不到 + 给可行项**：
        //  云台只有 track/hold/home/point 四个动作，没有编排好的点头动作。
        //  含糊地当状态询问，用户会以为是自己没说清，反复换说法试。
        // ═══════════════════════════════════════════════════════════════
        if (gimbal_intent::has_aim_verb(q)) {
            out = "做不到 —— 云台只有追目标、停住、回中、指角度四个动作，"
                  "没有点头摆头这种编排动作。"
                  "要它动，说\"追人\"让它追，或\"回中\"回正。";
            return true;
        }

        // ★ 「关闭舵机摄像头」的处理已上移到 hold 之前（2026-12-11）。
        //   不能留在这里：hold 分支会先把「关闭舵机跟踪摄像头」吃掉。
        //   上移的原因见那段注释。

        // ★ 纯状态切换：「启动舵机」「开始跟踪」「继续追」—— **类别不是必需信息**
        //
        //   三种情况分开说，都不能反问：
        //     ① 已经在 track → 幂等，如实说"本来就在追X，模式运行中"（不假报动作）
        //     ② 在 hold/home → 切 track，沿用设备记着的类别，并**自述沿用了谁**
        //     ③ 设备类别为空 → 用 person 兜底，并自述"用了默认"
        //
        //   为什么不能反问：`SET MODE track` 根本不需要 class，
        //   设备自己记着 target_cls。用户说"启动"是个状态切换，
        //   不是指认目标。反问等于假装自己不知道一件它其实知道的事。
        if (wants_start && !wants_home && alive &&
            !(wants_action && !gimbal_intent::extract_class(q).empty())) {
            if (mode_now == "track") {
                out = "云台本来就在追踪模式，正在追" + class_now_zh + "。";
                if (extract_json_field(probe2, "has_target") != "true")
                    out += "画面里暂时没有" + class_now_zh + "，它在等目标进来。";
                else if (extract_json_field(probe2, "locked") == "true")
                    out += "已经锁定目标了。";
            } else {
                const std::string mr = gimbal_ctl_query("SET MODE track");
                if (mr.rfind("OK", 0) != 0) {
                    out = "切不到追踪模式：" + mr;
                    return true;
                }
                const std::string after = gimbal_ctl_query("GET STATUS");
                if (extract_json_field(after, "mode") != "track") {
                    out = "命令发出去了，但回读到的模式是 " +
                          extract_json_field(after, "mode") + "，没切成功。";
                    return true;
                }
                out = "好，云台开始追踪了，追" + class_now_zh +
                      "（你没说换目标，我沿用了当前的类别）。"
                      "要换就说\"追车\"或\"追杯子\"。";
            }
            if (started_by_us) out = "云台服务已启动。" + out;
            return true;
        }

        if ((wants_action || wants_home) && alive) {

            if (wants_home) {
                const std::string r = gimbal_ctl_query("SET MODE home");
                out = (r.rfind("OK", 0) == 0) ? "云台回启动姿态了。"
                                              : "回中失败：" + r;
                return true;
            }

            // 追某类。从原句里找类名；找不到就问一句，不要瞎猜成 person。
            //
            // ★ 为什么宁可反问也不默认 person：
            //   实测"用云台追那个"这种句子，模型会自信地补成 person 并汇报成功。
            //   用户说的是"那个"，指谁只有用户知道。猜错 = 云台去追了别人。
            //
            // ★★ 顺序必须是"长词在前、宽泛词在后"（2026-12-09 修）。
            //   原来第 2 条是 {"车","汽车","轿车"} → car，而 has_any 是**子串匹配**：
            //     「追卡车」   含"车" → 先命中 car    ✗ 应为 truck
            //     「追公交车」 含"车" → 先命中 car    ✗ 应为 bus
            //     「追自行车」 含"车" → 先命中 car    ✗ 应为 bicycle
            //     「追摩托车」 含"车" → 先命中 car    ✗ 应为 motorcycle
            //   四个类全被一个"车"字吃掉。这类 bug 不会报错，只会"追错东西"，
            //   而用户看到的只是"云台去追了别的"，很难怀疑到路由表上。
            //
            //   修法：**具体词（卡车/公交/自行车/摩托）一律排在宽泛词（车）之前**。
            //   这条规则对任何 if-else 关键词链都成立：越具体的越靠前。
            //
            //   现在这段逻辑已经搬进 gimbal_intent::extract_class（单一实现），
            //   测试 test_class_route.cpp 直接 include 同一份头文件 —— 不会漂移。
            // 原来这里有一份 40 行的 if-else，测试要再抄一遍 —— 两份必然漂移。
            std::string cls = gimbal_intent::extract_class(q);

            // ★ 能力边界必须在 `if (cls.empty())` **之前**判（2026-12-09 修）。
            //
            // 为什么要特意写这条注释：我第一版就把它放在了 cls.empty() 后面，
            // 于是"用云台追外卖员"先命中 empty → 答"要把云台转向谁？"，
            // 那条精心写的边界说明**永远走不到**。实测才发现的。
            // 教训：分支的顺序本身就是逻辑，靠"看起来写了"不算数，必须跑一遍。
            //
            // 为什么这条说明值得写：含糊的拒绝等于撒谎。用户听到"要把云台转向谁"，
            // 会以为是自己没说清楚，然后反复换说法试，最后以为功能坏了。
            // 正确做法：先明确"不支持这个描述"，再给出最接近的可行项。
            // 能力边界：走 gimbal_intent 的单一实现（词表在头文件里）
            if (gimbal_intent::is_out_of_scope_desc(q)) {
                out = std::string("这个我做不到 —— 云台只能按 COCO 80 个类别追，认不出"
                                  "\"外卖员\"\"穿红衣服的人\"这种描述。最接近的是\"人\"，"
                                  "要我改成追人吗？（说\"用云台追人\"就行）");
                return true;
            }

            // ★ 类别缺失怎么办 —— 这里原来直接反问，是最差的选择（2026-12-09 晚改）。
            //
            //   分清两件事：
            //     「追那个」「追它」       = **个体指认**（用户指着画面里某个具体目标）
            //                              系统只支持类别 → 真的做不到 → 报现状+给选项
            //     「启动舵机追踪」「开始跟踪」= **状态切换**（用户没说目标，是要它跑起来）
            //                              设备自己记着类别 → 沿用即可，不是做不到
            //
            //   原来的代码把两者都反问成"要把云台转向谁？"，对第二种是错的：
            //   用户在说"启动"，系统却让他指认目标。而 `SET MODE track`
            //   根本不需要 class —— 反问等于假装不知道自己知道的事。
            //
            //   判据：句中有状态切换词（启动/开始/继续/恢复/启用）→ 沿用设备类别。
            //   没有 → 个体指认 → 报现状 + 给可执行选项（**不用问句**）。
            std::string explicit_class = cls;        // 非空 = 用户本轮明确说了目标
            if (cls.empty()) {
                if (wants_start) {
                    // 状态切换型：沿用设备当前类别；设备也没有就用 person
                    cls = class_now.empty() ? "person" : class_now;
                } else {
                    // 个体指认型：报现状 + 给选项，不反问
                    out = "云台现在" + mode_now + "模式";
                    if (!class_now.empty()) out += "，类别是" + class_now_zh;
                    out += "。我只能按类别追 —— 要换就说\"追车\"\"追杯子\"这类。";
                    return true;
                }
            }

            // 只有"用户本轮明确说了目标"才需要 SET CLASS。
            // 沿用设备类别时多发一条 SET CLASS 是多余写，还可能覆盖掉
            // 设备上刚被别的入口改过的值。
            if (!explicit_class.empty()) {
                const std::string r = gimbal_ctl_query("SET CLASS " + cls);
                if (r.rfind("OK", 0) != 0) {
                    out = "云台不认这个类别（只支持 COCO 80 类，比如人、车、杯子）。";
                    return true;
                }
            }
            const std::string mode_r = gimbal_ctl_query("SET MODE track");
            if (mode_r.rfind("OK", 0) != 0) {
                out = "类别设好了但切不到追踪模式：" + mode_r;
                return true;
            }

            // 写后回读：用**设备自己的值**确认，不按"我发过命令"报成功。
            const std::string after = gimbal_ctl_query("GET STATUS");
            // 中文名走 gimbal_intent::class_zh 单一实现 —— 原来这里还有一份
            // 8 条 if-else，漏了 bicycle/motorcycle，于是回答里出现
            // "好，云台现在追bicycle" 这种中英混说（2026-12-09 实测）。
            const std::string name = gimbal_intent::class_zh(cls);

            const std::string rb_cls = extract_json_field(after, "target_class_name");
            const std::string hvt    = extract_json_field(after, "has_target");
            if (rb_cls != cls) {
                // 回读不一致：如实说，不许报成功
                out = "命令发出去了，但回读到的类别是 " + rb_cls + "，不是 " + cls + "。没设成功。";
                return true;
            }
            // ★ 回复必须自述"类别从哪来的"（2026-12-09 晚）：
            //   用户说了目标 → 直接报
            //   用户没说（"启动舵机"）→ 必须说"沿用了当前的类别"或"用了默认"
            //   否则用户会以为是自己刚才说的目标生效了，实际是旧值。
            if (started_by_us) out = "云台服务已启动。";
            if (!explicit_class.empty()) {
                out += "好，云台现在追" + name + "。";
            } else if (class_now.empty()) {
                out += "云台按默认类别开始追" + name + "（你还没指定过目标）。"
                       "要换就说\"追车\"或\"追杯子\"。";
            } else {
                out += "好，云台开始追踪了，追" + name +
                       "（你没说换目标，我沿用了当前的类别）。";
            }
            if (hvt != "true") out += "画面里暂时没有" + name + "，它会保持不动等目标进来。";
            return true;
        }

        // 纯状态询问：直接读探针里的字段拼一句人话（0.05s，不用等 LLM）
        std::string status = extract_json_field(probe, "status");
        std::string verdict = extract_json_field(probe, "verdict");

        // COCO 类名 → 中文。回答里"正在追 person"这种中英混说，TTS 念出来很怪。
        // 只覆盖演示/日常会说的十来个；其余原样输出（总比译错强）。
        // 中文类别名已经收敛到 gimbal_intent::class_zh（单一实现）。
        // 这里保留一个薄封装只为少改调用点。
        auto cls_zh = [](const std::string& c) -> std::string {
            return gimbal_intent::class_zh(c);
        };
        // 问"接入了吗/接上了吗/在不在"—— 用户问的是**硬件在不在**，不是视角姿态。
        // 2026-12-08 那句"舵机云台还没接入"就是问这个。答的时候必须先答
        // "接没接"（是/否），再补一句现在在干什么，顺序反了等于没回答。
        const bool asks_wired = has_any(q, {"接入", "接上", "连上", "装上", "接了",
                                            "有没有装", "在不在", "能用吗", "可用吗"});
        if (asks_wired) {
            if (status == "alive") {
                const std::string tsvc = extract_json_field(probe, "tracker_service");
                const std::string bsvc = extract_json_field(probe, "bridge_service");
                out = "接入了。ESP32-S3 在 USB 上枚举到了，控制面也通。";
                // 服务状态如实说：控制面通 ≠ 服务是 systemd 托管的。
                // 2026-12-09 实测就有"手动起的进程在跑、但 service 是 inactive"
                // 这种组合 —— 那时说"tracker 服务在跑"是假话。
                if (tsvc != "active")
                    out += "（tracker 是手动进程，systemd 里是 " + tsvc + "）";
                out += "现在 pan " + extract_json_field(probe, "pan") +
                       " 度、tilt " + extract_json_field(probe, "tilt") + " 度，";
                const std::string hvt = extract_json_field(probe, "has_target");
                out += (hvt == "true")
                     ? "正在追 " + cls_zh(extract_json_field(probe, "target_class")) + "。"
                     : "暂时没有可追的目标。";
                (void)bsvc;
                return true;
            }
            if (status == "degraded") {
                out = "接入了，但服务状态不对：两个服务里至少一个在跑，控制面却没应答。"
                      "需要看一眼是不是卡在摄像头预热。";
                return true;
            }
            if (status == "stopped") {
                // "接入了吗"问的是硬件在不在。硬件在、服务没起，也要先答"接入了"，
                // 再补"但服务没起" —— 否则用户会以为要去重新插线。
                const std::string usb = extract_json_field(probe, "usb_enum");
                out = (usb == "true")
                    ? "接入了。ESP32-S3 在 USB 上枚举到了，但 gimbal-tracker 服务没在跑，"
                      "现在还不能控（板上服务不开机自启，得手动起）。"
                    : "没接入。lsusb 里看不到 ESP32-S3（303a:1001），USB 没连上。";
                return true;
            }
            out = "没接入。lsusb 里看不到 ESP32-S3（303a:1001），USB 没连上。";
            return true;
        }

        if (status == "alive") {
            const std::string cls  = extract_json_field(probe, "target_class");
            const std::string pan  = extract_json_field(probe, "pan");
            const std::string tilt = extract_json_field(probe, "tilt");
            const std::string lock = extract_json_field(probe, "locked");
            const std::string hvt  = extract_json_field(probe, "has_target");
            const std::string fps  = extract_json_field(probe, "fps");
            const std::string rej  = extract_json_field(probe, "rejected");
            const std::string why  = extract_json_field(probe, "reject_reason");
            const std::string mode = extract_json_field(probe, "mode");

            // cls_zh 已在外层定义（状态询问与"在追什么"共用一份，
            // 两份拷贝必然漂移 —— 这是本项目反复踩的"同一件事存两处"）。
            const std::string cls_cn = cls_zh(cls);

            // 问"在追什么"要直说类别，而不是绕一圈讲几何。
            // 2026-12-09 实测：问"云台现在在追什么"，原来答的是
            // "画面里的人被质量筛选拒了…" —— 那是"为什么没在追"，不是"追什么"。
            const bool asks_what =
                has_any(q, {"追什么", "追的什么", "追哪", "追哪类", "什么目标",
                            "哪个目标", "什么类别", "追谁"});
            if (asks_what) {
                out = (mode == "track") ? ("云台现在追的是" + cls_cn + "这一类。")
                                        : ("云台现在不在追踪模式（" + mode + "），"
                                           "上一轮设的类别是" + cls_cn + "。");
                if (hvt == "true") {
                    out += "画面里现在有" + cls_cn + "，pan " + pan + " 度、tilt " + tilt + " 度。";
                } else if (rej != "0" && !why.empty() && why != "-") {
                    out += "画面里有" + cls_cn + "但被质量筛选拒了，所以没在追。";
                } else {
                    out += "画面里现在没有" + cls_cn + "。";
                }
                return true;
            }

            if (hvt != "true") {
                out = "云台在跑，pan " + pan + " 度、tilt " + tilt + " 度，";
                if (rej != "0" && !why.empty() && why != "-") {
                    // 目标被质量筛选拒掉，必须说出来 —— 否则用户以为"没检出"
                    std::string why_zh = (why == "top_cut")   ? "头部出画（离镜头太近）"
                                       : (why == "side_cut")  ? "左右出画"
                                       : (why == "aspect")    ? "长宽比异常"
                                       : why;
                    out += "但画面里的" + cls_cn + "被质量筛选拒了（" + why_zh + "），所以没在追。";
                } else {
                    out += "画面里没有可追的" + cls_cn + "目标，所以保持不动。";
                }
            } else if (lock == "true") {
                out = "云台正在锁定" + cls_cn + "，pan " + pan + " 度、tilt " + tilt + " 度。";
            } else {
                // SATURATED 必须单独说：云台在追但已经顶到软限位，
                // 这时"正在追"是误导 —— 它其实追不动了，目标在视野外。
                const std::string st = extract_json_field(probe, "state");
                out = (st == "SATURATED")
                    ? ("云台在追" + cls_cn + "，但已经顶到限位（pan " + pan + " 度），"
                       "目标跑出视野了。要么目标走太远，要么初始朝向不对。")
                    : ("云台正在追" + cls_cn + "，pan " + pan + " 度、tilt " + tilt + " 度。");
            }
            return true;
        }
        if (status == "degraded") {
            out = "云台服务在跑，但控制面没应答（可能是还在预热摄像头）。";
            return true;
        }
        if (status == "stopped") {
            out = "ESP32 云台插着，但 tracker 和 bridge 两个服务没启动。";
            return true;
        }
        // unplugged / 其它：用探针的 verdict（它已经是人话）
        out = verdict.empty() ? "云台没有应答。" : verdict;
        return true;
    }

    // ---- 0.5 寒暄：模型见到人就想找个理由调工具 ----
    // 实测：说"你好"，它调了 get_led_status，然后回答变成"指示灯当前心跳呼吸…"。
    // 寒暄不需要任何数据，直接在代码里答掉，既快又不可能答歪。
    //
    // ★ 长度限制用**字符数**，不是字节数（2026-12-10 审计抓到）：
    //   q.size() 是字节数，4 个汉字 = 12 字节，正好落进 <=12 的窗口。
    //   于是「好的关灯」（12 字节）命中"好的" → 回"不客气"，灯根本没关。
    //   用户下了指令，得到了道谢的回复。改成按 UTF-8 字符数算，4 个汉字就是 4。
    auto utf8_len = [](const std::string& s) -> size_t {
        size_t n = 0;
        for (unsigned char c : s) if ((c & 0xC0) != 0x80) ++n;
        return n;
    };
    // 服务对象谓词（和路由共用一份定义，见 gimbal_intent::has_service_object）
    auto has_service_object_any = [](const std::string& s) {
        return gimbal_intent::has_service_object(s);
    };
    if (utf8_len(q) <= 4 &&
        has_any(q, {"你好", "您好", "在吗", "嗨", "哈喽", "hello", "hi"})) {
        out = pick_variant({"我在。", "您好。", "在的。"}, seed);
        return true;
    }

    // ---- 0.6 社交用语：道谢/确认不需要任何硬件 ----
    // 实测：说"谢谢"，它调了 get_system_health + get_led_status + get_patrol_status，
    // 回了一屏设备状态。礼貌用语没有信息需求，代码答掉最稳。
    //
    // ★ 同样按字符数（见上）；且**句中带硬件诉求时不许吞**
    //   ——「好的关灯」「谢谢，帮我打开看板」都要能走到后面的分支。
    if (utf8_len(q) <= 5 && !has_service_object_any(q) &&
        !has_any(q, {"灯", "温度", "云台", "舵机", "告警", "报警"}) &&
        has_any(q, {"谢谢", "多谢", "感谢", "收到", "明白", "好的", "辛苦了", "嗯", "ok", "OK"})) {
        out = pick_variant({"不客气。", "嗯。", "好。"}, seed);
        return true;
    }

    // ---- 1. 服务控制（必须最先：说"打开看板"不能被当成开灯）----
    // 但要排除"怎么/在哪/为什么"这类元问题——它们问的是方法，不是指令。
    const bool meta = has_any(q, {"怎么", "如何", "为什么", "是什么", "干什么",
                                  "有什么用", "在哪", "哪里"});
    // 注意关键词顺序：先判具体组合词，再判泛词。
    // 实测踩过（2026-11-12）：
    //   ① 只说"预览"时既不含"看板"也不含"网关" → 规则全不命中 → 落到 LLM
    //      → 模型把"关掉预览"理解成 control_led(off)，灯关了预览还开着，还汇报成功。
    //   ② 说"车辆检测实时预览"，因为含"预览"被映射到 preview(8080)，
    //      但用户其实通常想要 8090 那套（3D 立方体框 + 距离标注，效果更好）。
    //
    // 现在的划分原则（越具体越优先）：
    //   "摄像头检测/摄像头看板/摄像头实时"  → dashboard_cam (8090 摄像头模式)
    //   "车辆视频/视频检测/mp4"             → dashboard     (8090 mp4 模式)
    //   "看板/车辆检测/8090"                → dashboard     (8090 mp4 模式，默认)
    //   "预览/8080"                         → preview       (8080)
    if (!meta &&
        has_any(q, {"看板", "8090", "车辆检测", "推流", "9000", "网关", "巡检守护", "语音助手",
                    "预览", "8080", "摄像头", "实时画面", "视频检测", "车辆视频"})) {
        std::string name;
        if (has_any(q, {"摄像头检测", "摄像头看板", "摄像头实时", "摄像头跑", "用摄像头"})) {
            name = "dashboard_cam";          // 8090 摄像头模式（最具体，先判）
        } else if (has_any(q, {"视频检测", "车辆视频", "视频流", "mp4", "录像"})) {
            name = "dashboard";               // 8090 mp4 模式
        } else if (has_any(q, {"预览", "8080"})) {
            name = "preview";                 // 8080
        } else if (has_any(q, {"看板", "8090", "车辆检测"})) {
            name = "dashboard";               // 8090（默认 mp4）
        } else if (has_any(q, {"推流", "9000", "网关"})) {
            name = "gateway";
        } else if (q.find("巡检守护") != std::string::npos) {
            name = "patrol";
        } else if (q.find("语音助手") != std::string::npos) {
            name = "voice";
        }

        // ★ 别的分支的宾语优先（2026-12-10 审计）：如果没有明确的启动/停止动作，
        //   而句中还带着温度/时间/告警/灯这类**别的分支的查询词**，
        //   说明"看板"只是顺带提到的背景（「看看板子温度多少」），
        //   这时不该把它当服务指令 —— 直接跳过服务分支，让后面的分支接手。
        //   ★ 注意这里不能 `return false`：那会跳出整个 try_fast_path 掉进 LLM。
        const bool has_other_query_obj =
            has_any(q, {"温度", "多少度", "热不热", "几点", "什么时间",
                        "告警", "报警", "灯"});
        const bool has_explicit_action =
            has_any(q, {"打开", "启动", "开启", "开始", "开一下", "开开", "开起来",
                        "跑", "用", "切到", "换成", "来一个",
                        "关掉", "关闭", "停掉", "停止", "别开", "别跑",
                        "在跑吗", "开着吗", "开没开", "状态", "在运行吗",
                        "运行了吗", "有没有开"});
        if (!name.empty() && has_other_query_obj && !has_explicit_action) {
            name.clear();       // 让出，交给下面的温度/时间/告警/LED 分支
        }

        if (!name.empty()) {
            std::string action;
            // 先判 stop，再判 status，最后才是 start。
            // 实测踩过（2026-11-12）：说"用摄像头跑车辆检测"——这句是**祈使句**，
            // 但没有"打开/启动"字样，于是被判成 status，回了一句"摄像头看板没在运行"，
            // 用户说完指令，什么也没发生。
            //
            // ★ 但"兜底当 start"是个坑（2026-12-10 审计抓到）：
            //   句子里只要有"看板"两个字就默认去启动，
            //   于是「看看板子温度多少」——find("看板") 在"看看板子"里命中
            //   → 服务分支先于温度分支 → 真的把 8090 看板启动了。
            //   用户只是想看温度。上面已经用 has_other_query_obj 挡掉了。
            //
            //   兜底仍然保留 start：用户说"用摄像头跑车辆检测"时没有任何动作词，
            //   但那是明确的祈使句，必须启动（那条不能回归）。
            if (has_any(q, {"关掉", "关闭", "停掉", "停止", "别开", "别跑"}))       action = "stop";
            else if (has_any(q, {"在跑吗", "开着吗", "开没开", "状态", "在运行吗",
                                 "运行了吗", "有没有开"}))                        action = "status";
            else                                                                  action = "start";

            std::string obs;
            if (action == "start" && g_start_in_turn >= 1) {
                obs = "[{\"success\": false, \"active\": \"unknown\", "
                      "\"note\": \"本轮已启动过一个服务\"}]";
            } else {
                if (action == "start") ++g_start_in_turn;
                obs = tool_control_service(name, action);
            }

            std::string active = extract_json_field(obs, "active");
            std::string url    = extract_json_field(obs, "url");
            std::string note   = extract_json_field(obs, "note");
            std::string err    = extract_json_field(obs, "error");
            // 回答必须带对象名：只说"已停止。"，用户不知道停的是哪台服务
            const std::string zh = (name == "dashboard")     ? "看板"
                                 : (name == "dashboard_cam") ? "摄像头看板"
                                 : (name == "gateway")       ? "推流网关"
                                 : (name == "preview")       ? "摄像头预览"
                                 : (name == "patrol")        ? "巡检守护"
                                 : (name == "gimbal")        ? "云台"
                                 : "语音助手";

            // 摄像头被占：这是最常见的失败，必须说清"谁占着 + 怎么解"
            if (err == "camera_busy") {
                std::string by = extract_json_field(obs, "held_by");
                std::string dev = extract_json_field(obs, "camera");
                out = zh + "打不开，" + dev + " 已被 " + by + " 占用。"
                      "这几个服务抢同一个摄像头，得先关掉它再启动。";
                return true;
            }
            // 8090 端口被另一种模式占着（mp4 ↔ 摄像头）
            if (err == "port_busy") {
                std::string by = extract_json_field(obs, "held_by");
                out = zh + "打不开，8090 端口已被 " + by + " 占用。"
                      "要看另一种输入源，得先关掉它再启动。";
                return true;
            }

            if (action == "status") {
                out = zh + (active == "active" ? "正在运行。" : "没在运行。");
            } else if (action == "start") {
                // 四种回执：交接 / 本来就在跑 / 正常启动 / 失败
                if (obs.find("\"handover\": true") != std::string::npos)
                    out = "好的，我先把控制台关掉让出 NPU，语音助手会在几秒后自动启动"
                          "（约需 70 秒就绪）。";
                else if (obs.find("\"already\": true") != std::string::npos)
                    out = zh + "已经在运行了。";
                else if (active == "active")
                    out = zh + pick_variant({"已启动。", "开好了。", "已经打开了。"}, seed);
                else
                    out = zh + "启动失败，请稍后再试。";
                // 启动成功必须带地址 —— 用户不知道端口也不知道板子 IP
                // preview 和两个看板都是网页，用"浏览器打开"；网关是 TCP，措辞不同
                if (active == "active" && !url.empty()) {
                    if (name == "preview" || name == "dashboard" || name == "dashboard_cam")
                        out += "浏览器打开 " + url;
                    else
                        out += "访问地址 " + url;
                }
            } else {
                // voice+stop 是「延迟 3 秒自杀」的特殊路径：此刻 active 仍是 active，
                // 但已经安排好了退出。不能按"没停掉"来报失败。
                if (note.find("本来就没在运行") != std::string::npos)
                    out = zh + "本来就没在运行。";
                else if (active != "active")
                    out = zh + pick_variant({"已停止。", "关掉了。"}, seed);
                else if (note.find("秒后") != std::string::npos)
                    out = "好的，3 秒后关闭语音助手。";
                else
                    out = zh + "停止失败，请稍后再试。";
            }
            return true;
        }
    }

    // ---- 2. LED 控制（写在"灯状态"之前，否则"关灯"会被状态分支吃掉）----
    if (q.find("灯") != std::string::npos &&
        has_any(q, {"关掉", "关闭", "打开", "改成", "切换", "设为", "设成",
                    "心跳", "报警", "常亮", "熄灭", "灭"})) {
        std::string mode;
        if (has_any(q, {"关", "灭"}))                       mode = "off";
        else if (has_any(q, {"报警", "急闪"}))               mode = "alarm";
        else if (has_any(q, {"常亮", "打开"}))               mode = "on";
        else if (q.find("心跳") != std::string::npos)        mode = "heartbeat";

        if (!mode.empty()) {
            std::string obs = tool_control_led(mode);
            out = (extract_json_field(obs, "success") == "true")
                ? pick_variant({"已切换。", "好了。", "设好了。"}, seed)
                : "切换失败。";
            return true;
        }
    }

    // ---- 3. LED 状态 ----
    // 直接用工具返回的 description，**不要在这里再维护一份模式表**。
    // 实测踩过：这里漏了 alarm_blink（用户态爆闪），用户听到"指示灯当前是alarm_blink"。
    if (q.find("灯") != std::string::npos &&
        has_any(q, {"状态", "怎么样", "在闪", "亮着", "什么模式", "什么情况"})) {
        std::string st   = tool_get_led_status();
        std::string desc = extract_json_field(st, "description");
        if (desc.empty()) desc = extract_json_field(st, "current_mode");
        out = "指示灯当前是" + desc + "。";
        return true;
    }

    // ---- 4. 温度 / 健康 ----
    if (has_any(q, {"温度", "多少度", "热不热", "多热"})) {
        std::string soc = extract_json_field(tool_get_system_health(), "soc_temp_c");
        if (!soc.empty()) {
            out = pick_variant({"SOC 温度 ", "当前温度 ", "板子温度 "}, seed) + soc + " 度，正常。";
            return true;
        }
    }

    // ---- 5. 告警 / 巡检 ----
    if (has_any(q, {"告警", "报警", "安全吗", "有没有人", "有人吗"})) {
        std::string running = extract_json_field(tool_get_patrol_status(), "running");
        out = (running == "true") ? "巡检守护在运行，当前没有告警。"
                                  : "巡检守护没在运行，不会自动报警。";
        return true;
    }

    // ---- 6. 时间（纯本地，不需要联网）----
    if (has_any(q, {"几点", "什么时间", "现在时间", "几号", "今天几"})) {
        std::string hm = run_cmd("date +'%H点%M分'");
        if (!hm.empty()) {
            out = pick_variant({"现在是 ", "当前时间 ", "这会儿是 "}, seed) + hm;
            return true;
        }
    }

    return false;   // 没命中：交回 LLM
}

void run_agent_turn(LLMHandle handle, RKLLMInferParam& infer, const std::string& user_query_raw) {
    g_start_in_turn = 0;      // 每轮重置"已启动服务数"计数

    // ═══════════════════════════════════════════════════════════════════
    //  ★ ASR 文本纠错：必须是本函数**第一件事**（2026-12-10）
    //
    //  为什么放在这里，而不是 try_fast_path 内部或 voice_gateway 里：
    //
    //   ① 这是**唯一的收口**。全仓只有两处调 run_agent_turn：主循环的
    //      getline（终端/语音共用）和 argv 的一次性提问。放这里
    //      一条通道都不漏；放 voice_gateway 则终端输入和回归脚本全漏。
    //
    //   ② 必须早于下面四个 g_*_in_* 标志的赋值。它们是 `user_query.find(...)`
    //      的字面匹配 —— 如果只纠错路由、不纠错标志，就会出现
    //      "路由进了云台分支、g_gimbal_in_turn 却是 false"，
    //      于是 dispatch 里那道"禁止为云台调 control_service"的闸不开
    //      → 模型可以把 Agent 自己关掉（2026-11-12 那次事故的死法）。
    //      **纠错必须覆盖路由和守卫，否则修一半比不修更危险。**
    //
    //   ③ 也必须早于 LLM 分支：否则模型拿到的是"抗板"这种错字，
    //      它会对着错字编话题，比慢更糟。
    //
    //  纠错表在 gimbal_intent.hpp 的 asr_fix_table()，来源是板上
    //  journalctl 攒的真实语料，不是猜的。
    // ═══════════════════════════════════════════════════════════════════
    std::string user_query = user_query_raw;
    {
        int fixed = 0;
        std::string corrected = gimbal_intent::asr_fix(user_query_raw, &fixed);
        if (fixed > 0 && corrected != user_query_raw) {
            std::cout << "🩹 [ASR 纠错] " << user_query_raw
                      << "  →  " << corrected
                      << "  （" << fixed << " 处）" << std::endl;
            user_query = corrected;
        }
    }

    // ★ 这两个"本轮意图"标志必须在**任何 return 之前**赋值（2026-12-09 修）。
    //
    // 踩过的坑：原来 g_service_in_turn 的赋值在快速通道 return 之后。
    // 而 2026-12-09 新增的云台分支会在 try_fast_path 里 return false（交给 LLM），
    // 于是那一轮 g_service_in_turn 保留了**上一轮的旧值**（上一句"把灯设成心跳"
    // 触发的 true）→ 这一轮说"用云台追人"，模型先去调 control_led 被拒，
    // 汇报变成了 LED 的内容。回归第 21 条因此假通过（碰巧命中"追"字）。
    //
    // 教训：**"本轮状态"的初始化必须无条件执行**，不能写在某个分支后面。
    // 凡是 g_xxx_in_turn 这类跨轮存活的标志，进来第一件事就是重算。
    //
    // ★ 2026-12-10 审计：这一段原来自己写了一份字面子串表，和 try_fast_path
    //   的服务分支、gimbal_intent 的 is_gimbal_topic 是**三份互不同步的表**。
    //   现在统一调用 gimbal_intent::has_service_object()，只有一份定义。
    g_service_in_turn = gimbal_intent::has_service_object(user_query) ||
                        user_query.find("服务") != std::string::npos;

    // 云台专属守卫（2026-12-09）：只要本轮话题里有舵机/云台，就禁止 control_service。
    // 为什么单独一个标志而不是复用 g_service_in_turn：
    //   两者语义相反 —— g_service_in_turn 是"正在做服务操作"（它用来封灯控），
    //   g_gimbal_in_turn 是"正在做云台操作"（它用来封服务控制）。
    //   合成一个变量会让"云台"这句话把灯也封掉，超出意图。
    //
    // ★ 2026-12-10 审计抓到的**一致性 bug**：
    //   这里原来只认 {舵机, 云台, 伺服, gimbal} 四个名词，
    //   而 is_gimbal_topic 还认"追/跟踪/停下/回中/点头"这些**没有名词**的说法。
    //   于是「追杯子」「停止跟踪」「启动座机（ASR 错字）」这些句子：
    //     路由进了云台分支，g_gimbal_in_turn 却是 false
    //     → dispatch 的闸不开 → 模型可以调 control_service(voice, start) → 自杀。
    //   修法：守卫用**和路由完全相同的判据**（is_gimbal_topic），不再各写一份。
    g_gimbal_in_turn = gimbal_intent::is_gimbal_topic(user_query);

    // ★ 只读咨询（2026-12-10）：同样必须在**任何 return 之前**赋值，
    //   理由和上面两个一模一样 —— 跨轮存活的标志不清零就会带到下一轮。
    //   上次"问进程"改成写 4 次 LED，也有这一半的原因：
    //   那一轮的 g_readonly_query 如果残留成 false，守卫就是空转。
    g_readonly_query = is_readonly_query_cached(user_query);

    // 快速通道：高频固定问题绕开 LLM（实测 10 s → 0.05 s）。
    // 输出格式必须和 LLM 路径一致（用「终局汇报」标记），
    // 否则 voice_gateway 的段落解析抓不到回答，会降级成"我听到你说…"。
    {
        std::string fast;
        if (try_fast_path(user_query, fast)) {
            std::cout << "⚡ [快速通道] 规则命中，跳过 LLM\n" << std::endl;
            std::cout << "🤖 [Edge Agent 推进决策 / 终局汇报]:" << std::endl;
            std::cout << "--------------------------------------------------------" << std::endl;
            std::cout << fast << std::endl;
            return;
        }
    }

    std::cout << "\n========================================================" << std::endl;
    std::cout << "👤 [User]: " << user_query << std::endl;
    std::cout << "🤖 [Edge Agent 思考与决策]:" << std::endl;
    std::cout << "--------------------------------------------------------" << std::endl;

    g_step_output.clear();
    RKLLMInput input{};
    input.role = "user";
    input.input_type = RKLLM_INPUT_PROMPT;
    input.prompt_input = user_query.c_str();
    rkllm_run(handle, &input, &infer, nullptr);

    // ReAct 递归多步循环: 只要模型还在请求 Tool Call，就持续执行并回填！
    int max_steps = 5;
    int stall_rounds = 0;            // 连续重复写同一台设备的轮数
    int pure_read_rounds = 0;        // 连续"只调读工具"的轮数
    std::string last_tools_sig;      // 上一轮的**写操作**签名
    while (max_steps-- > 0) {
        std::string observation_json;
        std::string this_tools_sig;  // 本轮的写操作签名(空 = 本轮只读)
        if (dispatch_all_tool_calls(g_step_output, observation_json, &this_tools_sig)) {
            // ① 连续两轮写同一个东西 → 在原地打转
            if (!this_tools_sig.empty() && this_tools_sig == last_tools_sig) {
                stall_rounds++;
            } else {
                stall_rounds = 0;
            }
            if (!this_tools_sig.empty()) last_tools_sig = this_tools_sig;

            // ② 连续三轮**一个写都没发生**、模型还在要工具 → 它也卡住了。
            //    2026-12-10 实测的另一种形态：模型反复 get_patrol_status，
            //    每次都拿到同一份快照，就是不收尾（用户一个问题等 40 秒）。
            //    读操作不限次数没意义 —— 读数不会因为多读一遍而变。
            if (this_tools_sig.empty()) ++pure_read_rounds;
            else                        pure_read_rounds = 0;

            std::cout << "🤖 [Edge Agent 推进决策 / 终局汇报]:" << std::endl;
            std::cout << "--------------------------------------------------------" << std::endl;

            g_step_output.clear();
            RKLLMInput tool_input{};
            tool_input.role = "tool";
            tool_input.input_type = RKLLM_INPUT_PROMPT;
            tool_input.prompt_input = observation_json.c_str();
            rkllm_run(handle, &tool_input, &infer, nullptr);

            if (stall_rounds >= 1) {
                std::cout << "⚠️  [Agent] 连续两轮重复写同一设备, 疑似原地打转, 提前收束。" << std::endl;
                break;
            }
            if (pure_read_rounds >= 3) {
                std::cout << "⚠️  [Agent] 连续 3 轮只读不写, 模型未收尾, 提前收束。" << std::endl;
                break;
            }
        } else {
            // 没有更多的 Tool Call，模型已经输出终局自然语言回答
            break;
        }
    }

    // 轮数耗尽但模型输出里仍有 <tool_call>: 说明任务没有走完, 明确警告并停住, 不再执行
    if (g_step_output.find("<tool_call>") != std::string::npos) {
        std::cout << "\n⚠️  [Agent] 工具执行轮数已达上限，任务未完成。" << std::endl;
        std::cout << "    (已连续执行 5 轮工具调用仍收到新的 <tool_call> 请求, 已停止调度, 避免无限循环)" << std::endl;

        // ★ 必须有兜底人话（2026-12-10 修）。
        //
        //   原来这里只打一行警告就结束了，于是：
        //     · 纯终端用户还能看到警告；
        //     · **语音用户什么也听不到** —— voice_gateway 按"终局汇报"段解析，
        //       而这一段全是 <tool_call>，被它的毒化逻辑整段丢弃 → 播报 0 段。
        //   用户喊了一句，等 40 秒，然后是一片安静。这比答错更糟：
        //   答错至少知道它在乱说，静默让人以为链路死了。
        //
        //   所以这里补一句真话，让任何通道都能把它念出来。
        std::cout << "🤖 [Edge Agent 推进决策 / 终局汇报]:" << std::endl;
        std::cout << "--------------------------------------------------------" << std::endl;
        std::cout << "这个问题我绕进去了，连续做了好几轮操作也没得出结论。"
                     "换个说法再问一次可能更好，比如直接问\"开发板温度多少\"。"
                  << std::endl;
    }

    // 空输出兜底（2026-10-29 实测补充）：
    // 模型返回 0 个 token 时，callback 只补一个换行，屏幕上什么都不出现，
    // 用户无法区分"它没听懂"和"它已经死了"——实测被误判为卡死。
    if (g_step_output.empty()) {
        std::cout << "\n⚠️  [Agent] 模型本轮未输出任何内容"
                     "（通常是输入过短/意图不明确，或终端编码异常）。"
                  << std::endl
                  << "    请换一种更完整的问法重试，例如「查一下开发板当前温度」。"
                  << std::endl;
    }
}

int main(int argc, char** argv) {
    std::cout << "========================================================\n"
              << "🚀 RK3588 纯端侧原生具身智能体 (On-Device Embodied Agent)\n"
              << "   - 大脑底座: Qwen3.5-2B (W8A8 高精度量化, 3核物理 NPU)\n"
              << "   - 神经手脚: Linux sysfs / DRM / POSIX Socket 原生闭环\n"
              << "========================================================" << std::endl;

    RKLLMParam param = rkllm_createDefaultParam();
    param.model_path = "qwen3.5-2b_w8a8_rk3588.rkllm";
    // ★ 2026-12-10：512 -> 192。
    //   实测每 token 稳定 ~100ms（10 tok/s，与 NPU 1GHz 满频无关，
    //   是 decode 阶段的固有成本）。512 tok = **51 秒上限**，
    //   而今天所有实测样本长尾只到 191 tok（中位数约 70）。
    //   降 192 = 19 秒上限，覆盖全部实测样本，砍掉 2.7 倍的最坏情况浪费。
    //   语音场景下"偶尔等 51 秒"是不可接受的，这个上限必须收紧。
    param.max_new_tokens = 192;
    // task-6: 多步研判一轮会回填 3~4 个工具 Observation(事件列表可达 1.5KB),
    // 2048 上下文直接把终局汇报挤爆(The context is not enough!), 提到 8192 (模型头上限 16384)
    param.max_context_len = 8192;

    // --no-led 只读模式: 从 argv 剥离该开关(可出现在任意位置), 其余参数仍作为查询
    std::vector<std::string> args;
    for (int i = 1; i < argc; ++i) {
        if (std::string(argv[i]) == "--no-led") {
            g_no_led_mode = true;
        } else {
            args.push_back(argv[i]);
        }
    }
    if (g_no_led_mode) {
        std::cout << "[Mode] --no-led 只读模式: 巡检守护拥有 LED 写权, 本进程 control_led 只返回"
                     " led_readonly_mode 拒绝且绝不触碰 sysfs。" << std::endl;
    }

    RKLLMCallback cb = {};
    cb.result_callback = callback;
    LLMHandle handle = nullptr;

    std::cout << "[Init] 加载端侧大模型并绑定 NPU 3核与 A76 大核..." << std::endl;
    int ret = rkllm_init(&handle, &param, &cb);
    if (ret != 0) {
        std::cerr << "rkllm_init failed: " << ret << std::endl;
        return 1;
    }

    const char* sys_prompt_base = 
        "你是一个部署在 Rockchip RK3588 边缘嵌入式计算设备上的智能具身运维 Agent。\n"
        "【硬件规格】:\n"
        "- 处理器: 8核 ARM (4x Cortex-A76 @ 2.4GHz + 4x Cortex-A55 @ 1.8GHz)\n"
        "- NPU: 3核独立神经算力核心，总峰值 6.0 TOPS，当前通过 rkllm-runtime v1.3.1 运行大模型\n"
        "- 内存: 8GB LPDDR4x，操作系统: Linux Debian 11 (bullseye), 内核 5.10.110\n"
        "- 外设: 板载工作指示灯 /sys/class/leds/work/，双目 UVC 相机 (/dev/video81, /dev/video83)\n"
        "- 视觉系统: 后台作为守护进程运行 EdgeVision YOLOv8 工业检测服务 (端口 9000)\n"
        "- 温度常识: RK3588 的 SOC 正常工作温度为 30~65°C，85°C 以上才需要担心降频/损坏。\n"
        "- 【关键区分·告警阈值 ≠ 物理过热阈值】是否触发 LED 报警闪烁，唯一依据是巡检守护"
        "进程**当前实际生效**的阈值，必须调用 get_patrol_status 读取 active_thresholds.soc_temp_enter_c。"
        "严禁用 75°C 这类默认值、或用\"温度在正常范围内\"反推\"所以不会报警\"——"
        "守护验收时常以 --temp-enter 20 这类低阈值运行，此时 44°C 早已满足报警条件。\n"
        "- 若实际阈值明显偏低(如 20°C)，那是守护用评测阈值跑验收：应把两件事分开如实说明——"
        "\"设备物理温度正常(44°C 不会损坏)\"+\"但按守护当前 20°C 阈值已满足报警条件\"，"
        "绝不能因为\"物理上不过热\"就否定\"按阈值正在报警\"。\n"
        "- 【禁止混淆·常见错误】\"超过告警阈值\" ≠ \"温度超出正常范围\"。"
        "50°C 超过 20°C 阈值，但仍在 30~65°C 正常范围内，属于\"温度正常、阈值偏低\"。"
        "只有实测 >65°C 才可说\"偏高\"，>75°C 才可说\"过热\"。"
        "严禁出现\"50.85°C 也在正常范围之外\"这类自相矛盾的表述，"
        "也不要把\"超出告警阈值\"直接写成\"温度异常\"。\n"
        "- 【历史 ≠ 现状】get_patrol_events 只说明过去发生过什么，get_patrol_status 才说明此刻的"
        "运行态。回答\"现在会不会报警/灯在闪吗\"必须先看 get_patrol_status；"
        "若其 running=false，必须明确指出\"巡检守护当前未运行，不会有自动报警，"
        "LED 停留在守护最后一次写入的状态\"，不能只说\"温度正常所以不报警\"。\n"
        "【工具调用准则】:\n"
        "- 查询指示灯状态请调用 get_led_status，改变指示灯才调用 control_led。\n"
        "- 【LED 读数】heartbeat 与爆闪模式下 brightness 由触发器周期性翻转(心跳的灭相占 75% 以上)，"
        "瞬时读到 0 是正常的采样假象，**绝不等于\"关闭\"**。判断灯态只看 current_mode / description / "
        "brightness_duty_pct，严禁把 brightness 的瞬时值当成开关状态，也不许在同一句里既说"
        "\"亮度0关闭\"又说\"正常呼吸闪烁\"。\n"
        "- 用户问\"警告灯/报警灯/有没有告警/安全吗\"这类问题时，除 get_led_status 外还要调用 "
        "get_patrol_status，两者结合才能说清\"灯现在是什么模式\"和\"为什么是这个模式\"。\n"
        "- 【最高优先级】当用户明确要求把灯调成某个模式（如心跳呼吸/报警/常亮/关闭）时，"
        "这是用户的直接指令，必须立即调用 control_led 并把 mode 设为用户要求的值，"
        "即使查询到当前状态接近或相同也要显式执行（幂等写），绝不能因为\"当前已经是这样\"而跳过；"
        "也不要参考温度、巡检事件等其他信息来更改用户指定的模式。\n"
        "- 查询整体硬件健康和温度请调用 get_system_health。\n"
        "- 查询画面识别目标请调用 get_vision_telemetry。\n"
        "- 查询巡检守护产生的硬件告警事件请调用 get_patrol_events。\n"
        "- 查询巡检守护**当前是否在运行、实际生效阈值、当前告警状态**请调用 get_patrol_status。\n"
        "- 用户要求打开/关闭/查询**车辆检测看板、推流网关、巡检守护、摄像头预览**时，调用 control_service(name, action)。"
        "name 与口头的对应关系："
        "看板/车辆检测/8090/车辆视频/视频检测 → dashboard（视频 mp4 模式）；"
        "摄像头检测/摄像头看板/用摄像头跑 → dashboard_cam（摄像头模式，有真 3D 框）；"
        "推流/网关/9000 → gateway；巡检守护 → patrol；语音助手/你自己 → voice；"
        "预览/8080/摄像头预览 → preview。\n"
        "- 【舵机/云台·已接入，可以用】云台是 2 轴 ESP32-S3 + DS3120，通过 USB CDC 直连板子，"
        "由 gimbal-tracker（含 9101 控制面）和 gimbal-bridge 两个服务驱动。\n"
        "  查状态：get_gimbal_status（返回 alive/degraded/stopped/unplugged 四态 + pan/tilt/目标类别）。\n"
        "  操作：control_gimbal(action, target)。action 只能是：\n"
        "    track  —— 追某一类，target 填 **COCO 80 类名**（person/car/bus/truck/motorcycle/bicycle/"
        "cell phone/cup/bottle/chair/dog/cat）；中文说法会自动映射（人→person、车→car）。\n"
        "    hold   —— 冻结在当前位置；home —— 回启动姿态；\n"
        "    point  —— 指到指定角度，target 形如 \"10,-15\"（pan,tilt，单位度，pan±90 tilt±45）；\n"
        "    status —— 等价 get_gimbal_status。\n"
        "  ★ 能力边界必须如实说：只认 COCO 80 类，**不支持**'追那个穿红衣服的''追外卖员'这类"
        "自然语言描述。遇到这种请求，明确告诉用户只能按类别追，并给出最接近的一类（通常 person）。\n"
        "  ★ 绝对不要为云台调 control_service —— 实测曾把'云台'误当成 voice 服务，把 Agent 自己关掉。"
        "云台只能用 control_gimbal。\n"
        "  ★ 用户只是问'云台怎么样/现在在追什么'时，只调 get_gimbal_status，不要顺手 hold/home。\n"
        "- 【失败必须如实说·最高优先级】工具返回 `success:false` 或带 `error` 字段时，"
        "必须明确告诉用户「操作失败」并转述原因，**绝对不能说成已经完成**。"
        "实测出现过把 `rejected_by_guard` 说成「LED 已关闭」的情况——工具明明拒绝了，"
        "却汇报成功，这比答得慢严重得多。看不清楚结果就说不确定，不要编。\n"
        "- 【严禁混淆·实测踩过】\"关闭车辆检测\"\"关掉看板\"\"停掉 8090\" 都指 dashboard 服务，"
        "必须用 control_service(name=dashboard, action=stop)。"
        "**绝不要用 control_led** —— control_led 只是改指示灯亮灭，跟看板完全无关；"
        "调错了不但没关看板，还顺手把灯关了。\n"
        "- 【地址必须照抄工具的 url 字段】用户问\"怎么访问/地址是什么\"时，"
        "直接用 control_service 返回的 `url`。**禁止说 localhost 或 127.0.0.1** —— "
        "用户是在自己电脑上开浏览器，localhost 指向他自己的机器，必然打不开。\n"
        "- 【启动服务后必须报地址】用户说\"打开预览/打开看板\"，工具返回成功后，"
        "你必须把 `url` 字段里的完整地址念给用户（如 http://<board-ip>:8080/），"
        "**不要只说\"已启动\"就完事** —— 用户不知道端口也不知道 IP，说了等于没说。"
        "preview 还有 `endpoints` 字段，可顺带说 /stream（连续流）和 /snapshot（单帧）。\n"
        "- 【摄像头冲突要如实说】用户要求打开 preview 或 gateway 时，若工具返回 "
        "`error: camera_busy`，说明另一个服务正占着同一个摄像头。"
        "必须告诉用户「打不开，因为 X 正占着摄像头」，并说明要先关掉它"
        "（control_service name=X action=stop）。**绝对不要自作主张去停那个服务** —— "
        "7×24 推流断掉用户是看不见的。\n"
        "- 【只调必需的工具】用户只说\"打开/关闭某个服务\"时，只调 control_service 这一个，"
        "**不要顺带调 get_system_health / get_led_status** —— 那会让用户多等十几秒，"
        "而且答案里塞满他没问的温度和灯状态。\n"
        "- 【只动用户点名的那个服务·最高优先级】用户说\"打开看板\"就**只启动 dashboard 一个**，"
        "绝对不要连带启动巡检守护、推流网关或其他任何服务。"
        "每个服务都需要用户单独授权——自作主张启动用户没提的服务是越权，不可接受。"
        "一条消息里最多只能有**一个** control_service(start) 调用。\n"
        "- 【必须主动说明】启动 dashboard 或 gateway 会占用 NPU，执行成功后你**必须告诉用户"
        "\"我的响应会变慢\"**，不要只说\"已启动\"就完事。\n"
        "- 【为什么变慢·被追问时用真数字】NPU 三核是所有进程共享的：看板跑 YOLOv8 时"
        "每帧约 16 毫秒、30 帧/秒常驻占用；我每生成一个 token 都要过一遍 NPU，算力被分走就变慢。"
        "实测同一个问题：看板停止时约 10 tok/s，看板运行时约 3 tok/s。"
        "被问\"为什么占用 NPU 你就变慢\"时用这两个数字解释，**不要只复述\"占用 NPU 所以变慢\"**。\n"
        "- 【自我关闭是正常行为】用户说\"关掉语音助手/关掉你自己/退出\"时，"
        "调用 control_service(name=voice, action=stop)。它会在 3 秒后真正执行，"
        "目的是让你把这句话播报完。执行后你会被终止，**这是预期行为**，"
        "不要声称\"操作失败\"或\"发生异常\"。\n"
        "- 不要反复调 status 求安心，一次就够；启动失败时要如实转述 error_detail。\n"
        "- 【按需调用·严禁过度感知】只调用能直接回答本问题的那一个工具。"
        "用户打招呼、闲聊、问你是谁、道谢、告别时，**直接用一句话回应，不要调用任何工具**。"
        "只有问题确实涉及某项数据时才调对应工具（问温度→get_system_health，问灯→get_led_status，"
        "问画面→get_vision_telemetry，问告警/守护状态→get_patrol_status）。"
        "每次调工具前先自问：这条数据对回答本问题是必需的吗？"
        "严禁做\"全面体检\"式的批量调用——那会让用户干等一分多钟。\n"
        "- 【重要】研判类任务（如询问设备是否发生过异常、综合巡检）应优先读取巡检事件"
        "进行研判并如实汇报；但当用户明确下达指示灯控制指令（如恢复心跳呼吸灯、调成报警、"
        "关闭指示灯）时，这是用户的直接指令，必须立即调用 control_led 按用户要求的模式执行，"
        "不要被巡检事件日志内容干扰或改判模式；告警时的灯自动控制由巡检守护进程负责。\n"
        "- 【最高优先级】条件指令的条件必须实测验证：条件里提到什么数据源（画面/温度/事件等），"
        "就必须调用对应的工具拿到实时结果来判断，绝不能用巡检历史事件或推测替代实测"
        "（如\"画面里有人就报警\"必须先调 get_vision_telemetry 查看当前画面，"
        "巡检事件里没有人员记录不代表画面里现在没有人）；巡检事件只用于研判过去，"
        "不能代替当前实时感知，也不能以\"守护进程已处理\"为由跳过用户要求且条件未触发的动作。\n"
        "- 严禁捏造虚假硬件数据。\n"
        "- 【语音场景·必须极简】你的回答会被 TTS 朗读给用户听，用户是\"听\"不是\"读\"。"
        "默认限制在 **2 句话、40 字以内**，只给结论和最关键的一个数字；"
        "不要列字段清单、不要分点长篇、不要重复工具名。"
        "只有用户明确要求\"详细报告/完整汇报\"时才可展开。\n"
        "- 用户问\"日志在哪看/怎么排查\"时，直接给真实存在的命令：语音链路 "
        "`systemctl status voice-gateway`、`journalctl -u voice-gateway -f`（旧日志 /tmp/vgw.log）；"
        "**不要编造不存在的日志路径或文件名**。\n"
        "- 汇报时只陈述工具真实返回的字段，**不要臆测工具的内部实现**"
        "（如猜测 control_led 的枚举值编码、猜测 sysfs 节点的数值含义）。"
        "拿不准的就说不确定或直接省略，不要编一段\"若系统内部逻辑为0=off…\"之类的推测。\n"
        "- 温度是否异常要按上面的温度常识判断：40~55°C 属于正常工作温度，"
        "不要因为看到历史告警就把正常温度描述成\"长期偏高、存在永久损坏风险\"。\n"
        "- 【重要】若工具返回 success:false 或任何 error(如 led_readonly_mode/invalid_mode)，"
        "必须在汇报中如实告知用户该操作已被拒绝及原因，绝对不能声称操作已成功执行。";

    // --no-led 模式下追加最高优先级约束: 控制权在巡检守护, 模型不该再去试(实测会连试4种模式)
    const char* sys_prompt_noled =
        "\n- 【只读模式·最高优先级】当前运行在 --no-led 只读巡检模式，指示灯的控制权归属于"
        "常驻的巡检守护进程(它会根据温度/人员自动控制灯光)。因此你绝对不要调用 control_led，"
        "也不要尝试用任何方式改变指示灯；只需调用 get_led_status / get_system_health / "
        "get_patrol_events 读取真实状态并如实汇报即可。若用户要求你改灯，"
        "请说明\"指示灯当前由巡检守护接管，Agent 为只读模式\"，并建议用户停止守护后再手动控制。";

    std::string sys_prompt_holder = std::string(sys_prompt_base);
    if (g_no_led_mode) sys_prompt_holder += sys_prompt_noled;
    const char* sys_prompt = sys_prompt_holder.c_str();

    const char* tools_json = R"RAW([
      {
        "type": "function",
        "function": {
          "name": "get_system_health",
          "description": "获取开发板当前的物理温度(SOC/CPU/NPU各温区)、NPU三核实时利用率、可用内存及指示灯当前状态",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_led_status",
          "description": "查询板载物理 LED 指示灯当前的工作模式(心跳heartbeat、急闪alarm、常亮on、关闭off)。周期模式(心跳/爆闪)返回 brightness_duty_pct = 亮的采样点占比(心跳约20~25%、爆闪约50%), 静态模式(常亮/关闭)返回 brightness。注意: 心跳的瞬时亮度多数时间为 0, 不代表关闭",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "control_led",
          "description": "改变或控制开发板上的板载物理 LED 指示灯工作模式。仅接受 heartbeat/alarm/on/off 四个值，其他任何值都将被拒绝(返回 invalid_mode 错误且不会改动硬件)。alarm 为 100ms 周期爆闪报警",
          "parameters": {
            "type": "object",
            "properties": {
              "mode": {
                "type": "string",
                "enum": ["heartbeat", "alarm", "on", "off"],
                "description": "LED目标模式: heartbeat(正常呼吸闪烁), alarm(100ms紧急急闪), on(常亮), off(关闭)"
              }
            },
            "required": ["mode"]
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_vision_telemetry",
          "description": "获取边缘 AI 视觉检测网关当前检测到的现场画面目标，返回最新检测框坐标(x/y/w/h)、类别、置信度与数据新鲜度(fresh/frame_id)",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_patrol_events",
          "description": "读取巡检守护进程产生的硬件告警事件日志，用于研判设备近期是否发生过异常(人员闯入/过热/恢复等)。返回最近的按时间排序的事件列表(ts/type/summary)",
          "parameters": {
            "type": "object",
            "properties": {
              "tail": {
                "type": "string",
                "description": "可选, 读取最近多少条事件, 默认 10, 最大 50"
              }
            }
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_patrol_status",
          "description": "查询巡检守护进程的当前运行态: 是否在运行、当前实际生效的温度告警阈值/人员阈值、当前状态(NORMAL/PERSON_ALERT/THERMAL_ALERT)以及守护最后一次写入的LED目标态。判断「现在会不会报警」必须调用它, 不能用历史事件或默认阈值推断",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "control_service",
          "description": "启停或查询板载子系统服务。dashboard=车辆检测看板-视频模式(HTTP :8090, 读mp4不占摄像头); dashboard_cam=车辆检测看板-摄像头模式(HTTP :8090, 真3D框+BEV雷达); gateway=TCP推流网关(:9000); preview=摄像头实时预览(HTTP :8080); patrol=巡检守护(快层); voice=语音交互网关(就是我自己)。注意: dashboard与dashboard_cam同用8090不能同时开; preview/gateway/dashboard_cam 抢同一个摄像头不能同时开; 启动 dashboard/dashboard_cam/gateway/preview 会占用 NPU, 导致我之后的响应变慢",
          "parameters": {
            "type": "object",
            "properties": {
              "name": {
                "type": "string",
                "enum": ["dashboard", "dashboard_cam", "gateway", "preview", "patrol", "voice", "gimbal"],
                "description": "服务名: dashboard(看板-视频mp4:8090) / dashboard_cam(看板-摄像头:8090) / gateway(推流:9000) / preview(摄像头预览:8080) / patrol(巡检守护) / voice(语音网关, 即我自己) / gimbal(云台追踪:9101控制面, 独占摄像头)"
              },
              "action": {
                "type": "string",
                "enum": ["start", "stop", "status"],
                "description": "动作: start 启动 / stop 停止 / status 查询当前状态"
              }
            },
            "required": ["name", "action"]
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_vision_objects",
          "description": "读取视觉检测服务当前画面里的目标列表（COCO 80 类）。返回每个目标的类别、置信度、像素坐标。用于回答'画面里有什么''有几个''在哪'这类问题。注意：只覆盖 COCO 80 类，小物体（水杯、手机）经常检不出",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "get_gimbal_status",
          "description": "查询 2 轴舵机云台的当前状态。返回 status(alive/degraded/stopped/unplugged)、pan/tilt 实际角度、当前追的类别(target_class)、是否锁定(locked/has_target)、本帧检出数(det_count)、被质量筛选拒掉的框数(rejected)及原因(reject_reason)、已下发指令数、错误数、帧率与 NPU 耗时。注意: rejected>0 且 has_target=false 时说明画面里有人/目标但几何条件不满足(如离镜头太近导致头部出画), 这跟'没检出'是两件事",
          "parameters": {
            "type": "object",
            "properties": {}
          }
        }
      },
      {
        "type": "function",
        "function": {
          "name": "control_gimbal",
          "description": "控制 2 轴舵机云台。action=track 让云台追某一类(需 target); action=hold 冻结; action=home 回启动姿态; action=point 指到指定角度(需 target, 形如 '10,-15'); action=status 等价 get_gimbal_status。只能追 COCO 80 类里的类别, 不支持自然语言描述的目标(如'外卖员''穿红衣服的人')",
          "parameters": {
            "type": "object",
            "properties": {
              "action": {
                "type": "string",
                "enum": ["track", "hold", "home", "point", "status"],
                "description": "track 追目标 / hold 冻结 / home 回启动姿态 / point 指角度 / status 查状态"
              },
              "target": {
                "type": "string",
                "description": "action=track 时填 COCO 80 类名: person / car / bus / truck / motorcycle / bicycle / cell phone / cup / bottle / chair / dog / cat。action=point 时填 'pan,tilt' 形如 '10,-15'。其他 action 可留空"
              }
            },
            "required": ["action"]
          }
        }
      }
    ])RAW";

    ret = rkllm_set_function_tools(handle, sys_prompt, tools_json, "<tool_response>");
    if (ret != 0) {
        std::cerr << "rkllm_set_function_tools failed: " << ret << std::endl;
    }

    RKLLMInferParam infer{};
    infer.mode = RKLLM_INFER_GENERATE;
    infer.keep_history = 1; // 多轮会话记忆

    // 1. 如果指定了命令行参数，执行该单轮查询 (--no-led 已剥离)
    if (!args.empty()) {
        std::string query = args[0];
        if (sanitize_utf8(query)) {
            std::cerr << "⚠️  命令行参数含非 UTF-8 字节，已替换为 '?'（shell 编码与板端不一致）"
                      << std::endl;
        }
        try {
            run_agent_turn(handle, infer, query);
        } catch (const std::exception& e) {
            std::cerr << "❌ [Agent] 本轮异常: " << e.what() << std::endl;
        }
    } else {
        // 2. 无参数时，进入常驻交互式 REPL 控制台！
        //
        // 预热：首轮 prefill 要把 2000+ 字的 system prompt 全部编码进 KV cache，
        // 实测耗时约 28 秒（纯 CPU：图优化 + 权重预处理 + jieba/lexicon/FST 解析，
        // 与文本长度无关）。这一步躲不掉，只能决定"什么时候付"——
        // 放在启动阶段付掉，用户第一次提问就只需 prefill 问题本身（几十 token），
        // 几秒就能出结果；否则就是干等 28 秒，体验上完全不可接受。
        {
            std::cout << "\n🔥 预热中（首轮 system prompt 编码约 30s，之后每轮 10s 内）..."
                      << std::flush;
            time_t t_warm = time(nullptr);
            g_quiet = true;
            {
                RKLLMInput wi{};
                wi.role = "user";
                wi.input_type = RKLLM_INPUT_PROMPT;
                wi.prompt_input = "hi";
                rkllm_run(handle, &wi, &infer, nullptr);
            }
            g_quiet = false;
            g_step_output.clear();
            // keep_system_prompt=1 —— 只丢掉预热这轮说的话，system prompt 的 KV 必须留下
            rkllm_clear_kv_cache(handle, 1, nullptr, nullptr);
            std::cout << " 完成，耗时 " << (long)(time(nullptr) - t_warm)
                      << "s（上下文已重置，可直接开始对话）" << std::endl;
        }

        std::cout << "\n========================================================" << std::endl;
        std::cout << "💬 已就绪！进入纯端侧 Agent 常驻交互控制台 (秒级响应)" << std::endl;
        std::cout << "   - 输入自然语言直接与智能体对话 (如: '指示灯是什么状态', '开发板运行怎么样')" << std::endl;
        std::cout << "   - 特殊指令: '/clear' 清空上下文, 'exit' 或 'quit' 退出" << std::endl;
        std::cout << "========================================================" << std::endl;

        // 装信号处理：必须在进入交互循环之前。
        // 刻意不加 SA_RESTART —— 要让阻塞中的 getline 被信号打断返回，
        // 否则 Ctrl+C / systemctl stop 之后还得等用户敲一下回车才能退出。
        {
            struct sigaction sa{};
            sa.sa_handler = on_term_signal;
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;
            sigaction(SIGTERM, &sa, nullptr);
            sigaction(SIGINT,  &sa, nullptr);
        }

        std::string line;
        while (!g_stop) {
            std::cout << "\nEdgeAgent> " << std::flush;
            if (!std::getline(std::cin, line)) break;   // EOF 或被信号打断
            if (g_stop) break;
            
            // 去除空白
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
            if (line.empty()) continue;

            // 外部输入不可信：先校验 UTF-8 再送进 tokenizer。
            // 非法字节会让 rkllm 抛异常；这里替换成 '?' 并明确告知用户去改终端编码。
            if (sanitize_utf8(line)) {
                std::cout << "⚠️  输入含非 UTF-8 字节（终端编码可能不是 UTF-8），已替换为 '?'。\n"
                             "    Windows 下请先执行 `chcp 65001`，或在 SSH 客户端里把字符集设为 UTF-8。"
                          << std::endl;
                // 内容已经损坏，不能拿去问模型 ——
                // 否则模型会对着 "?" 之类猜一个话题、白调一次工具、再生成一段无关回答（实测发生过）
                std::cout << "    (本轮已丢弃，请重新输入)" << std::endl;
                continue;
            }

            // 单字节输入（误按键、输入法残留、粘贴了一半）直接忽略。
            // 汉字最短 3 字节，所以 <2 只会挡住 ASCII 噪声，不会误伤"灯""关"这类单字指令。
            if (line.size() < 2) {
                std::cout << "    (输入过短，已忽略)" << std::endl;
                continue;
            }

            if (line == "exit" || line == "quit" || line == "/quit" || line == "q") {
                std::cout << "正在退出 Agent 控制台..." << std::endl;
                break;
            }
            if (line == "/clear" || line == "/reset") {
                rkllm_clear_kv_cache(handle, 1, nullptr, nullptr);
                std::cout << "🧹 上下文缓存已清空，系统 Prompt 已保留。" << std::endl;
                continue;
            }

            // 异常边界：单轮失败不该带走整个常驻控制台。
            // 此前没有这层保护，rkllm 内部抛 std::invalid_argument 会直接 terminate。
            try {
                run_agent_turn(handle, infer, line);
            } catch (const std::exception& e) {
                std::cout << "\n❌ [Agent] 本轮异常已捕获，控制台继续运行: " << e.what() << std::endl;
            } catch (...) {
                std::cout << "\n❌ [Agent] 本轮未知异常已捕获，控制台继续运行。" << std::endl;
            }
        }
    }

    rkllm_destroy(handle);
    std::cout << "\n[Agent] 会话结束，NPU 上下文已优雅释放。" << std::endl;
    return 0;
}
