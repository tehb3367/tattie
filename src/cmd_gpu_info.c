#include "cli_util.h"

#include <stdio.h>

#include "gpu.h"
#include "gpu_info.h"

#if defined(TATTIE_PLATFORM_WEB)

int tt_cmd_gpu_info(int argc, char **argv, bool json_mode) {
    int rc = tt_cli_reject_extra_args(argc, argv, "gpu-info", json_mode);
    if (rc != TT_EXIT_OK) {
        return rc;
    }
    tt_cli_error(json_mode, "gpu-info", "gpu-info is only available in native builds");
    return TT_EXIT_FAILURE;
}

#else

int tt_cmd_gpu_info(int argc, char **argv, bool json_mode) {
    int rc = tt_cli_reject_extra_args(argc, argv, "gpu-info", json_mode);
    if (rc != TT_EXIT_OK) {
        return rc;
    }

    TtGpu gpu;
    if (!tt_gpu_create_instance(&gpu) || !tt_gpu_init_blocking(&gpu, NULL)) {
        tt_cli_error(json_mode, "gpu-info", "%s", gpu.error);
        tt_gpu_shutdown(&gpu);
        return TT_EXIT_FAILURE;
    }

    TtGpuAdapterSummary summary;
    if (!tt_gpu_adapter_summary(&gpu, &summary)) {
        tt_cli_error(json_mode, "gpu-info", "could not query the WebGPU adapter info");
        tt_gpu_shutdown(&gpu);
        return TT_EXIT_FAILURE;
    }

    if (json_mode) {
        fputs("{\"ok\":true,\"command\":\"gpu-info\",\"headless\":true,\"adapter\":", stdout);
        tt_gpu_adapter_summary_write_json(stdout, &summary, true);
        fputs("}\n", stdout);
    } else {
        tt_gpu_adapter_summary_print_text(stdout, &summary, true);
        fputs("device: ok (headless, no window or surface)\n", stdout);
    }

    tt_gpu_shutdown(&gpu);
    return TT_EXIT_OK;
}

#endif
