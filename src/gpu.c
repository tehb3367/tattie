#include "gpu.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "diag.h"

#define TT_GPU_WAIT_TIMEOUT_NS (30ull * 1000ull * 1000ull * 1000ull)

static void gpu_fail(TtGpu *gpu, const char *fmt, ...) TT_PRINTF(2, 3);

static void gpu_fail(TtGpu *gpu, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(gpu->error, sizeof gpu->error, fmt, ap);
    va_end(ap);
    gpu->state = TT_GPU_FAILED;
}

WGPUStringView tt_gpu_string_view(const char *s) {
    WGPUStringView view = WGPU_STRING_VIEW_INIT;
    if (s != NULL) {
        view.data = s;
        view.length = strlen(s);
    }
    return view;
}

void tt_gpu_string_view_copy(WGPUStringView view, char *buf, size_t size) {
    if (size == 0u) {
        return;
    }
    size_t len = 0u;
    if (view.data != NULL) {
        len = view.length == WGPU_STRLEN ? strlen(view.data) : view.length;
    }
    if (len >= size) {
        len = size - 1u;
    }
    if (len > 0u) {
        memcpy(buf, view.data, len);
    }
    buf[len] = '\0';
}

static int view_len(WGPUStringView view) {
    if (view.data == NULL) {
        return 0;
    }
    size_t len = view.length == WGPU_STRLEN ? strlen(view.data) : view.length;
    return len > 4096u ? 4096 : (int)len;
}

static const char *view_data(WGPUStringView view) {
    return view.data != NULL ? view.data : "";
}

const char *tt_gpu_backend_name(WGPUBackendType backend) {
    switch (backend) {
    case WGPUBackendType_Null:
        return "null";
    case WGPUBackendType_WebGPU:
        return "webgpu";
    case WGPUBackendType_D3D11:
        return "d3d11";
    case WGPUBackendType_D3D12:
        return "d3d12";
    case WGPUBackendType_Metal:
        return "metal";
    case WGPUBackendType_Vulkan:
        return "vulkan";
    case WGPUBackendType_OpenGL:
        return "opengl";
    case WGPUBackendType_OpenGLES:
        return "opengles";
    default:
        return "undefined";
    }
}

const char *tt_gpu_adapter_type_name(WGPUAdapterType type) {
    switch (type) {
    case WGPUAdapterType_DiscreteGPU:
        return "discrete-gpu";
    case WGPUAdapterType_IntegratedGPU:
        return "integrated-gpu";
    case WGPUAdapterType_CPU:
        return "cpu";
    default:
        return "unknown";
    }
}

const char *tt_gpu_texture_format_name(WGPUTextureFormat format) {
    switch (format) {
    case WGPUTextureFormat_BGRA8Unorm:
        return "bgra8unorm";
    case WGPUTextureFormat_BGRA8UnormSrgb:
        return "bgra8unorm-srgb";
    case WGPUTextureFormat_RGBA8Unorm:
        return "rgba8unorm";
    case WGPUTextureFormat_RGBA8UnormSrgb:
        return "rgba8unorm-srgb";
    case WGPUTextureFormat_RGBA16Float:
        return "rgba16float";
    case WGPUTextureFormat_RGB10A2Unorm:
        return "rgb10a2unorm";
    default:
        return "other";
    }
}

static const char *device_lost_reason_name(WGPUDeviceLostReason reason) {
    switch (reason) {
    case WGPUDeviceLostReason_Destroyed:
        return "destroyed";
    case WGPUDeviceLostReason_CallbackCancelled:
        return "callback cancelled";
    case WGPUDeviceLostReason_FailedCreation:
        return "failed creation";
    default:
        return "unknown";
    }
}

static const char *error_type_name(WGPUErrorType type) {
    switch (type) {
    case WGPUErrorType_Validation:
        return "validation";
    case WGPUErrorType_OutOfMemory:
        return "out of memory";
    case WGPUErrorType_Internal:
        return "internal";
    default:
        return "unknown";
    }
}

static void on_device_lost(WGPUDevice const *device, WGPUDeviceLostReason reason,
                           WGPUStringView message, void *userdata1, void *userdata2) {
    (void)device;
    (void)userdata2;
    TtGpu *gpu = userdata1;
    if (reason == WGPUDeviceLostReason_Destroyed ||
        reason == WGPUDeviceLostReason_CallbackCancelled) {
        return;
    }
    gpu->device_lost = true;
    fprintf(stderr, "tattie: gpu: device lost (%s): %.*s\n", device_lost_reason_name(reason),
            view_len(message), view_data(message));
}

static void on_uncaptured_error(WGPUDevice const *device, WGPUErrorType type,
                                WGPUStringView message, void *userdata1, void *userdata2) {
    (void)device;
    (void)userdata2;
    TtGpu *gpu = userdata1;
    gpu->uncaptured_error_count += 1u;
    fprintf(stderr, "tattie: gpu: %s error: %.*s\n", error_type_name(type), view_len(message),
            view_data(message));
}

static void on_device(WGPURequestDeviceStatus status, WGPUDevice device, WGPUStringView message,
                      void *userdata1, void *userdata2) {
    (void)userdata2;
    TtGpu *gpu = userdata1;
    if (status != WGPURequestDeviceStatus_Success || device == NULL) {
        if (device != NULL) {
            wgpuDeviceRelease(device);
        }
        gpu_fail(gpu, "could not create a WebGPU device: %.*s", view_len(message),
                 view_data(message));
        return;
    }
    gpu->device = device;
    gpu->queue = wgpuDeviceGetQueue(device);
    gpu->state = TT_GPU_READY;
}

