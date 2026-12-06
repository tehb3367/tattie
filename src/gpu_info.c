#include "gpu_info.h"

#include <inttypes.h>
#include <string.h>

#include "json_out.h"

typedef struct LimitField {
    const char *name;
    uint64_t (*get)(const WGPULimits *limits);
} LimitField;

#define TT_LIMIT_GETTER(field)                                                                    \
    static uint64_t limit_##field(const WGPULimits *limits) {                                     \
        return (uint64_t)limits->field;                                                           \
    }

TT_LIMIT_GETTER(maxTextureDimension2D)
TT_LIMIT_GETTER(maxTextureArrayLayers)
TT_LIMIT_GETTER(maxBindGroups)
TT_LIMIT_GETTER(maxBindingsPerBindGroup)
TT_LIMIT_GETTER(maxUniformBufferBindingSize)
TT_LIMIT_GETTER(maxStorageBufferBindingSize)
TT_LIMIT_GETTER(maxBufferSize)
TT_LIMIT_GETTER(maxVertexBuffers)
TT_LIMIT_GETTER(maxVertexAttributes)
TT_LIMIT_GETTER(maxColorAttachments)
TT_LIMIT_GETTER(maxComputeInvocationsPerWorkgroup)
TT_LIMIT_GETTER(maxComputeWorkgroupStorageSize)
TT_LIMIT_GETTER(minUniformBufferOffsetAlignment)
TT_LIMIT_GETTER(minStorageBufferOffsetAlignment)

static const LimitField limit_fields[] = {
    {"maxTextureDimension2D", limit_maxTextureDimension2D},
    {"maxTextureArrayLayers", limit_maxTextureArrayLayers},
    {"maxBindGroups", limit_maxBindGroups},
    {"maxBindingsPerBindGroup", limit_maxBindingsPerBindGroup},
    {"maxUniformBufferBindingSize", limit_maxUniformBufferBindingSize},
    {"maxStorageBufferBindingSize", limit_maxStorageBufferBindingSize},
    {"maxBufferSize", limit_maxBufferSize},
    {"maxVertexBuffers", limit_maxVertexBuffers},
    {"maxVertexAttributes", limit_maxVertexAttributes},
    {"maxColorAttachments", limit_maxColorAttachments},
    {"maxComputeInvocationsPerWorkgroup", limit_maxComputeInvocationsPerWorkgroup},
    {"maxComputeWorkgroupStorageSize", limit_maxComputeWorkgroupStorageSize},
    {"minUniformBufferOffsetAlignment", limit_minUniformBufferOffsetAlignment},
    {"minStorageBufferOffsetAlignment", limit_minStorageBufferOffsetAlignment},
};

bool tt_gpu_adapter_summary(const TtGpu *gpu, TtGpuAdapterSummary *out) {
    memset(out, 0, sizeof *out);
    out->backend = "undefined";
    out->adapter_type = "unknown";
    if (gpu->adapter == NULL) {
        return false;
    }
    WGPUAdapterInfo info = WGPU_ADAPTER_INFO_INIT;
    if (wgpuAdapterGetInfo(gpu->adapter, &info) != WGPUStatus_Success) {
        return false;
    }
    tt_gpu_string_view_copy(info.vendor, out->vendor, sizeof out->vendor);
    tt_gpu_string_view_copy(info.architecture, out->architecture, sizeof out->architecture);
    tt_gpu_string_view_copy(info.device, out->device, sizeof out->device);
    tt_gpu_string_view_copy(info.description, out->description, sizeof out->description);
    out->backend = tt_gpu_backend_name(info.backendType);
    out->adapter_type = tt_gpu_adapter_type_name(info.adapterType);
    out->vendor_id = info.vendorID;
    out->device_id = info.deviceID;
    wgpuAdapterInfoFreeMembers(info);

    WGPULimits limits = WGPU_LIMITS_INIT;
    if (wgpuAdapterGetLimits(gpu->adapter, &limits) == WGPUStatus_Success) {
        out->limits = limits;
        out->limits.nextInChain = NULL;
        out->has_limits = true;
    }
    return true;
}

void tt_gpu_adapter_summary_write_json(FILE *out, const TtGpuAdapterSummary *summary,
                                       bool include_limits) {
    fputs("{\"vendor\":", out);
    tt_json_write_string(out, summary->vendor);
    fputs(",\"architecture\":", out);
    tt_json_write_string(out, summary->architecture);
    fputs(",\"device\":", out);
    tt_json_write_string(out, summary->device);
    fputs(",\"description\":", out);
    tt_json_write_string(out, summary->description);
    fputs(",\"backend\":", out);
    tt_json_write_string(out, summary->backend);
    fputs(",\"adapter_type\":", out);
    tt_json_write_string(out, summary->adapter_type);
    fprintf(out, ",\"vendor_id\":%" PRIu32 ",\"device_id\":%" PRIu32, summary->vendor_id,
            summary->device_id);
    if (include_limits && summary->has_limits) {
        fputs(",\"limits\":{", out);
        for (size_t i = 0; i < sizeof limit_fields / sizeof limit_fields[0]; ++i) {
            fprintf(out, "%s\"%s\":%" PRIu64, i > 0u ? "," : "", limit_fields[i].name,
                    limit_fields[i].get(&summary->limits));
        }
        fputc('}', out);
    }
    fputc('}', out);
}

static const char *or_unknown(const char *s) {
    return s[0] != '\0' ? s : "(unknown)";
}

void tt_gpu_adapter_summary_print_text(FILE *out, const TtGpuAdapterSummary *summary,
                                       bool include_limits) {
    fprintf(out, "adapter: %s\n", or_unknown(summary->device));
    fprintf(out, "  vendor:       %s (0x%04" PRIx32 ")\n", or_unknown(summary->vendor),
            summary->vendor_id);
    fprintf(out, "  architecture: %s\n", or_unknown(summary->architecture));
    fprintf(out, "  device id:    0x%04" PRIx32 "\n", summary->device_id);
    fprintf(out, "  description:  %s\n", or_unknown(summary->description));
    fprintf(out, "  backend:      %s\n", summary->backend);
    fprintf(out, "  type:         %s\n", summary->adapter_type);
    if (include_limits && summary->has_limits) {
        fputs("limits:\n", out);
        for (size_t i = 0; i < sizeof limit_fields / sizeof limit_fields[0]; ++i) {
            fprintf(out, "  %-34s %" PRIu64 "\n", limit_fields[i].name,
                    limit_fields[i].get(&summary->limits));
        }
    }
}
