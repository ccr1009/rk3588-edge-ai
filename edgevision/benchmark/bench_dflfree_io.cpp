// 板端离线对照。缓存 highway 实帧，计时区间内无解码、渲染和跟踪。
#include "dashboard_media.hpp"
#include "rknn_engine_dfl_free.h"

#include <opencv2/videoio.hpp>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <future>
#include <stdexcept>
#include <vector>

namespace {
using Clock = std::chrono::steady_clock;
using Boxes = std::vector<Detection>;
struct Result {
    Boxes high, low;
    double ms = 0;
};

void require(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);
}

bool equal(const Boxes& a, const Boxes& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        const auto& u = a[i];
        const auto& v = b[i];
        if (u.class_id != v.class_id || u.score != v.score ||
            u.x1 != v.x1 || u.y1 != v.y1 || u.x2 != v.x2 || u.y2 != v.y2) return false;
    }
    return true;
}

void init(RKNNEngineDflFree& engine, const char* model, NpuIo io, NpuCore core) {
    dflfree::Thresholds cfg;
    cfg.collect_low = true;
    require(engine.set_thresholds(cfg) && engine.set_io(io) && engine.init(model, core), "init");
    require(!engine.set_io(NpuIo::Float), "changed mode after init");
}

void infer(RKNNEngineDflFree& engine, const unsigned char* rgb, Result& result) {
    const auto start = Clock::now();
    require(engine.run_inference(rgb, 640, 640, result.high), "inference");
    result.ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count();
    result.low = engine.last_low_detections();
}

void compare(const Result& result, const Result& ref, size_t i) {
    if (!equal(result.high, ref.high) || !equal(result.low, ref.low))
        throw std::runtime_error("detection mismatch at index " + std::to_string(i));
}

using Frames = std::vector<cv::Mat>;
using Results = std::vector<Result>;

// 各线程独占模型上下文，按原始下标分片写回。统一起跑，计时结束后逐框校验。
void measure(const char* model, const Frames& frames, const Results& ref,
             const char* name, int workers, NpuCore core) {
    std::array<RKNNEngineDflFree, 3> engines;
    Results out(frames.size());
    for (int w = 0; w < workers; ++w) {
        auto& engine = engines[w];
        init(engine, model, NpuIo::Int8, workers == 1 ? core : static_cast<NpuCore>(w));
        Result warm;
        for (int k = 0; k < 10; ++k) infer(engine, frames[k].data, warm);
    }
    std::vector<std::future<void>> jobs;
    // 如创建线程失败，先析构 gate 唤醒已启动的任务，再等待 jobs。
    std::promise<void> gate;
    auto ready = gate.get_future().share();
    for (int w = 0; w < workers; ++w) {
        jobs.push_back(std::async(std::launch::async, [&, w, ready] {
            ready.get();
            for (size_t i = w; i < out.size(); i += workers)
                infer(engines[w], frames[i].data, out[i]);
        }));
    }
    const auto start = Clock::now();
    gate.set_value();
    for (auto& job : jobs) job.get();
    const double sec = std::chrono::duration<double>(Clock::now() - start).count();
    std::vector<double> times;
    for (size_t i = 0; i < out.size(); ++i) {
        compare(out[i], ref[i], i);
        times.push_back(out[i].ms);
    }
    std::sort(times.begin(), times.end());
    printf("RESULT %s frames=%zu fps=%.3f p50_ms=%.3f p95_ms=%.3f exact=1\n",
           name, out.size(), out.size()/sec, times[times.size()/2], times[(times.size()*95-1)/100]);
}
} // namespace

int main(int argc, char** argv) try {
    require(argc == 3, "usage: bench_npu MODEL HIGHWAY_MP4");
    cv::setNumThreads(1);
    Frames frames;
    cv::VideoCapture cap(argv[2]);
    cv::Mat bgr;
    while (frames.size() <= 267 && cap.read(bgr)) {
        require(bgr.cols == 1920 && bgr.rows == 1080, "expected 1080p highway video");
        frames.emplace_back();
        edgevision::dashboard::center_letterbox(bgr, frames.back(), 640, 360, 0, 140, 640);
    }
    require(frames.size() == 267, "expected 267 frames");
    cap.release();
    Results ref(frames.size());
    RKNNEngineDflFree engine;
    for (auto io : {NpuIo::Float, NpuIo::Prealloc, NpuIo::Dma}) {
        init(engine, argv[1], io, NpuCore::Auto);
        Result result;
        size_t high = 0, low = 0;
        if (io == NpuIo::Dma)
            require(!engine.run_inference(frames[0].data, 640, 640, result.high), "unbound pointer");
        for (size_t i = 0; i < frames.size(); ++i) {
            auto* rgb = frames[i].data;
            if (io == NpuIo::Dma) {
                rgb = engine.input_slot(i % RKNNEngineDflFree::kInputSlots);
                require(rgb != nullptr, "missing input slot");
                cv::Mat dst(640, 640, CV_8UC3, rgb);
                cv::bitwise_xor(frames[i], cv::Scalar::all(128), dst);
            }
            infer(engine, rgb, result);
            if (io == NpuIo::Float) ref[i] = result;
            else compare(result, ref[i], i);
            high += result.high.size();
            low += result.low.size();
        }
        printf("CHECK io=%d frames=%zu high=%zu low=%zu\n", int(io), frames.size(), high, low);
        engine.release();
        require(!engine.input_slot(0), "stale slot");
    }
    for (int round = 0; round < 3; ++round) {
        for (int j = 0; j < 3; ++j) {
            switch ((round + j) % 3) {
                case 0: measure(argv[1], frames, ref, "core0", 1, NpuCore::Core0); break;
                case 1: measure(argv[1], frames, ref, "all", 1, NpuCore::All); break;
                case 2: measure(argv[1], frames, ref, "three", 3, NpuCore::Auto); break;
            }
        }
    }
    return 0;
} catch (const std::exception& e) {
    fprintf(stderr, "[FAIL] %s\n", e.what());
    return 1;
}
