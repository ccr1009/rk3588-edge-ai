#include "rknn_engine_dfl_free.h"

#include <iostream>
#include <fstream>
#include <chrono>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <vector>

#ifdef ENABLE_RKNN
#include "rknn_api.h"
#endif

#include "postprocess_dfl_free.h"

struct RKNNEngineDflFree::Impl {
    dflfree::Thresholds thresholds;
    std::vector<Detection> low_detections;
    NpuIo mode = NpuIo::Float;
    bool is_initialized = false;
    int input_w = 640;
    int input_h = 640;

    // 输出布局（RKNN 转换后可能是 (1,64,8400) 也可能是 (1,8400,64)）
    bool box_nhwc = false;
    bool cls_nhwc = false;
    int box_out_idx = 0;
    int cls_out_idx = 1;
    double infer_ms = 0.0;
    double decode_ms = 0.0;

#ifdef ENABLE_RKNN
    rknn_context ctx = 0;
    rknn_input_output_num io_num{};
    rknn_tensor_attr input{};
    std::array<rknn_tensor_attr, 2> attrs{};
    std::array<rknn_tensor_mem*, kInputSlots> slots{};
    std::array<rknn_tensor_mem*, 2> bound{};
    std::array<std::vector<float>, 2> floats;
    std::array<std::vector<int8_t>, 2> bytes;
    std::array<rknn_output, 2> outputs{};

    bool raw() const { return mode == NpuIo::Int8 || mode == NpuIo::Dma; }
    bool native(rknn_query_cmd cmd, const rknn_tensor_attr& a) const {
        rknn_tensor_attr b{};
        b.index = a.index;
        return rknn_query(ctx, cmd, &b, sizeof(b)) == 0 && b.type == a.type &&
               b.qnt_type == a.qnt_type && b.scale == a.scale && b.zp == a.zp &&
               b.fmt == a.fmt && b.n_dims == a.n_dims &&
               std::equal(a.dims, a.dims + a.n_dims, b.dims) &&
               b.size_with_stride == a.size && b.size == a.size;
    }

    bool prepare() {
        if (mode == NpuIo::Dma) {
            if (input.type != RKNN_TENSOR_INT8 || input.fmt != RKNN_TENSOR_NHWC ||
                input.qnt_type != RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC ||
                input.zp != -128 || std::abs(input.scale - 1.f / 255) > 1e-9f ||
                !std::isfinite(input.scale) || input.dims[3] != 3 ||
                input.size != 640 * 640 * 3 || !native(RKNN_QUERY_NATIVE_INPUT_ATTR, input))
                return false;
            input.pass_through = 1;
            for (auto& mem : slots) {
                mem = rknn_create_mem(ctx, input.size);
                if (!mem || !mem->virt_addr || mem->fd < 0 || mem->size < input.size) return false;
            }
        }
        for (unsigned i = 0; i < outputs.size(); ++i) {
            auto& attr = attrs[i];
            auto& out = outputs[i];
            out = {};
            out.index = i;
            out.want_float = !raw();
            out.is_prealloc = mode != NpuIo::Float;
            if (raw() && (attr.type != RKNN_TENSOR_INT8 ||
                          attr.qnt_type != RKNN_TENSOR_QNT_AFFINE_ASYMMETRIC ||
                          !std::isfinite(attr.scale) || attr.scale <= 0 ||
                          attr.zp < -128 || attr.zp > 127 || attr.size != attr.n_elems))
                return false;
            if (mode == NpuIo::Dma) {
                if (!native(RKNN_QUERY_NATIVE_OUTPUT_ATTR, attr)) return false;
                auto& mem = bound[i];
                mem = rknn_create_mem(ctx, attr.size);
                if (!mem || !mem->virt_addr || mem->fd < 0 || mem->size < attr.size ||
                    rknn_set_io_mem(ctx, mem, &attr) < 0) return false;
                out.buf = mem->virt_addr;
            } else if (mode == NpuIo::Int8) {
                bytes[i].resize(attr.size);
                out.size = attr.size;
                out.buf = bytes[i].data();
            } else if (mode == NpuIo::Prealloc) {
                floats[i].resize(attr.n_elems);
                out.size = attr.n_elems * sizeof(float);
                out.buf = floats[i].data();
            }
        }
        return true;
    }
#endif
};

