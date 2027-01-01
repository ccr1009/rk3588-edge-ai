#pragma once

#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>

namespace edgevision::dashboard {

// 单生产者、单消费者。一个等待位提供背压，不跨帧覆盖。正常关闭排空，错误取消唤醒两端。
template<class T>
class FrameQueue {
public:
    bool push(T&& frame) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return closed_ || !slot_; });
        if (closed_) return false;
        slot_.emplace(std::move(frame));
        changed_.notify_one();
        return true;
    }

    bool pop(T& frame) {
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [&] { return closed_ || slot_; });
        if (!slot_) return false;
        frame = std::move(*slot_);
        slot_.reset();
        changed_.notify_one();
        return true;
    }

    void close(bool cancel = false) {
        std::lock_guard<std::mutex> lock(mutex_);
        closed_ = true;
        if (cancel) slot_.reset();
        changed_.notify_all();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::optional<T> slot_;
    bool closed_ = false;
};

// read 返回 false 表示正常结束。process 留在调用线程，独占 NPU 和时序状态。
// 异常向调用者传播前先终止生产、解除队列等待、回收已启动的线程。
template<class Frame, class Read, class Process, class Publish>
void run_pipeline(bool async, Read read, Process process, Publish publish) {
    std::atomic<bool> cancelled{false};
    if (!async) {
        for (;;) {
            Frame frame;
            if (!read(frame, cancelled)) return;
            process(frame);
            publish(frame);
        }
    }

    FrameQueue<Frame> prepared, rendered;
    std::exception_ptr error;
    std::mutex error_mutex;
    auto fail = [&] {
        std::lock_guard<std::mutex> lock(error_mutex);
        if (!error) error = std::current_exception();
        cancelled = true;
        prepared.close(true);
        rendered.close(true);
    };

    std::thread reader, encoder;
    try {
        encoder = std::thread([&] {
            try {
                Frame frame;
                while (rendered.pop(frame)) publish(frame);
            } catch (...) { fail(); }
        });
        reader = std::thread([&] {
            try {
                for (;;) {
                    Frame frame;
                    if (cancelled || !read(frame, cancelled) || !prepared.push(std::move(frame))) break;
                }
                prepared.close();
            } catch (...) { fail(); }
        });
        Frame frame;
        while (prepared.pop(frame)) {
            process(frame);
            if (!rendered.push(std::move(frame))) break;
        }
        rendered.close();
    } catch (...) { fail(); }
    if (reader.joinable()) reader.join();
    if (encoder.joinable()) encoder.join();
    if (error) std::rethrow_exception(error);
}

}  // namespace edgevision::dashboard
