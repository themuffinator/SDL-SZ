/*
  Simple DirectMedia Layer
  Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

  This software is provided 'as-is', without any express or implied
  warranty.  In no event will the authors be held liable for any damages
  arising from the use of this software.

  Permission is granted to anyone to use this software for any purpose,
  including commercial applications, and to alter it and redistribute it
  freely, subject to the following restrictions:

  1. The origin of this software must not be misrepresented; you must not
     claim that you wrote the original software. If you use this software
     in a product, an acknowledgment in the product documentation would be
     appreciated but is not required.
  2. Altered source versions must be plainly marked as such, and must not
     misrepresented as being the original software.
  3. This notice may not be removed or altered from any source distribution.
*/

#include "SDL_internal.h"
#include "gpu/SDL_sysgpu.h"
#include "regression.h"

/* ========================================================================= */
/* White-Box Instrumented Mock GPU Backend for Hot-Reload & Retirement Tests */
/* ========================================================================= */

typedef struct HRShader
{
    ShaderCommonHeader common;
    Uint32 version_tag;
    bool released;
} HRShader;

typedef struct HRGfxPipeline
{
    GraphicsPipelineCommonHeader common;
    Uint32 vs_version;
    Uint32 fs_version;
    bool released;
} HRGfxPipeline;

typedef struct HRComputePipeline
{
    ComputePipelineCommonHeader common;
    Uint32 version_tag;
    bool released;
} HRComputePipeline;

typedef struct HRTexture
{
    TextureCommonHeader common;
} HRTexture;

typedef struct HRCommandBuffer
{
    CommandBufferCommonHeader common;
} HRCommandBuffer;

typedef struct HRMockDriver
{
    Uint32 shaders_created;
    Uint32 shaders_released;
    Uint32 gfx_created;
    Uint32 gfx_released;
    Uint32 compute_created;
    Uint32 compute_released;
    HRGfxPipeline *last_bound_gfx;
    HRComputePipeline *last_bound_compute;
} HRMockDriver;

static void HR_DestroyDevice(SDL_GPUDevice *device)
{
    SDL_free(device->driverData);
    SDL_free(device);
}

static SDL_GPUShader *HR_CreateShader(SDL_GPURenderer *driverData, const SDL_GPUShaderCreateInfo2 *info)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRShader *s = (HRShader *)SDL_calloc(1, sizeof(HRShader));
    REQUIRE(s != NULL);
    if (info->code && info->code_size >= sizeof(Uint32)) {
        SDL_memcpy(&s->version_tag, info->code, sizeof(Uint32));
    }
    d->shaders_created++;
    return (SDL_GPUShader *)s;
}

static void HR_ReleaseShader(SDL_GPURenderer *driverData, SDL_GPUShader *shader)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRShader *s = (HRShader *)shader;
    REQUIRE(!s->released);
    s->released = true;
    d->shaders_released++;
    SDL_free(s);
}

static SDL_GPUGraphicsPipeline *HR_CreateGraphicsPipeline(SDL_GPURenderer *driverData, const SDL_GPUGraphicsPipelineCreateInfo *info)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRGfxPipeline *p = (HRGfxPipeline *)SDL_calloc(1, sizeof(HRGfxPipeline));
    REQUIRE(p != NULL);
    p->vs_version = info->vertex_shader ? ((HRShader *)info->vertex_shader)->version_tag : 0u;
    p->fs_version = info->fragment_shader ? ((HRShader *)info->fragment_shader)->version_tag : 0u;
    d->gfx_created++;
    return (SDL_GPUGraphicsPipeline *)p;
}

static void HR_ReleaseGraphicsPipeline(SDL_GPURenderer *driverData, SDL_GPUGraphicsPipeline *pipeline)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRGfxPipeline *p = (HRGfxPipeline *)pipeline;
    REQUIRE(!p->released);
    p->released = true;
    d->gfx_released++;
    SDL_free(p);
}

static SDL_GPUComputePipeline *HR_CreateComputePipeline(SDL_GPURenderer *driverData, const SDL_GPUComputePipelineCreateInfo *info)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRComputePipeline *p = (HRComputePipeline *)SDL_calloc(1, sizeof(HRComputePipeline));
    REQUIRE(p != NULL);
    if (info->code && info->code_size >= sizeof(Uint32)) {
        SDL_memcpy(&p->version_tag, info->code, sizeof(Uint32));
    }
    d->compute_created++;
    return (SDL_GPUComputePipeline *)p;
}