#ifdef ENABLE_RKNN
namespace {
// 只在 RK3588 构建里存在：把平台无关的 NpuCore 映射成 RKNN 的核掩码
rknn_core_mask to_rknn_mask(NpuCore core) {
    switch (core) {
        case NpuCore::Core0: return RKNN_NPU_CORE_0;
        case NpuCore::Core1: return RKNN_NPU_CORE_1;
        case NpuCore::Core2: return RKNN_NPU_CORE_2;
        case NpuCore::All:   return RKNN_NPU_CORE_0_1_2;
        default:             return RKNN_NPU_CORE_AUTO;
    }
}
}  // namespace
#endif

RKNNEngineDflFree::RKNNEngineDflFree() : pImpl(std::make_unique<Impl>()) {}
RKNNEngineDflFree::~RKNNEngineDflFree() { release(); }

bool RKNNEngineDflFree::set_io(NpuIo mode) {
    if (pImpl->is_initialized) return false;
    pImpl->mode = mode;
    return true;
}

unsigned char* RKNNEngineDflFree::input_slot(unsigned index) const {
#ifdef ENABLE_RKNN
    if (index < kInputSlots && pImpl->is_initialized && pImpl->slots[index])
        return static_cast<unsigned char*>(pImpl->slots[index]->virt_addr);
#else
    (void)index;
#endif
    return nullptr;
}

bool RKNNEngineDflFree::set_thresholds(const dflfree::Thresholds& thresholds) {
    if (!thresholds.valid()) return false;
    pImpl->thresholds = thresholds;
    return true;
}

const std::vector<Detection>& RKNNEngineDflFree::last_low_detections() const {
    return pImpl->low_detections;
}

double RKNNEngineDflFree::last_infer_ms() const { return pImpl->infer_ms; }
double RKNNEngineDflFree::last_decode_ms() const { return pImpl->decode_ms; }

bool RKNNEngineDflFree::init(const std::string& model_path, NpuCore core) {
    std::cout << "[RKNNEngineDflFree] Initializing: " << model_path << std::endl;

    std::ifstream file(model_path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        std::cerr << "[-] Failed to open model: " << model_path << std::endl;
        return false;
    }
    const size_t model_size = static_cast<size_t>(file.tellg());
    file.seekg(0, std::ios::beg);
    std::vector<char> buf(model_size);
    if (!file.read(buf.data(), static_cast<std::streamsize>(model_size))) {
        std::cerr << "[-] Failed to read model data" << std::endl;
        return false;
    }

    // 读文件只是「拿数据的手段」，真正的初始化在内存版本里。
    // 这样 3 个 worker 可以共享同一份 g_model_data，不必各读一次盘。
    return init_from_memory(buf.data(), buf.size(), core);
}

