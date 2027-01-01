#ifndef EDGEVISION_RKNN_ENGINE_DFL_FREE_H
#define EDGEVISION_RKNN_ENGINE_DFL_FREE_H

// DFL-Free 版推理引擎：模型只输出 raw_box(64ch) + cls_sig(80ch)，
// DFL 解码与 NMS 全在本机 CPU 侧完成（见 postprocess_dfl_free.cpp）。
// 目的：干掉原模型里回退到 CPU 的 DFL 链（实测 18.44ms，占单帧 49%）。

#include <string>
#include <vector>
#include <memory>
#include "postprocess_dfl_free.h"

/**
 * NPU 核心选择。
 * 刻意不直接用 rknn_core_mask：rknn_api.h 只挂在 RK3588 分支的 include path 上，
 * x86 模拟构建根本拿不到它。用自定义枚举把 SDK 类型挡在 .cpp 内部，公共头文件保持平台无关。
 */
enum class NpuCore {
    Auto  = -1,   // 交给驱动调度（单 context / 跑 bench 时用）
    Core0 = 0,
    Core1 = 1,
    Core2 = 2,
    All = 3,   // 一个 context 协同使用三核
};

enum class NpuIo {
    Float,       // 兼容模式，输出由 RKNN 分配
    Prealloc,    // 预分配浮点输出
    Int8,        // 预分配量化输出
    Dma,         // 绑定原生 INT8 输入和输出
};

class RKNNEngineDflFree {
public:
    RKNNEngineDflFree();
    ~RKNNEngineDflFree();

    // 在 init 前选择。Dma 必须使用 input_slot() 返回的缓冲区，写入 RGB - 128。
    bool set_io(NpuIo mode);
    static constexpr unsigned kInputSlots = 3;
    // 仅 Dma 模式可用。同步推理结束前不可复用同一个槽，release 后指针失效。
    unsigned char* input_slot(unsigned index) const;

    // 每实例配置，非法值不改变现有设置。在推理线程启动前设置。
    bool set_thresholds(const dflfree::Thresholds& thresholds);
    // 仅供本帧使用，下一次 run_inference 清空。默认没有低分候选。
    const std::vector<Detection>& last_low_detections() const;

    /** @param core 多线程并行时必须各自绑一个物理核，否则全挤在默认核上、不报错只变慢 */
    bool init(const std::string& model_path, NpuCore core = NpuCore::Auto);

    /**
     * 从内存初始化。
     * 多个 worker 线程共享同一份模型数据时用这个，避免每个线程各读一次盘。
     * @note model_data 指向的内存需在引擎生命周期内保持有效（rknn_init 会引用它）。
     */
    bool init_from_memory(const void* model_data, size_t size,
                          NpuCore core = NpuCore::Auto);

    /** @param rgb_data RGB888（Dma 模式为原生有符号字节），尺寸必须等于模型输入边长（默认 640x640） */
    bool run_inference(const unsigned char* rgb_data, int width, int height,
                       std::vector<Detection>& detections);

    /** 纯推理耗时（不含后处理），用于和旧模型对比 */
    double last_infer_ms() const;
    double last_decode_ms() const;

    void release();

private:
    struct Impl;
    std::unique_ptr<Impl> pImpl;
};

#endif  // EDGEVISION_RKNN_ENGINE_DFL_FREE_H