static void HR_ReleaseComputePipeline(SDL_GPURenderer *driverData, SDL_GPUComputePipeline *pipeline)
{
    HRMockDriver *d = (HRMockDriver *)driverData;
    HRComputePipeline *p = (HRComputePipeline *)pipeline;
    REQUIRE(!p->released);
    p->released = true;
    d->compute_released++;
    SDL_free(p);
}

static SDL_GPUCommandBuffer *HR_AcquireCommandBuffer(SDL_GPURenderer *driverData)
{
    (void)driverData;
    return (SDL_GPUCommandBuffer *)SDL_calloc(1, sizeof(HRCommandBuffer));
}

static void HR_BeginRenderPass(SDL_GPUCommandBuffer *cb, const SDL_GPURenderPassInfo *info) { (void)cb; (void)info; }
static void HR_EndRenderPass(SDL_GPUCommandBuffer *cb) { (void)cb; }
static void HR_BeginComputePass(SDL_GPUCommandBuffer *cb, const SDL_GPUComputePassInfo *info) { (void)cb; (void)info; }
static void HR_EndComputePass(SDL_GPUCommandBuffer *cb) { (void)cb; }

static void HR_BindGraphicsPipeline(SDL_GPUCommandBuffer *cb, SDL_GPUGraphicsPipeline *pipeline)
{
    CommandBufferCommonHeader *hdr = (CommandBufferCommonHeader *)cb;
    HRMockDriver *d = (HRMockDriver *)hdr->device->driverData;
    HRGfxPipeline *p = (HRGfxPipeline *)pipeline;
    /* Assert bound pipeline has NEVER been prematurely freed! */
    REQUIRE(p != NULL && !p->released);
    d->last_bound_gfx = p;
}

static void HR_BindComputePipeline(SDL_GPUCommandBuffer *cb, SDL_GPUComputePipeline *pipeline)
{
    CommandBufferCommonHeader *hdr = (CommandBufferCommonHeader *)cb;
    HRMockDriver *d = (HRMockDriver *)hdr->device->driverData;
    HRComputePipeline *p = (HRComputePipeline *)pipeline;
    REQUIRE(p != NULL && !p->released);
    d->last_bound_compute = p;
}

static bool HR_Submit(SDL_GPUCommandBuffer *cb)
{
    SDL_free(cb);
    return true;
}

static bool HR_Wait(SDL_GPURenderer *driverData)
{
    (void)driverData;
    return true;
}

static bool HR_SupportsTextureFormat(SDL_GPURenderer *d, SDL_GPUTextureFormat f, SDL_GPUTextureType t, SDL_GPUTextureUsageFlags u)
{
    (void)d; (void)f; (void)t; (void)u;
    return true;
}

static bool HR_SupportsSampleCount(SDL_GPURenderer *d, SDL_GPUTextureFormat f, SDL_GPUSampleCount s)
{
    (void)d; (void)f; (void)s;
    return true;
}

static SDL_GPUDevice *CreateHRMockDevice(void)
{
    SDL_GPUDevice *dev = (SDL_GPUDevice *)SDL_calloc(1, sizeof(SDL_GPUDevice));
    HRMockDriver *drv = (HRMockDriver *)SDL_calloc(1, sizeof(HRMockDriver));
    REQUIRE(dev != NULL && drv != NULL);
    dev->driverData = (SDL_GPURenderer *)drv;
    dev->backend = "mock_hotreload";
    dev->shader_formats = SDL_GPU_SHADERFORMAT_SPIRV;
    dev->debug_mode = true;
    dev->DestroyDevice = HR_DestroyDevice;
    dev->CreateShader = HR_CreateShader;
    dev->ReleaseShader = HR_ReleaseShader;
    dev->CreateGraphicsPipeline = HR_CreateGraphicsPipeline;
    dev->ReleaseGraphicsPipeline = HR_ReleaseGraphicsPipeline;
    dev->CreateComputePipeline = HR_CreateComputePipeline;
    dev->ReleaseComputePipeline = HR_ReleaseComputePipeline;
    dev->AcquireCommandBuffer = HR_AcquireCommandBuffer;
    dev->BeginRenderPass = HR_BeginRenderPass;
    dev->EndRenderPass = HR_EndRenderPass;
    dev->BeginComputePass = HR_BeginComputePass;
    dev->EndComputePass = HR_EndComputePass;
    dev->BindGraphicsPipeline = HR_BindGraphicsPipeline;
    dev->BindComputePipeline = HR_BindComputePipeline;
    dev->Submit = HR_Submit;
    dev->Wait = HR_Wait;
    dev->SupportsTextureFormat = HR_SupportsTextureFormat;
    dev->SupportsSampleCount = HR_SupportsSampleCount;
    return dev;
}

