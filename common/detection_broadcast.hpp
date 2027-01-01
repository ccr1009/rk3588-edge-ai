#pragma once
#include <arpa/inet.h>
#include <cerrno>
#include <cstdio>
#include <cstdint>
#include <mutex>
#include <sys/socket.h>
#include <unistd.h>
#include <vector>

namespace edgevision {

// 在真实帧到达时接纳订阅者，不缓存旧检测。所有套接字非阻塞，
// 慢读者拥塞时断开，绝不在半包后拼接下一帧。无独立连接线程。
class DetectionBroadcast {
    static constexpr unsigned limit = 32;
    int listener_ = -1;
    std::vector<int> clients_;
    std::mutex lock_;
    uint32_t last_ = 0;
    bool published_ = false;

    static bool send_frame(int fd, const char* p, size_t n) {
        while (n) {
            const ssize_t sent = send(fd, p, n, MSG_NOSIGNAL | MSG_DONTWAIT);
            if (sent < 0 && errno == EINTR) continue;
            if (sent <= 0) return false;
            p += sent;
            n -= sent;
        }
        return true;
    }
public:
    ~DetectionBroadcast() {
        for (int fd : clients_) close(fd);
        if (listener_ >= 0) close(listener_);
    }
    bool start(uint16_t port) {
        listener_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
        int one = 1;
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (listener_ < 0 ||
            setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one)) ||
            bind(listener_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ||
            listen(listener_, limit)) {
            perror("detection listener");
            return false;
        }
        clients_.reserve(limit);
        return true;
    }
    template<class Frame>
    bool publish(const Frame& frame) {
        static_assert(sizeof(Frame) == 248, "unexpected detection frame layout");
        std::lock_guard<std::mutex> guard(lock_);
        const uint32_t id = frame.header.frame_id;
        // 多核完成顺序不等于采集顺序，按模 2^32 的帧号去掉迟到帧。
        if (published_ && (id == last_ || uint32_t(id - last_) >= 0x80000000u)) return true;
        last_ = id;
        published_ = true;
        for (unsigned i = 0; i < limit; ++i) {
            int fd = accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
            if (fd < 0) {
                if (errno == EAGAIN || errno == EWOULDBLOCK) break;
                if (errno == EINTR || errno == ECONNABORTED) continue;
                perror("detection accept");
                return false;
            }
            if (clients_.size() >= limit) { close(fd); continue; }
            int size = 4096;
            setsockopt(fd, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size));
            clients_.push_back(fd);
        }
        for (auto it = clients_.begin(); it != clients_.end();) {
            if (send_frame(*it, reinterpret_cast<const char*>(&frame), sizeof(frame))) ++it;
            else { close(*it); it = clients_.erase(it); }
        }
        return true;
    }
};
} // namespace edgevision