static void request_device(TtGpu *gpu) {
    WGPUDeviceDescriptor desc = WGPU_DEVICE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("tattie device");
    desc.defaultQueue.label = tt_gpu_string_view("tattie queue");
    desc.deviceLostCallbackInfo.mode = WGPUCallbackMode_AllowSpontaneous;
    desc.deviceLostCallbackInfo.callback = on_device_lost;
    desc.deviceLostCallbackInfo.userdata1 = gpu;
    desc.uncapturedErrorCallbackInfo.callback = on_uncaptured_error;
    desc.uncapturedErrorCallbackInfo.userdata1 = gpu;

    WGPURequestDeviceCallbackInfo cb = WGPU_REQUEST_DEVICE_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = on_device;
    cb.userdata1 = gpu;

    gpu->state = TT_GPU_REQUESTING_DEVICE;
    gpu->pending = wgpuAdapterRequestDevice(gpu->adapter, &desc, cb);
}

static void on_adapter(WGPURequestAdapterStatus status, WGPUAdapter adapter,
                       WGPUStringView message, void *userdata1, void *userdata2) {
    (void)userdata2;
    TtGpu *gpu = userdata1;
    if (status != WGPURequestAdapterStatus_Success || adapter == NULL) {
        if (adapter != NULL) {
            wgpuAdapterRelease(adapter);
        }
        gpu_fail(gpu, "no suitable WebGPU adapter: %.*s", view_len(message), view_data(message));
        return;
    }
    gpu->adapter = adapter;
    request_device(gpu);
}

bool tt_gpu_create_instance(TtGpu *gpu) {
    memset(gpu, 0, sizeof *gpu);
    gpu->state = TT_GPU_IDLE;
#if defined(TATTIE_PLATFORM_WEB)
    gpu->instance = wgpuCreateInstance(NULL);
#else
    static const WGPUInstanceFeatureName features[] = {WGPUInstanceFeatureName_TimedWaitAny};
    WGPUInstanceDescriptor desc = WGPU_INSTANCE_DESCRIPTOR_INIT;
    desc.requiredFeatureCount = sizeof features / sizeof features[0];
    desc.requiredFeatures = features;
    gpu->instance = wgpuCreateInstance(&desc);
#endif
    if (gpu->instance == NULL) {
        gpu_fail(gpu, "could not create a WebGPU instance");
        return false;
    }
    return true;
}

bool tt_gpu_begin_init(TtGpu *gpu, WGPUSurface compatible_surface) {
    if (gpu->instance == NULL) {
        gpu_fail(gpu, "WebGPU instance was not created");
        return false;
    }
    if (gpu->state != TT_GPU_IDLE) {
        gpu_fail(gpu, "GPU initialization already started");
        return false;
    }
    WGPURequestAdapterOptions options = WGPU_REQUEST_ADAPTER_OPTIONS_INIT;
    options.featureLevel = WGPUFeatureLevel_Core;
    options.powerPreference = WGPUPowerPreference_HighPerformance;
    options.compatibleSurface = compatible_surface;

    WGPURequestAdapterCallbackInfo cb = WGPU_REQUEST_ADAPTER_CALLBACK_INFO_INIT;
    cb.mode = WGPUCallbackMode_AllowProcessEvents;
    cb.callback = on_adapter;
    cb.userdata1 = gpu;

    gpu->state = TT_GPU_REQUESTING_ADAPTER;
    gpu->pending = wgpuInstanceRequestAdapter(gpu->instance, &options, cb);
    return gpu->state != TT_GPU_FAILED;
}

TtGpuState tt_gpu_poll(TtGpu *gpu) {
    if (gpu->instance != NULL) {
        wgpuInstanceProcessEvents(gpu->instance);
    }
    return gpu->state;
}

#if !defined(TATTIE_PLATFORM_WEB)
static bool gpu_pending(const TtGpu *gpu) {
    return gpu->state == TT_GPU_REQUESTING_ADAPTER || gpu->state == TT_GPU_REQUESTING_DEVICE;
}

bool tt_gpu_init_blocking(TtGpu *gpu, WGPUSurface compatible_surface) {
    if (!tt_gpu_begin_init(gpu, compatible_surface)) {
        return false;
    }
    while (gpu_pending(gpu)) {
        WGPUFutureWaitInfo wait = {gpu->pending, WGPU_FALSE};
        WGPUWaitStatus status =
            wgpuInstanceWaitAny(gpu->instance, 1u, &wait, TT_GPU_WAIT_TIMEOUT_NS);
        if (status == WGPUWaitStatus_TimedOut) {
            gpu_fail(gpu, "timed out waiting for the WebGPU %s",
                     gpu->state == TT_GPU_REQUESTING_ADAPTER ? "adapter" : "device");
        } else if (status != WGPUWaitStatus_Success) {
            gpu_fail(gpu, "waiting for the WebGPU %s failed",
                     gpu->state == TT_GPU_REQUESTING_ADAPTER ? "adapter" : "device");
        }
    }
    return gpu->state == TT_GPU_READY;
}
#endif

void tt_gpu_shutdown(TtGpu *gpu) {
    if (gpu->queue != NULL) {
        wgpuQueueRelease(gpu->queue);
        gpu->queue = NULL;
    }
    if (gpu->device != NULL) {
        wgpuDeviceRelease(gpu->device);
        gpu->device = NULL;
    }
    if (gpu->adapter != NULL) {
        wgpuAdapterRelease(gpu->adapter);
        gpu->adapter = NULL;
    }
    if (gpu->instance != NULL) {
        wgpuInstanceRelease(gpu->instance);
        gpu->instance = NULL;
    }
    if (gpu->state != TT_GPU_FAILED) {
        gpu->state = TT_GPU_IDLE;
    }
}