bool RKNNEngineDflFree::init_from_memory(const void* model_data, size_t size, NpuCore core) {
#ifdef ENABLE_RKNN
    release();
    // rknn_init 要的是非 const 指针，但它不会改写这块内存
    int ret = rknn_init(&pImpl->ctx, const_cast<void*>(model_data),
                        static_cast<uint32_t>(size), 0, nullptr);
    if (ret < 0) {
        std::cerr << "[-] rknn_init failed: " << ret << std::endl;
        return false;
    }
    if (rknn_set_core_mask(pImpl->ctx, to_rknn_mask(core)) < 0) {
        std::cerr << "[-] rknn_set_core_mask failed" << std::endl;
        return false;
    }
    std::cout << "[+] core_mask=" << static_cast<int>(core)
              << (core == NpuCore::Auto ? " (AUTO，驱动调度)" : " (物理核硬绑定)") << std::endl;

    ret = rknn_query(pImpl->ctx, RKNN_QUERY_IN_OUT_NUM, &pImpl->io_num, sizeof(pImpl->io_num));
    if (ret < 0) {
        std::cerr << "[-] rknn_query(IO_NUM) failed" << std::endl;
        return false;
    }
    std::cout << "[+] Inputs=" << pImpl->io_num.n_input << " Outputs=" << pImpl->io_num.n_output << std::endl;

    // 输入属性
    if (pImpl->io_num.n_input != 1 || pImpl->io_num.n_output != 2) return false;
    auto& in_attr = pImpl->input;
    in_attr = {};
    in_attr.index = 0;
    if (rknn_query(pImpl->ctx, RKNN_QUERY_INPUT_ATTR, &in_attr, sizeof(in_attr)) < 0 ||
        in_attr.n_dims != 4 || in_attr.dims[0] != 1 || in_attr.n_elems != 640 * 640 * 3)
        return false;
    if (in_attr.fmt == RKNN_TENSOR_NHWC && in_attr.n_dims == 4) {
        pImpl->input_h = static_cast<int>(in_attr.dims[1]);
        pImpl->input_w = static_cast<int>(in_attr.dims[2]);
    }
    if (pImpl->input_w != 640 || pImpl->input_h != 640) return false;
    std::cout << "[+] Input " << pImpl->input_w << "x" << pImpl->input_h
              << " fmt=" << in_attr.fmt << " type=" << in_attr.type << std::endl;

    // 输出属性：按通道数识别哪个是 raw_box(64) / cls_sig(80)
    pImpl->box_out_idx = -1;
    pImpl->cls_out_idx = -1;
    for (uint32_t i = 0; i < pImpl->io_num.n_output; ++i) {
        auto& a = pImpl->attrs[i];
        a = {};
        a.index = i;
        if (rknn_query(pImpl->ctx, RKNN_QUERY_OUTPUT_ATTR, &a, sizeof(a)) < 0 || a.n_dims < 2) return false;

        // 找出「通道维」与「anchor 维」：anchor 维必须是 8400
        int ch = -1;
        bool nhwc = false;
        for (int d = 0; d < a.n_dims; ++d) {
            if (a.dims[d] == 8400) {
                // 另一维是通道；若最后一维是 8400 -> (1, C, 8400) 即 NCHW 风格
                nhwc = (d != a.n_dims - 1);
                ch = static_cast<int>(nhwc ? a.dims[a.n_dims - 1] : a.dims[a.n_dims - 2]);
                break;
            }
        }
        if (ch <= 0 || a.n_elems != 8400u * ch) return false;
        if (ch == 64) { pImpl->box_out_idx = static_cast<int>(i); pImpl->box_nhwc = nhwc; }
        else if (ch == 80) { pImpl->cls_out_idx = static_cast<int>(i); pImpl->cls_nhwc = nhwc; }

        std::cout << "    out[" << i << "] name=" << a.name << " dims=[";
        for (int d = 0; d < a.n_dims; ++d) std::cout << a.dims[d] << (d + 1 < a.n_dims ? "," : "");
        std::cout << "] ch=" << ch << " nhwc=" << nhwc << std::endl;
    }
    if (pImpl->box_out_idx < 0 || pImpl->cls_out_idx < 0) {
        std::cerr << "[-] 无法识别输出张量（需要 64ch 与 80ch 各一个）" << std::endl;
        return false;
    }

    if (!pImpl->prepare()) {
        std::cerr << "[-] incompatible RKNN I/O layout, quantization or memory binding" << std::endl;
        release();
        return false;
    }
    pImpl->is_initialized = true;
    return true;
#else
    (void)model_data; (void)size; (void)core;  // x86 Stub：没有 NPU
    std::cout << "[!] x86 Stub Mode (no NPU)" << std::endl;
    pImpl->is_initialized = true;
    return true;
#endif
}

