#pragma once
#include <csignal>
#include <cstdio>
#include <fcntl.h>
#include <fstream>
#include <string>
#include <sys/file.h>
#include <sys/wait.h>
#include <unistd.h>

// Agent、巡检和 8088 共用。板上无 timer trigger，报警用独立 shell 驱动。
namespace work_led {
constexpr char trigger[] = "/sys/class/leds/work/trigger";
constexpr char brightness[] = "/sys/class/leds/work/brightness";
constexpr char pid_file[] = "/tmp/edgevision_led_alarm.pid";
constexpr char blink[] =
    "while true; do echo 255 > /sys/class/leds/work/brightness || exit 1; sleep 0.1;"
    " echo 0 > /sys/class/leds/work/brightness || exit 1; sleep 0.1; done";

inline bool write_node(const char* path, const char* value) {
    std::ofstream f(path);
    f << value;
    f.close();
    return bool(f);
}
inline int level() {
    int v;
    return std::ifstream(brightness) >> v ? v : -1;
}
inline pid_t blinking_pid() {
    pid_t pid = 0;
    if (!(std::ifstream(pid_file) >> pid) || pid <= 1) return 0;
    std::ifstream cmd("/proc/" + std::to_string(pid) + "/cmdline");
    std::string name, flag, script;
    std::getline(cmd, name, '\0');
    std::getline(cmd, flag, '\0');
    std::getline(cmd, script, '\0');
    // 兼容已在运行的旧版循环。不能仅凭可复用的 PID 发信号。
    if (flag != "-c" || (name != "sh" && name != "/bin/sh")) return 0;
    return script.find("while true; do echo 255 > /sys/class/leds/work/brightness") == 0 &&
           script.find("echo 0 > /sys/class/leds/work/brightness") != std::string::npos ? pid : 0;
}
inline bool stop() {
    pid_t pid = blinking_pid();
    if (pid) {
        if (kill(pid, SIGTERM) != 0 && errno != ESRCH) return false;
        for (int i = 0; i < 30 && blinking_pid() == pid; ++i) usleep(10000);
        if (blinking_pid() == pid) return false;
        waitpid(pid, nullptr, WNOHANG);
    }
    return unlink(pid_file) == 0 || errno == ENOENT;
}
inline bool start() {
    pid_t pid = fork();
    if (pid < 0) return false;
    if (!pid) {
        setsid();
        int fd = open("/dev/null", O_RDWR);
        if (fd < 0) _exit(1);
        for (int i = 0; i < 3; ++i) if (dup2(fd, i) < 0) _exit(1);
        if (fd > 2) close(fd);
        execl("/bin/sh", "sh", "-c", blink, (char*)nullptr);
        _exit(1);
    }
    int fd = open(pid_file, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    bool ok = fd >= 0 && dprintf(fd, "%d\n", int(pid)) > 0;
    if (fd >= 0) close(fd);
    bool on = false, off = false;
    for (int i = 0; ok && i < 25; ++i) {
        usleep(20000);
        int value = level();
        on |= value > 0;
        off |= value == 0 && on;
        if (on && off && blinking_pid() == pid) return true;
    }
    if (waitpid(pid, nullptr, WNOHANG) == 0) {
        kill(pid, SIGTERM);
        waitpid(pid, nullptr, 0);
    }
    unlink(pid_file);
    return false;
}
inline bool apply(const std::string& mode, std::string& error) {
    if (mode != "on" && mode != "off" && mode != "heartbeat" && mode != "alarm") {
        error = "invalid_mode";
        return false;
    }
    struct Lock {
        int fd = open("/run/edgevision-led.lock", O_CREAT | O_RDWR | O_CLOEXEC, 0600);
        ~Lock() { if (fd >= 0) close(fd); }
    } lock;
    error = "led_lock";
    if (lock.fd < 0 || flock(lock.fd, LOCK_EX)) return false;
    error = "stop_blink";
    if (!stop()) return false;
    const bool heartbeat = mode == "heartbeat";
    error = trigger;
    if (!write_node(trigger, heartbeat ? "heartbeat" : "none")) return false;
    std::string triggers;
    std::getline(std::ifstream(trigger), triggers);
    if (triggers.find(heartbeat ? "[heartbeat]" : "[none]") == std::string::npos) return false;
    error = brightness;
    if (mode == "alarm") {
        if (!start()) { write_node(trigger, "heartbeat"); return false; }
    } else if (!heartbeat) {
        if (!write_node(brightness, mode == "on" ? "255" : "0")) return false;
        int v = level();
        if (v < 0 || (v > 0) != (mode == "on")) return false;
    }
    error.clear();
    return true;
}
} // namespace work_led
