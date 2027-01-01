// 只链接进测试二进制。给实际 RKNN 接口注入错误，绝不生成检测结果。
// g++ ... gateway_fault.cpp -Wl,--wrap=rknn_run,--wrap=rknn_init
#include <rknn_api.h>
#include <cstdlib>
extern "C" int __real_rknn_init(rknn_context*, void*, uint32_t, uint32_t, rknn_init_extend*);
extern "C" int __wrap_rknn_init(rknn_context* ctx, void* model, uint32_t size, uint32_t flags,
                               rknn_init_extend* ext) {
    return getenv("TEST_FAIL_INIT") ? -1 : __real_rknn_init(ctx, model, size, flags, ext);
}
extern "C" int __wrap_rknn_run(rknn_context, rknn_run_extend*) { return -1; }