bool RKNNEngineDflFree::run_inference(const unsigned char* rgb_data, int width, int height,
                                      std::vector<Detection>& detections) {
    pImpl->low_detections.clear();
    if (!pImpl->is_initialized) return false;

#ifdef ENABLE_RKNN
    if (!rgb_data || width != pImpl->input_w || height != pImpl->input_h) return false;
    const bool dma = pImpl->mode == NpuIo::Dma;
    if (dma) {
        unsigned slot = 0;
        while (slot < kInputSlots && input_slot(slot) != rgb_data) ++slot;
        if (slot == kInputSlots || rknn_set_io_mem(pImpl->ctx, pImpl->slots[slot], &pImpl->input) < 0)
            return false;
    } else {
        rknn_input in{};
        in.type = RKNN_TENSOR_UINT8;
        in.fmt = RKNN_TENSOR_NHWC;
        in.size = static_cast<uint32_t>(width * height * 3);
        in.buf = const_cast<unsigned char*>(rgb_data);
        if (rknn_inputs_set(pImpl->ctx, 1, &in) < 0) return false;
    }

    auto t0 = std::chrono::high_resolution_clock::now();
    if (rknn_run(pImpl->ctx, nullptr) < 0) return false;
    auto t1 = std::chrono::high_resolution_clock::now();
    pImpl->infer_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();

    auto& outs = pImpl->outputs;
    if (!dma && rknn_outputs_get(pImpl->ctx, outs.size(), outs.data(), nullptr) < 0) return false;
    auto t2 = std::chrono::high_resolution_clock::now();
    const int b = pImpl->box_out_idx, c = pImpl->cls_out_idx;
    if (pImpl->raw()) {
        const auto& box = pImpl->attrs[b];
        const auto& cls = pImpl->attrs[c];
        dflfree::decode_split_i8(static_cast<const int8_t*>(outs[b].buf),
                                static_cast<const int8_t*>(outs[c].buf),
                                {box.zp, box.scale}, {cls.zp, cls.scale},
                                pImpl->box_nhwc, pImpl->cls_nhwc, pImpl->input_w,
                                pImpl->thresholds, detections, pImpl->low_detections);
    } else {
        dflfree::decode_split(static_cast<const float*>(outs[b].buf),
                              static_cast<const float*>(outs[c].buf),
                              pImpl->box_nhwc, pImpl->cls_nhwc, pImpl->input_w,
                              pImpl->thresholds, detections, pImpl->low_detections);
    }
    auto t3 = std::chrono::high_resolution_clock::now();
    pImpl->decode_ms = std::chrono::duration<double, std::milli>(t3 - t2).count();

    return dma || rknn_outputs_release(pImpl->ctx, outs.size(), outs.data()) == 0;
#else
    // x86 Stub：没有 NPU。按 AGENTS.md 约定 3, 不产生任何假检测框 ——
    // 直接返回 false, 调用方应明确知道本平台无真实推理能力。
    (void)rgb_data; (void)width; (void)height;
    return false;
#endif
}

void RKNNEngineDflFree::release() {
#ifdef ENABLE_RKNN
    if (pImpl->ctx != 0) {
        auto free_mem = [&](rknn_tensor_mem*& mem) {
            if (mem) rknn_destroy_mem(pImpl->ctx, mem);
            mem = nullptr;
        };
        for (auto& mem : pImpl->slots) free_mem(mem);
        for (auto& mem : pImpl->bound) free_mem(mem);
        for (auto& buffer : pImpl->floats) std::vector<float>().swap(buffer);
        for (auto& buffer : pImpl->bytes) std::vector<int8_t>().swap(buffer);
        rknn_destroy(pImpl->ctx);
        pImpl->ctx = 0;
    }
#endif
    pImpl->is_initialized = false;
}