/* Mock shader compiler: reads source file (+ simple #include), rejects "SYNTAX_ERROR", extracts "VERSION <N>" into 4-byte bytecode */
static bool SDLCALL TestShaderCompiler(
    void *userdata,
    const SDL_GPUShaderHotReloadRequest *req,
    Uint8 **out_bytecode,
    size_t *out_size,
    char *err_buf,
    size_t err_buf_size)
{
    (void)userdata;
    size_t sz = 0;
    char *src = (char *)SDL_LoadFile(req->source_path, &sz);
    if (!src || sz == 0) {
        SDL_free(src);
        SDL_snprintf(err_buf, err_buf_size, "Cannot open or empty %s", req->source_path);
        return false;
    }

    if (SDL_strstr(src, "SYNTAX_ERROR") != NULL) {
        SDL_snprintf(err_buf, err_buf_size, "%s(1): syntax error: unexpected token", req->source_path);
        SDL_free(src);
        return false;
    }

    Uint32 ver = 1u;
    const char *vpos = SDL_strstr(src, "VERSION ");
    if (vpos) {
        ver = (Uint32)SDL_strtoul(vpos + 8, NULL, 10);
    }

    /* If source includes a local header, add header's VERSION too */
    const char *inc = SDL_strstr(src, "#include \"");
    if (inc) {
        inc += 10;
        const char *endq = SDL_strchr(inc, '"');
        if (endq && endq > inc) {
            char dir[512];
            SDL_strlcpy(dir, req->source_path, sizeof(dir));
            char *s1 = SDL_strrchr(dir, '/');
            char *s2 = SDL_strrchr(dir, '\\');
            char *sep = (s1 > s2) ? s1 : s2;
            if (sep) {
                *sep = '\0';
            }
            char hname[128];
            const size_t hlen = (size_t)(endq - inc);
            if (hlen < sizeof(hname)) {
                SDL_memcpy(hname, inc, hlen);
                hname[hlen] = '\0';
                char hpath[512];
                SDL_snprintf(hpath, sizeof(hpath), "%s/%s", dir, hname);
                size_t hsz = 0;
                char *htxt = (char *)SDL_LoadFile(hpath, &hsz);
                if (htxt) {
                    const char *hv = SDL_strstr(htxt, "HEADER_VERSION ");
                    if (hv) {
                        ver += (Uint32)SDL_strtoul(hv + 15, NULL, 10) * 100u;
                    }
                    SDL_free(htxt);
                }
            }
        }
    }

    SDL_free(src);

    Uint8 *bc = (Uint8 *)SDL_malloc(sizeof(Uint32));
    if (!bc) {
        return false;
    }
    SDL_memcpy(bc, &ver, sizeof(Uint32));
    *out_bytecode = bc;
    *out_size = sizeof(Uint32);
    return true;
}

static void WriteTextFile(const char *path, const char *text)
{
    /* Write to a sibling temp file and atomically rename so the background
     * hot-reload watcher never observes a 0-byte truncated file mid-write.
     * Retry briefly on Windows where concurrent reader handles can cause
     * transient sharing violations on MoveFileExW. */
    char tmp_path[528];
    SDL_snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
    SDL_IOStream *io = SDL_IOFromFile(tmp_path, "wb");
    REQUIRE(io != NULL);
    const size_t len = SDL_strlen(text);
    REQUIRE(SDL_WriteIO(io, text, len) == len);
    REQUIRE(SDL_CloseIO(io));
    bool renamed = false;
    for (int attempt = 0; attempt < 50; ++attempt) {
        if (SDL_RenamePath(tmp_path, path)) {
            renamed = true;
            break;
        }
        SDL_Delay(2);
    }
    REQUIRE(renamed);
}

typedef struct EventLog
{
    SDL_AtomicInt successes;
    SDL_AtomicInt failures;
    Uint64 last_gen;
} EventLog;

static void SDLCALL OnHotReloadEvent(void *userdata, const SDL_GPUShaderHotReloadEvent *ev)
{
    EventLog *log = (EventLog *)userdata;
    log->last_gen = ev->reload_generation;
    if (ev->status == SDL_GPU_HOTRELOAD_STATUS_SUCCESS) {
        SDL_AddAtomicInt(&log->successes, 1);
    } else {
        SDL_AddAtomicInt(&log->failures, 1);
    }
}

