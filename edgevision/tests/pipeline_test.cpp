#include "dashboard_pipeline.hpp"
#include <chrono>
#include <iostream>
#include <memory>
#include <stdexcept>

using namespace edgevision::dashboard;
#define CHECK(expr) do { if (!(expr)) throw std::runtime_error(#expr); } while (false)

struct Frame {
    std::unique_ptr<int> payload;
    int id = 0;
};

static void verify(bool async, int count, int fault) {
    int captured = 0, processed = 0, published = 0;
    auto read = [&](Frame& f, const std::atomic<bool>&) {
        if (captured == count) return false;
        f.id = ++captured;
        if (fault == 1 && f.id == 5) throw std::logic_error("read");
        f.payload = std::make_unique<int>(f.id);
        return true;
    };
    auto process = [&](Frame& f) {
        CHECK(f.id == ++processed && *f.payload == f.id);
        if (fault == 2 && f.id == 5) throw std::logic_error("process");
        *f.payload *= 2;
    };
    auto publish = [&](Frame& f) {
        if (f.id % 4 == 0) std::this_thread::sleep_for(std::chrono::milliseconds(1));
        if (fault == 3 && f.id == 5) throw std::logic_error("publish");
        CHECK(f.id == ++published && *f.payload == f.id * 2);
    };
    try {
        run_pipeline<Frame>(async, read, process, publish);
        CHECK(!fault && published == count && processed == count && captured == count);
    } catch (const std::logic_error& e) {
        CHECK(fault && std::string(e.what()) == (fault == 1 ? "read" : fault == 2 ? "process" : "publish"));
    }
}

int main() {
    for (bool async : {false, true}) {
        for (int n : {0, 1, 2, 200}) verify(async, n, 0);
        for (int stage = 1; stage <= 3; ++stage) verify(async, 100, stage);
    }
    FrameQueue<int> queue;
    CHECK(queue.push(1));
    queue.close();
    int value;
    CHECK(!queue.push(2) && queue.pop(value) && value == 1 && !queue.pop(value));
    std::cout << "pipeline_test OK\n";
}
