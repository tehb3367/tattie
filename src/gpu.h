#ifndef TATTIE_GPU_H
#define TATTIE_GPU_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <webgpu/webgpu.h>

#define TT_GPU_ERROR_CAPACITY 512u

typedef enum TtGpuState {
    TT_GPU_IDLE,
    TT_GPU_REQUESTING_ADAPTER,
    TT_GPU_REQUESTING_DEVICE,
    TT_GPU_READY,
    TT_GPU_FAILED
} TtGpuState;

typedef struct TtGpu {
    WGPUInstance instance;
    WGPUAdapter adapter;
    WGPUDevice device;
    WGPUQueue queue;
    TtGpuState state;
    WGPUFuture pending;
    bool device_lost;
    uint32_t uncaptured_error_count;
    char error[TT_GPU_ERROR_CAPACITY];
} TtGpu;

bool tt_gpu_create_instance(TtGpu *gpu);
bool tt_gpu_begin_init(TtGpu *gpu, WGPUSurface compatible_surface);
TtGpuState tt_gpu_poll(TtGpu *gpu);
#if !defined(TATTIE_PLATFORM_WEB)
bool tt_gpu_init_blocking(TtGpu *gpu, WGPUSurface compatible_surface);
#endif
void tt_gpu_shutdown(TtGpu *gpu);

void tt_gpu_string_view_copy(WGPUStringView view, char *buf, size_t size);
WGPUStringView tt_gpu_string_view(const char *s);
const char *tt_gpu_backend_name(WGPUBackendType backend);
const char *tt_gpu_adapter_type_name(WGPUAdapterType type);
const char *tt_gpu_texture_format_name(WGPUTextureFormat format);

#endif