static bool WaitForGeneration(SDL_GPUDevice *dev, EventLog *log, Uint64 target_gen)
{
    for (int i = 0; i < 100; ++i) {
        SDL_TriggerGPUShaderHotReloadCheck(dev);
        SDL_PollGPUShaderHotReload(dev);
        if (log->last_gen >= target_gen) {
            return true;
        }
        SDL_Delay(15);
    }
    return false;
}

/* ========================================================================= */
/* Test Cases                                                                */
/* ========================================================================= */

static void test_syntax_error_rollback_fix_and_atomic_swap(void)
{
    REQUIRE(SDL_Init(SDL_INIT_EVENTS));
    const bool xray_available = SDL_XRayEnable(SDL_XRAY_FLAG_OVERLAY);

    char *tmp_dir = SDL_CreateTempDirectory();
    REQUIRE(tmp_dir != NULL);
    char fs_path[512];
    SDL_snprintf(fs_path, sizeof(fs_path), "%s/frag.hlsl", tmp_dir);
    WriteTextFile(fs_path, "// VERSION 1\nfloat4 main() { return 1; }\n");

    SDL_GPUDevice *dev = CreateHRMockDevice();
    HRMockDriver *drv = (HRMockDriver *)dev->driverData;

    /* Inactive by default */
    CHECK(!SDL_IsGPUShaderHotReloadEnabled(dev));
    REQUIRE(SDL_SetGPUShaderHotReloadEnabled(dev, true));
    CHECK(SDL_IsGPUShaderHotReloadEnabled(dev));

    EventLog evlog;
    SDL_zero(evlog);
    REQUIRE(SDL_SetGPUShaderHotReloadCompiler(dev, TestShaderCompiler, NULL));
    REQUIRE(SDL_SetGPUShaderHotReloadEventCallback(dev, OnHotReloadEvent, &evlog));

    const Uint32 v1 = 1u;
    SDL_GPUShaderCreateInfo2 vs_ci;
    SDL_zero(vs_ci);
    vs_ci.code = (const Uint8 *)&v1;
    vs_ci.code_size = sizeof(v1);
    vs_ci.entrypoint = "vs_main";
    vs_ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
    vs_ci.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    SDL_GPUShader *vs = SDL_CreateGPUShader2(dev, &vs_ci);

    SDL_PropertiesID fs_props = SDL_CreateProperties();
    SDL_SetStringProperty(fs_props, SDL_PROP_GPU_SHADER_CREATE_SOURCE_PATH_STRING, fs_path);
    SDL_GPUShaderCreateInfo2 fs_ci = vs_ci;
    fs_ci.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fs_ci.entrypoint = "fs_main";
    fs_ci.props = fs_props;
    SDL_GPUShader *fs = SDL_CreateGPUShader2(dev, &fs_ci);
    SDL_DestroyProperties(fs_props);

    SDL_GPUColorTargetDescription ctd;
    SDL_zero(ctd);
    ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo gpci;
    SDL_zero(gpci);
    gpci.vertex_shader = vs;
    gpci.fragment_shader = fs;
    gpci.target_info.num_color_targets = 1;
    gpci.target_info.color_target_descriptions = &ctd;
    SDL_GPUGraphicsPipeline *pipe = SDL_CreateGPUGraphicsPipeline(dev, &gpci);
    REQUIRE(pipe != NULL);

    /* Release shaders immediately like real SDL_GPU apps do! Hot-reload must keep them alive for rebuilds */
    SDL_ReleaseGPUShader(dev, vs);
    SDL_ReleaseGPUShader(dev, fs);

    /* Bind initial pipeline (v1) */
    HRTexture rt;
    SDL_zero(rt);
    rt.common.info.type = SDL_GPU_TEXTURETYPE_2D;
    rt.common.info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    rt.common.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    rt.common.info.width = 64;
    rt.common.info.height = 64;
    rt.common.info.layer_count_or_depth = 1;
    rt.common.info.num_levels = 1;
    SDL_GPUColorTargetInfo cti;
    SDL_zero(cti);
    cti.texture = (SDL_GPUTexture *)&rt;

    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &cti, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    CHECK_INT(drv->last_bound_gfx->fs_version, 1);
    SDL_EndGPURenderPass(rp);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    /* Step 1: Introduce syntax error -> MUST roll back, keep v1 live, and set X-Ray error banner */
    WriteTextFile(fs_path, "SYNTAX_ERROR broken shader!\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 1));
    CHECK_INT(SDL_GetAtomicInt(&evlog.failures), 1);

    if (xray_available) {
        SDL_XRayFrameStats xst;
        CHECK(SDL_XRayGetStats(&xst));
        CHECK(SDL_strstr(xst.banner_message, "SHADER ERR:") != NULL);
    }

    /* Pipeline MUST still render with last-known-good v1! */
    cb = SDL_AcquireGPUCommandBuffer(dev);
    rp = SDL_BeginGPURenderPass(cb, &cti, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    CHECK_INT(drv->last_bound_gfx->fs_version, 1);
    SDL_EndGPURenderPass(rp);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    /* Step 2: Fix shader with VERSION 42 -> MUST hot-swap transparently & clear X-Ray banner */
    WriteTextFile(fs_path, "// VERSION 42\nfloat4 main() { return 42; }\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 2));
    CHECK_INT(SDL_GetAtomicInt(&evlog.successes), 1);

    if (xray_available) {
        SDL_XRayFrameStats xst;
        CHECK(SDL_XRayGetStats(&xst));
        CHECK_INT(xst.banner_message[0], '\0');
    }

    /* Binding the SAME original `pipe` pointer now transparently binds v42! */
    cb = SDL_AcquireGPUCommandBuffer(dev);
    rp = SDL_BeginGPURenderPass(cb, &cti, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    CHECK_INT(drv->last_bound_gfx->fs_version, 42);
    SDL_EndGPURenderPass(rp);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    SDL_ReleaseGPUGraphicsPipeline(dev, pipe);
    SDL_DestroyGPUDevice(dev);
    if (xray_available) {
        SDL_XRayDisable();
    }

    SDL_RemovePath(fs_path);
    SDL_RemovePath(tmp_dir);
    SDL_free(tmp_dir);
    SDL_Quit();
}

static void test_include_dependency_edit_triggers_reload(void)
{
    REQUIRE(SDL_Init(SDL_INIT_EVENTS));

    char *tmp_dir = SDL_CreateTempDirectory();
    REQUIRE(tmp_dir != NULL);
    char inc_path[512], main_path[512];
    SDL_snprintf(inc_path, sizeof(inc_path), "%s/lighting.hlsli", tmp_dir);
    SDL_snprintf(main_path, sizeof(main_path), "%s/pbr.hlsl", tmp_dir);
    WriteTextFile(inc_path, "// HEADER_VERSION 1\n");
    WriteTextFile(main_path, "#include \"lighting.hlsli\"\n// VERSION 5\n");

    SDL_GPUDevice *dev = CreateHRMockDevice();
    HRMockDriver *drv = (HRMockDriver *)dev->driverData;
    REQUIRE(SDL_SetGPUShaderHotReloadEnabled(dev, true));
    EventLog evlog;
    SDL_zero(evlog);
    REQUIRE(SDL_SetGPUShaderHotReloadCompiler(dev, TestShaderCompiler, NULL));
    REQUIRE(SDL_SetGPUShaderHotReloadEventCallback(dev, OnHotReloadEvent, &evlog));

    const Uint32 v1 = 105u;
    SDL_GPUShaderCreateInfo2 vs_ci;
    SDL_zero(vs_ci);
    vs_ci.code = (const Uint8 *)&v1;
    vs_ci.code_size = sizeof(v1);
    vs_ci.entrypoint = "main";
    vs_ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
    vs_ci.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    SDL_GPUShader *vs = SDL_CreateGPUShader2(dev, &vs_ci);

    SDL_PropertiesID fs_props = SDL_CreateProperties();
    SDL_SetStringProperty(fs_props, SDL_PROP_GPU_SHADER_CREATE_SOURCE_PATH_STRING, main_path);
    SDL_GPUShaderCreateInfo2 fs_ci = vs_ci;
    fs_ci.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fs_ci.props = fs_props;
    SDL_GPUShader *fs = SDL_CreateGPUShader2(dev, &fs_ci);
    SDL_DestroyProperties(fs_props);

    SDL_GPUGraphicsPipelineCreateInfo gpci;
    SDL_zero(gpci);
    gpci.vertex_shader = vs;
    gpci.fragment_shader = fs;
    SDL_GPUGraphicsPipeline *pipe = SDL_CreateGPUGraphicsPipeline(dev, &gpci);
    REQUIRE(pipe != NULL);

    /* Confirm both primary shader AND #include header are watched (2 files!) */
    SDL_GPUHotReloadStats hst;
    CHECK(SDL_GetGPUShaderHotReloadStats(dev, &hst));
    CHECK_INT(hst.watched_files, 2);

    /* Edit ONLY the #include header (lighting.hlsli) -> MUST recompile pbr.hlsl & swap pipeline to 705! */
    WriteTextFile(inc_path, "// HEADER_VERSION 7\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 1));
    CHECK_INT(SDL_GetAtomicInt(&evlog.successes), 1);

    HRTexture rt;
    SDL_zero(rt);
    rt.common.info.type = SDL_GPU_TEXTURETYPE_2D;
    rt.common.info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    rt.common.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    rt.common.info.width = 64;
    rt.common.info.height = 64;
    rt.common.info.layer_count_or_depth = 1;
    rt.common.info.num_levels = 1;
    SDL_GPUColorTargetInfo cti;
    SDL_zero(cti);
    cti.texture = (SDL_GPUTexture *)&rt;
    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPURenderPass *rp = SDL_BeginGPURenderPass(cb, &cti, 1, NULL);
    SDL_BindGPUGraphicsPipeline(rp, pipe);
    CHECK_INT(drv->last_bound_gfx->fs_version, 705);
    SDL_EndGPURenderPass(rp);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    SDL_ReleaseGPUGraphicsPipeline(dev, pipe);
    SDL_ReleaseGPUShader(dev, fs);
    SDL_ReleaseGPUShader(dev, vs);
    SDL_DestroyGPUDevice(dev);

    SDL_RemovePath(main_path);
    SDL_RemovePath(inc_path);
    SDL_RemovePath(tmp_dir);
    SDL_free(tmp_dir);
    SDL_Quit();
}

static void test_deferred_retirement_prevents_uaf_during_active_rendering(void)
{
    REQUIRE(SDL_Init(SDL_INIT_EVENTS));

    char *tmp_dir = SDL_CreateTempDirectory();
    REQUIRE(tmp_dir != NULL);
    char fs_path[512];
    SDL_snprintf(fs_path, sizeof(fs_path), "%s/retire.hlsl", tmp_dir);
    WriteTextFile(fs_path, "// VERSION 1\n");

    SDL_GPUDevice *dev = CreateHRMockDevice();
    HRMockDriver *drv = (HRMockDriver *)dev->driverData;
    REQUIRE(SDL_SetGPUShaderHotReloadEnabled(dev, true));
    EventLog evlog;
    SDL_zero(evlog);
    REQUIRE(SDL_SetGPUShaderHotReloadCompiler(dev, TestShaderCompiler, NULL));
    REQUIRE(SDL_SetGPUShaderHotReloadEventCallback(dev, OnHotReloadEvent, &evlog));

    const Uint32 v1 = 1u;
    SDL_GPUShaderCreateInfo2 vs_ci;
    SDL_zero(vs_ci);
    vs_ci.code = (const Uint8 *)&v1;
    vs_ci.code_size = sizeof(v1);
    vs_ci.entrypoint = "main";
    vs_ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
    vs_ci.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    SDL_GPUShader *vs = SDL_CreateGPUShader2(dev, &vs_ci);

    SDL_PropertiesID fs_props = SDL_CreateProperties();
    SDL_SetStringProperty(fs_props, SDL_PROP_GPU_SHADER_CREATE_SOURCE_PATH_STRING, fs_path);
    SDL_GPUShaderCreateInfo2 fs_ci = vs_ci;
    fs_ci.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fs_ci.props = fs_props;
    SDL_GPUShader *fs = SDL_CreateGPUShader2(dev, &fs_ci);
    SDL_DestroyProperties(fs_props);

    SDL_GPUGraphicsPipelineCreateInfo gpci;
    SDL_zero(gpci);
    gpci.vertex_shader = vs;
    gpci.fragment_shader = fs;
    SDL_GPUGraphicsPipeline *pipe = SDL_CreateGPUGraphicsPipeline(dev, &gpci);
    REQUIRE(pipe != NULL);

    /* Hot-swap to VERSION 2 */
    WriteTextFile(fs_path, "// VERSION 2\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 1));

    /* Old pipeline MUST still be deferred (NOT released yet!) immediately after swap */
    CHECK_INT(drv->gfx_created, 2);
    CHECK_INT(drv->gfx_released, 0);

    SDL_GPUHotReloadStats hst;
    CHECK(SDL_GetGPUShaderHotReloadStats(dev, &hst));
    CHECK(hst.pending_retired_pipelines >= 1);

    /* Submit 4 frames -> deferred retirement age reached, old pipeline cleanly released! */
    for (int f = 0; f < 4; ++f) {
        SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
        CHECK(SDL_SubmitGPUCommandBuffer(cb));
    }
    CHECK_INT(drv->gfx_released, 1);

    SDL_ReleaseGPUGraphicsPipeline(dev, pipe);
    SDL_ReleaseGPUShader(dev, fs);
    SDL_ReleaseGPUShader(dev, vs);
    CHECK(SDL_WaitForGPUIdle(dev));
    CHECK_INT(drv->gfx_released, 2);
    CHECK_INT(drv->shaders_released, drv->shaders_created);

    SDL_DestroyGPUDevice(dev);
    SDL_RemovePath(fs_path);
    SDL_RemovePath(tmp_dir);
    SDL_free(tmp_dir);
    SDL_Quit();
}

static void test_compute_pipeline_hotreload_and_clean_teardown(void)
{
    REQUIRE(SDL_Init(SDL_INIT_EVENTS));

    char *tmp_dir = SDL_CreateTempDirectory();
    REQUIRE(tmp_dir != NULL);
    char cs_path[512];
    SDL_snprintf(cs_path, sizeof(cs_path), "%s/cull.comp.hlsl", tmp_dir);
    WriteTextFile(cs_path, "// VERSION 10\n");

    SDL_GPUDevice *dev = CreateHRMockDevice();
    HRMockDriver *drv = (HRMockDriver *)dev->driverData;
    REQUIRE(SDL_SetGPUShaderHotReloadEnabled(dev, true));
    EventLog evlog;
    SDL_zero(evlog);
    REQUIRE(SDL_SetGPUShaderHotReloadCompiler(dev, TestShaderCompiler, NULL));
    REQUIRE(SDL_SetGPUShaderHotReloadEventCallback(dev, OnHotReloadEvent, &evlog));

    const Uint32 v10 = 10u;
    SDL_PropertiesID cprops = SDL_CreateProperties();
    SDL_SetStringProperty(cprops, SDL_PROP_GPU_SHADER_CREATE_SOURCE_PATH_STRING, cs_path);
    SDL_GPUComputePipelineCreateInfo cci;
    SDL_zero(cci);
    cci.code = (const Uint8 *)&v10;
    cci.code_size = sizeof(v10);
    cci.entrypoint = "cs_main";
    cci.format = SDL_GPU_SHADERFORMAT_SPIRV;
    cci.threadcount_x = 64;
    cci.threadcount_y = 1;
    cci.threadcount_z = 1;
    cci.props = cprops;
    SDL_GPUComputePipeline *cp = SDL_CreateGPUComputePipeline(dev, &cci);
    SDL_DestroyProperties(cprops);
    REQUIRE(cp != NULL);

    /* Edit compute shader -> VERSION 99 */
    WriteTextFile(cs_path, "// VERSION 99\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 1));
    CHECK_INT(SDL_GetAtomicInt(&evlog.successes), 1);

    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPUComputePass *pass = SDL_BeginGPUComputePass(cb, NULL, 0, NULL, 0);
    SDL_BindGPUComputePipeline(pass, cp);
    CHECK_INT(drv->last_bound_compute->version_tag, 99);
    SDL_EndGPUComputePass(pass);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    SDL_ReleaseGPUComputePipeline(dev, cp);
    CHECK(SDL_WaitForGPUIdle(dev));
    CHECK_INT(drv->compute_created, 2);
    CHECK_INT(drv->compute_released, 2);

    SDL_DestroyGPUDevice(dev);
    SDL_RemovePath(cs_path);
    SDL_RemovePath(tmp_dir);
    SDL_free(tmp_dir);
    SDL_Quit();
}

static void test_pipeline_created_after_shader_hotreload_uses_active_handle(void)
{
    REQUIRE(SDL_Init(SDL_INIT_EVENTS));

    char *tmp_dir = SDL_CreateTempDirectory();
    REQUIRE(tmp_dir != NULL);
    char fs_path[512];
    SDL_snprintf(fs_path, sizeof(fs_path), "%s/post_reload_frag.hlsl", tmp_dir);
    WriteTextFile(fs_path, "// VERSION 1\n");

    SDL_GPUDevice *dev = CreateHRMockDevice();
    HRMockDriver *drv = (HRMockDriver *)dev->driverData;
    REQUIRE(SDL_SetGPUShaderHotReloadEnabled(dev, true));
    EventLog evlog;
    SDL_zero(evlog);
    REQUIRE(SDL_SetGPUShaderHotReloadCompiler(dev, TestShaderCompiler, NULL));
    REQUIRE(SDL_SetGPUShaderHotReloadEventCallback(dev, OnHotReloadEvent, &evlog));

    const Uint32 v1 = 1u;
    SDL_GPUShaderCreateInfo2 vs_ci;
    SDL_zero(vs_ci);
    vs_ci.code = (const Uint8 *)&v1;
    vs_ci.code_size = sizeof(v1);
    vs_ci.entrypoint = "vs_main";
    vs_ci.format = SDL_GPU_SHADERFORMAT_SPIRV;
    vs_ci.stage = SDL_GPU_SHADERSTAGE_VERTEX;
    SDL_GPUShader *vs = SDL_CreateGPUShader2(dev, &vs_ci);
    REQUIRE(vs != NULL);

    SDL_PropertiesID fs_props = SDL_CreateProperties();
    SDL_SetStringProperty(fs_props, SDL_PROP_GPU_SHADER_CREATE_SOURCE_PATH_STRING, fs_path);
    SDL_GPUShaderCreateInfo2 fs_ci = vs_ci;
    fs_ci.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
    fs_ci.entrypoint = "fs_main";
    fs_ci.props = fs_props;
    SDL_GPUShader *fs = SDL_CreateGPUShader2(dev, &fs_ci);
    SDL_DestroyProperties(fs_props);
    REQUIRE(fs != NULL);

    /* Hot-reload fs BEFORE creating a graphics pipeline with the caller's original fs handle */
    WriteTextFile(fs_path, "// VERSION 42\n");
    REQUIRE(WaitForGeneration(dev, &evlog, 1));
    CHECK_INT(SDL_GetAtomicInt(&evlog.successes), 1);

    /* Original fs handle must still be alive (not freed prematurely) and resolve to VERSION 42 */
    SDL_GPUColorTargetDescription ctd;
    SDL_zero(ctd);
    ctd.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    SDL_GPUGraphicsPipelineCreateInfo gpci;
    SDL_zero(gpci);
    gpci.vertex_shader = vs;
    gpci.fragment_shader = fs;
    gpci.target_info.num_color_targets = 1;
    gpci.target_info.color_target_descriptions = &ctd;
    SDL_GPUGraphicsPipeline *pipe = SDL_CreateGPUGraphicsPipeline(dev, &gpci);
    REQUIRE(pipe != NULL);

    HRTexture rt;
    SDL_zero(rt);
    rt.common.info.type = SDL_GPU_TEXTURETYPE_2D;
    rt.common.info.format = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
    rt.common.info.usage = SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    rt.common.info.width = 64;
    rt.common.info.height = 64;
    rt.common.info.layer_count_or_depth = 1;
    rt.common.info.num_levels = 1;
    SDL_GPUColorTargetInfo cti;
    SDL_zero(cti);
    cti.texture = (SDL_GPUTexture *)&rt;

    SDL_GPUCommandBuffer *cb = SDL_AcquireGPUCommandBuffer(dev);
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(cb, &cti, 1, NULL);
    SDL_BindGPUGraphicsPipeline(pass, pipe);
    CHECK_INT(drv->last_bound_gfx->fs_version, 42);
    SDL_EndGPURenderPass(pass);
    CHECK(SDL_SubmitGPUCommandBuffer(cb));

    /* Clean release of pipeline and both caller shader handles must free every backend object without double-free */
    SDL_ReleaseGPUGraphicsPipeline(dev, pipe);
    SDL_ReleaseGPUShader(dev, fs);
    SDL_ReleaseGPUShader(dev, vs);
    CHECK(SDL_WaitForGPUIdle(dev));
    CHECK_INT(drv->gfx_released, drv->gfx_created);
    CHECK_INT(drv->shaders_released, drv->shaders_created);

    SDL_DestroyGPUDevice(dev);
    SDL_RemovePath(fs_path);
    SDL_RemovePath(tmp_dir);
    SDL_free(tmp_dir);
    SDL_Quit();
}

static const RegressionCase cases[] = {
    { "syntax_error_rollback_fix_and_atomic_swap", test_syntax_error_rollback_fix_and_atomic_swap },
    { "include_dependency_edit_triggers_reload", test_include_dependency_edit_triggers_reload },
    { "deferred_retirement_prevents_uaf_during_active_rendering", test_deferred_retirement_prevents_uaf_during_active_rendering },
    { "compute_pipeline_hotreload_and_clean_teardown", test_compute_pipeline_hotreload_and_clean_teardown },
    { "pipeline_created_after_shader_hotreload_uses_active_handle", test_pipeline_created_after_shader_hotreload_uses_active_handle },
    { NULL, NULL }
};

int main(int argc, char *argv[])
{
    return RunRegressionCases(argc, argv, cases);
}
