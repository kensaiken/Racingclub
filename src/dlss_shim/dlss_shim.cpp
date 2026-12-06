// dlss_shim.dll: NVIDIA DLSS (NGX, Vulkan) behind a plain C interface. Built with MSVC (build_dlss_shim.bat) because
// NVIDIA ships the NGX loader only as an MSVC static library (nvsdk_ngx_s.lib); the game (llvm-mingw) loads this DLL at
// run time with LoadLibrary, so a PC without it (or without an RTX card) simply has no DLSS option.
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>
#include "nvsdk_ngx_vk.h"
#include "nvsdk_ngx_helpers.h"
#include "nvsdk_ngx_helpers_vk.h"

#include <cstdio>

#define API extern "C" __declspec(dllexport)

static NVSDK_NGX_Parameter* g_caps = nullptr;
static NVSDK_NGX_Handle* g_feature = nullptr;
static VkDevice g_dev = VK_NULL_HANDLE;
static bool g_ok = false;
static unsigned g_featW = 0, g_featH = 0, g_featOW = 0, g_featOH = 0;
static int g_featMode = -1;

static NVSDK_NGX_PerfQuality_Value quality_of(int mode) {   // 0 DLAA, 1 quality, 2 balanced, 3 performance, 4 ultra performance
    switch (mode) {
        case 0: return NVSDK_NGX_PerfQuality_Value_DLAA;
        case 1: return NVSDK_NGX_PerfQuality_Value_MaxQuality;
        case 2: return NVSDK_NGX_PerfQuality_Value_Balanced;
        case 3: return NVSDK_NGX_PerfQuality_Value_MaxPerf;
        default: return NVSDK_NGX_PerfQuality_Value_UltraPerformance;
    }
}

// extensions NGX needs on the instance / device (call before creating them)
API int dlss_required_extensions(unsigned* nInst, const char*** inst, unsigned* nDev, const char*** dev) {
    return NVSDK_NGX_SUCCEED(NVSDK_NGX_VULKAN_RequiredExtensions(nInst, inst, nDev, dev)) ? 1 : 0;
}

// 1 = DLSS super resolution usable on this device
API int dlss_init(VkInstance inst, VkPhysicalDevice pd, VkDevice dev, PFN_vkGetInstanceProcAddr gipa, PFN_vkGetDeviceProcAddr gdpa,
                  const wchar_t* dataPath, const wchar_t* dllDir) {
    const wchar_t* paths[1] = {dllDir};
    NVSDK_NGX_FeatureCommonInfo info{};
    info.PathListInfo.Path = paths; info.PathListInfo.Length = dllDir ? 1 : 0;
    info.LoggingInfo.MinimumLoggingLevel = NVSDK_NGX_LOGGING_LEVEL_OFF;
    NVSDK_NGX_Result r = NVSDK_NGX_VULKAN_Init_with_ProjectID("8c1d7a52-3b9e-4f61-a0c4-6d2e9b7f1a35", NVSDK_NGX_ENGINE_TYPE_CUSTOM, "1.0",
                                                               dataPath, inst, pd, dev, gipa, gdpa, &info, NVSDK_NGX_Version_API);
    if (NVSDK_NGX_FAILED(r)) { std::fprintf(stderr, "[dlss] NGX init failed 0x%x\n", unsigned(r)); return 0; }
    g_dev = dev;
    r = NVSDK_NGX_VULKAN_GetCapabilityParameters(&g_caps);
    if (NVSDK_NGX_FAILED(r) || !g_caps) { std::fprintf(stderr, "[dlss] capability parameters 0x%x\n", unsigned(r)); return 0; }
    int avail = 0, needUpdate = 0;
    unsigned minMajor = 0, minMinor = 0;
    NVSDK_NGX_Parameter_GetI(g_caps, NVSDK_NGX_Parameter_SuperSampling_Available, &avail);
    NVSDK_NGX_Parameter_GetI(g_caps, NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver, &needUpdate);
    NVSDK_NGX_Parameter_GetUI(g_caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor, &minMajor);
    NVSDK_NGX_Parameter_GetUI(g_caps, NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor, &minMinor);
    if (!avail) {
        int fr = 0; NVSDK_NGX_Parameter_GetI(g_caps, NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult, &fr);
        std::fprintf(stderr, "[dlss] not available (init result 0x%x, needs driver %u.%u: %d)\n", unsigned(fr), minMajor, minMinor, needUpdate);
        return 0;
    }
    g_ok = true;
    return 1;
}

