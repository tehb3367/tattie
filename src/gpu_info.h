#ifndef TATTIE_GPU_INFO_H
#define TATTIE_GPU_INFO_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#include "gpu.h"

#define TT_GPU_INFO_TEXT_CAPACITY 256u

typedef struct TtGpuAdapterSummary {
    char vendor[TT_GPU_INFO_TEXT_CAPACITY];
    char architecture[TT_GPU_INFO_TEXT_CAPACITY];
    char device[TT_GPU_INFO_TEXT_CAPACITY];
    char description[TT_GPU_INFO_TEXT_CAPACITY];
    const char *backend;
    const char *adapter_type;
    uint32_t vendor_id;
    uint32_t device_id;
    bool has_limits;
    WGPULimits limits;
} TtGpuAdapterSummary;

bool tt_gpu_adapter_summary(const TtGpu *gpu, TtGpuAdapterSummary *out);
void tt_gpu_adapter_summary_write_json(FILE *out, const TtGpuAdapterSummary *summary,
                                       bool include_limits);
void tt_gpu_adapter_summary_print_text(FILE *out, const TtGpuAdapterSummary *summary,
                                       bool include_limits);

#endif
