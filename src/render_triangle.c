#include "render_triangle.h"

#include <stdio.h>
#include <string.h>

#include "gpu.h"

static const char triangle_wgsl[] =
    "struct VertexOut {\n"
    "    @builtin(position) position: vec4f,\n"
    "    @location(0) color: vec3f,\n"
    "};\n"
    "\n"
    "@vertex\n"
    "fn vs_main(@builtin(vertex_index) index: u32) -> VertexOut {\n"
    "    var positions = array<vec2f, 3>(\n"
    "        vec2f(0.0, 0.6),\n"
    "        vec2f(-0.6, -0.5),\n"
    "        vec2f(0.6, -0.5),\n"
    "    );\n"
    "    var colors = array<vec3f, 3>(\n"
    "        vec3f(1.0, 0.25, 0.2),\n"
    "        vec3f(0.2, 0.85, 0.3),\n"
    "        vec3f(0.25, 0.4, 1.0),\n"
    "    );\n"
    "    var out: VertexOut;\n"
    "    out.position = vec4f(positions[index], 0.0, 1.0);\n"
    "    out.color = colors[index];\n"
    "    return out;\n"
    "}\n"
    "\n"
    "@fragment\n"
    "fn fs_main(in: VertexOut) -> @location(0) vec4f {\n"
    "    return vec4f(in.color, 1.0);\n"
    "}\n";

bool tt_triangle_renderer_init(TtTriangleRenderer *r, WGPUDevice device, WGPUTextureFormat format,
                               char *err, size_t err_size) {
    memset(r, 0, sizeof *r);
    r->format = format;

    WGPUShaderSourceWGSL wgsl = WGPU_SHADER_SOURCE_WGSL_INIT;
    wgsl.code = tt_gpu_string_view(triangle_wgsl);
    WGPUShaderModuleDescriptor module_desc = WGPU_SHADER_MODULE_DESCRIPTOR_INIT;
    module_desc.nextInChain = &wgsl.chain;
    module_desc.label = tt_gpu_string_view("triangle shader");
    WGPUShaderModule module = wgpuDeviceCreateShaderModule(device, &module_desc);
    if (module == NULL) {
        snprintf(err, err_size, "could not create the triangle shader module");
        return false;
    }

    WGPUColorTargetState color_target = WGPU_COLOR_TARGET_STATE_INIT;
    color_target.format = format;
    color_target.writeMask = WGPUColorWriteMask_All;

    WGPUFragmentState fragment = WGPU_FRAGMENT_STATE_INIT;
    fragment.module = module;
    fragment.entryPoint = tt_gpu_string_view("fs_main");
    fragment.targetCount = 1u;
    fragment.targets = &color_target;

    WGPURenderPipelineDescriptor desc = WGPU_RENDER_PIPELINE_DESCRIPTOR_INIT;
    desc.label = tt_gpu_string_view("triangle pipeline");
    desc.vertex.module = module;
    desc.vertex.entryPoint = tt_gpu_string_view("vs_main");
    desc.primitive.topology = WGPUPrimitiveTopology_TriangleList;
    desc.primitive.frontFace = WGPUFrontFace_CCW;
    desc.primitive.cullMode = WGPUCullMode_None;
    desc.fragment = &fragment;

    r->pipeline = wgpuDeviceCreateRenderPipeline(device, &desc);
    wgpuShaderModuleRelease(module);
    if (r->pipeline == NULL) {
        snprintf(err, err_size, "could not create the triangle render pipeline");
        return false;
    }
    return true;
}

void tt_triangle_renderer_encode(const TtTriangleRenderer *r, WGPUCommandEncoder encoder,
                                 WGPUTextureView target, WGPUColor clear) {
    WGPURenderPassColorAttachment color = WGPU_RENDER_PASS_COLOR_ATTACHMENT_INIT;
    color.view = target;
    color.loadOp = WGPULoadOp_Clear;
    color.storeOp = WGPUStoreOp_Store;
    color.clearValue = clear;

    WGPURenderPassDescriptor pass_desc = WGPU_RENDER_PASS_DESCRIPTOR_INIT;
    pass_desc.label = tt_gpu_string_view("triangle pass");
    pass_desc.colorAttachmentCount = 1u;
    pass_desc.colorAttachments = &color;

    WGPURenderPassEncoder pass = wgpuCommandEncoderBeginRenderPass(encoder, &pass_desc);
    wgpuRenderPassEncoderSetPipeline(pass, r->pipeline);
    wgpuRenderPassEncoderDraw(pass, 3u, 1u, 0u, 0u);
    wgpuRenderPassEncoderEnd(pass);
    wgpuRenderPassEncoderRelease(pass);
}

void tt_triangle_renderer_release(TtTriangleRenderer *r) {
    if (r->pipeline != NULL) {
        wgpuRenderPipelineRelease(r->pipeline);
    }
    r->pipeline = NULL;
}