// render size DLSS wants for an output of ow x oh in a mode
API int dlss_render_size(int mode, unsigned ow, unsigned oh, unsigned* rw, unsigned* rh) {
    if (!g_ok) return 0;
    if (mode == 0) { *rw = ow; *rh = oh; return 1; }
    unsigned maxW, maxH, minW, minH; float sharp = 0;
    if (NVSDK_NGX_FAILED(NGX_DLSS_GET_OPTIMAL_SETTINGS(g_caps, ow, oh, quality_of(mode), rw, rh, &maxW, &maxH, &minW, &minH, &sharp)) || !*rw || !*rh) return 0;
    return 1;
}

static void release() {
    if (g_feature) { NVSDK_NGX_VULKAN_ReleaseFeature(g_feature); g_feature = nullptr; }
    g_featW = g_featH = g_featOW = g_featOH = 0; g_featMode = -1;
}

struct DlssImage { VkImage img; VkImageView view; VkFormat fmt; unsigned w, h; };
static NVSDK_NGX_Resource_VK res_of(const DlssImage& i, bool rw, VkImageAspectFlags aspect) {
    VkImageSubresourceRange sr{aspect, 0, 1, 0, 1};
    return NVSDK_NGX_Create_ImageView_Resource_VK(i.view, i.img, sr, i.fmt, i.w, i.h, rw);
}

// records DLSS into cmd: colour (render size) + depth + motion vectors (render size, in UV units: prev = cur + mv)
// -> out (output size, storage image). Images must be in VK_IMAGE_LAYOUT_GENERAL. Returns 0 on failure.
API int dlss_evaluate(VkCommandBuffer cmd, int mode, const DlssImage* color, const DlssImage* depth, const DlssImage* mv, const DlssImage* out,
                      float jitterX, float jitterY, int reset) {
    if (!g_ok) return 0;
    if (!g_feature || g_featW != color->w || g_featH != color->h || g_featOW != out->w || g_featOH != out->h || g_featMode != mode) {
        release();
        NVSDK_NGX_DLSS_Create_Params cp{};
        cp.Feature.InWidth = color->w; cp.Feature.InHeight = color->h;
        cp.Feature.InTargetWidth = out->w; cp.Feature.InTargetHeight = out->h;
        cp.Feature.InPerfQualityValue = quality_of(mode);
        cp.InFeatureCreateFlags = NVSDK_NGX_DLSS_Feature_Flags_MVLowRes;   // MVs at render size, not jittered; LDR colour
        NVSDK_NGX_Result r = NGX_VULKAN_CREATE_DLSS_EXT1(g_dev, cmd, 1, 1, &g_feature, g_caps, &cp);
        if (NVSDK_NGX_FAILED(r)) { std::fprintf(stderr, "[dlss] create %ux%u -> %ux%u failed 0x%x\n", color->w, color->h, out->w, out->h, unsigned(r)); g_feature = nullptr; return 0; }
        g_featW = color->w; g_featH = color->h; g_featOW = out->w; g_featOH = out->h; g_featMode = mode;
        reset = 1;
    }
    NVSDK_NGX_Resource_VK rc = res_of(*color, false, VK_IMAGE_ASPECT_COLOR_BIT), rd = res_of(*depth, false, VK_IMAGE_ASPECT_DEPTH_BIT),
                          rm = res_of(*mv, false, VK_IMAGE_ASPECT_COLOR_BIT), ro = res_of(*out, true, VK_IMAGE_ASPECT_COLOR_BIT);
    NVSDK_NGX_VK_DLSS_Eval_Params ep{};
    ep.Feature.pInColor = &rc; ep.Feature.pInOutput = &ro;
    ep.pInDepth = &rd; ep.pInMotionVectors = &rm;
    ep.InJitterOffsetX = jitterX; ep.InJitterOffsetY = jitterY;
    ep.InRenderSubrectDimensions = {color->w, color->h};
    ep.InReset = reset;
    ep.InMVScaleX = float(color->w); ep.InMVScaleY = float(color->h);
    ep.InPreExposure = 1.0f; ep.InExposureScale = 1.0f;
    NVSDK_NGX_Result r = NGX_VULKAN_EVALUATE_DLSS_EXT(cmd, g_feature, g_caps, &ep);
    if (NVSDK_NGX_FAILED(r)) { static int n = 0; if (n++ < 5) std::fprintf(stderr, "[dlss] evaluate failed 0x%x\n", unsigned(r)); return 0; }
    return 1;
}

API void dlss_shutdown() {
    release();
    if (g_caps) { NVSDK_NGX_VULKAN_DestroyParameters(g_caps); g_caps = nullptr; }
    if (g_dev) { NVSDK_NGX_VULKAN_Shutdown1(g_dev); g_dev = VK_NULL_HANDLE; }
    g_ok = false;
}
