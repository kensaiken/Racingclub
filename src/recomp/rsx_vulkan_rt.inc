// Ray traced ambient occlusion (included by rsx_vulkan.cpp; Vulkan ray queries, needs DLSS on).
// While the DLSS scene is drawn, every opaque draw also writes its vertices in view space (clip x / P00, y / P11, w;
// P00 and P11 from the camera matrix in the transform constants) into rtVerts, and its triangles go to rtIdx on the
// CPU. Before DLSS, one acceleration structure of the whole frame is built and a compute pass shoots a few short rays
// from every pixel's surface: the light the surroundings block darkens the pixel (contact shadows under the cars, in
// corners and arches). DLSS accumulates the few noisy rays of each frame into a smooth result.

PFN_vkGetBufferDeviceAddress pGetBufAddr = nullptr;
PFN_vkCreateAccelerationStructureKHR pCreateAS = nullptr;
PFN_vkGetAccelerationStructureBuildSizesKHR pASSizes = nullptr;
PFN_vkCmdBuildAccelerationStructuresKHR pBuildAS = nullptr;
PFN_vkGetAccelerationStructureDeviceAddressKHR pASAddr = nullptr;
PFN_vkCreateComputePipelines pCreateCompute = nullptr;
PFN_vkCmdDispatch pDispatch = nullptr;
PFN_vkCmdFillBuffer pFill = nullptr;
// RTTIME=1: GPU time of the acceleration structure build, the occlusion pass and DLSS, logged every 240 frames
VkQueryPool rtQp = VK_NULL_HANDLE;
PFN_vkCmdWriteTimestamp pTs = nullptr; PFN_vkCmdResetQueryPool pQReset = nullptr; PFN_vkGetQueryPoolResults pQGet = nullptr;
bool rtTsOn = false; double rtTsMs[3] = {}; int rtTsN = 0; float rtTsPeriod = 1.f;
void rt_ts(int i) { if (rtTsOn) pTs(cmd(), VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, rtQp, uint32_t(histPart) * 4 + uint32_t(i)); }
PFN_vkCreateBuffer pCreateBuffer = nullptr;
PFN_vkGetBufferMemoryRequirements pBufReqs = nullptr;
PFN_vkAllocateMemory pAllocMem = nullptr;
PFN_vkBindBufferMemory pBindBuf = nullptr;
PFN_vkMapMemory pMapMem = nullptr;

bool rtSupported = false;   // the device has acceleration structures + ray queries (enabled at creation)
bool rtOk = false;          // resources made
bool rtFrame = false;       // this frame captures the scene and draws RTAO
float rtP00 = 1.641f, rtP11 = 2.917f;
float rtVp[4] = {1, 1, 0, 0};   // the scene's viewport: Vulkan ndc = game ndc * xy + zw
struct RtBuf { VkBuffer buf = VK_NULL_HANDLE; VkDeviceMemory mem = VK_NULL_HANDLE; uint8_t* ptr = nullptr; VkDeviceAddress addr = 0; VkDeviceSize size = 0; };
constexpr uint32_t kRtMaxVerts = 3u << 20, kRtMaxTris = 2u << 20;
RtBuf rtVerts, rtNrm, rtIdx[3], rtInst[3], rtBlasBuf, rtTlasBuf, rtScratch;
VkAccelerationStructureKHR rtBlas = VK_NULL_HANDLE, rtTlas = VK_NULL_HANDLE;
VkDeviceSize rtTlasScratchOff = 0;
uint32_t rtNumVerts = 0, rtNumIdx = 0;
VkPipeline rtAoPipe = VK_NULL_HANDLE, rtBlurPipe = VK_NULL_HANDLE, rtReflPipe = VK_NULL_HANDLE, rtNrmPipe = VK_NULL_HANDLE;
Image rtCopy;                       // the scene before the reflections: what they show
VkImageView rtCopyView = VK_NULL_HANDLE;
Image rtAoImg;                      // the raw occlusion of each pixel (-1: none), smoothed into the scene by the second pass
VkImageView rtAoView = VK_NULL_HANDLE;
VkPipelineLayout rtAoLayout = VK_NULL_HANDLE;
VkDescriptorSetLayout rtAoSetLayout = VK_NULL_HANDLE;
VkDescriptorSet rtAoSet[3] = {};
uint64_t rtFrameNo = 0;

bool rt_buffer(RtBuf& b, VkDeviceSize size, VkBufferUsageFlags usage, bool host) {
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, size, usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    if (pCreateBuffer(dev, &ci, nullptr, &b.buf) != VK_SUCCESS) return false;
    VkMemoryRequirements r; pBufReqs(dev, b.buf, &r);
    const VkMemoryPropertyFlags want = host ? (VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT) : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    uint32_t type = ~0u;
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i)
        if ((r.memoryTypeBits & (1u << i)) && (memProps.memoryTypes[i].propertyFlags & want) == want) { type = i; break; }
    if (type == ~0u) return false;
    VkMemoryAllocateFlagsInfo fi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO, nullptr, VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT, 0};
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, &fi, r.size, type};
    if (pAllocMem(dev, &ai, nullptr, &b.mem) != VK_SUCCESS) return false;
    pBindBuf(dev, b.buf, b.mem, 0);
    if (host) { void* p = nullptr; pMapMem(dev, b.mem, 0, VK_WHOLE_SIZE, 0, &p); b.ptr = static_cast<uint8_t*>(p); }
    VkBufferDeviceAddressInfo bi{VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO, nullptr, b.buf};
    b.addr = pGetBufAddr(dev, &bi);
    b.size = size;
    return true;
}

// device creation: extensions and features to ask for (filled only when the GPU has them)
template <class HasExt> bool rt_query(VkPhysicalDevice pd, HasExt hasExt) {
    if (std::getenv("NORT")) return false;
    if (!hasExt(VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME) || !hasExt(VK_KHR_RAY_QUERY_EXTENSION_NAME) || !hasExt(VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME)) return false;
    VkPhysicalDeviceRayQueryFeaturesKHR rq{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR};
    VkPhysicalDeviceAccelerationStructureFeaturesKHR as{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR, &rq};
    VkPhysicalDeviceVulkan12Features f12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES, &as};
    VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f12};
    vkGetPhysicalDeviceFeatures2(pd, &f2);
    return rq.rayQuery && as.accelerationStructure && f12.bufferDeviceAddress && f2.features.vertexPipelineStoresAndAtomics;
}

const char* const kRtAoCs = R"(#version 460
#extension GL_EXT_ray_query : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform accelerationStructureEXT tlas;
layout(set = 0, binding = 1, rgba8) uniform image2D sceneImg;
layout(set = 0, binding = 2) uniform sampler2D mvTex;
layout(std430, set = 0, binding = 3) readonly buffer V { vec4 vtx[]; };
layout(std430, set = 0, binding = 4) readonly buffer I { uint ind[]; };
layout(set = 0, binding = 5, r32f) uniform writeonly image2D aoImg;
layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; } pc;   // a: P00 P11 w h | b: viewport | c: radius strength frame rays
uint hash(uint x) { x ^= x >> 16; x *= 0x7feb352du; x ^= x >> 15; x *= 0x846ca68bu; x ^= x >> 16; return x; }
float rnd(inout uint s) { s = hash(s); return float(s >> 8) * (1.0 / 16777216.0); }
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(pc.a.z) || p.y >= int(pc.a.w)) return;
    imageStore(aoImg, p, vec4(-1.0));
    float w = texelFetch(mvTex, p, 0).z;
    if (w <= 0.0) { if (pc.c.y > 1.5) imageStore(sceneImg, p, vec4(1.0, 0.0, 0.0, 1.0)); return; }
    vec2 ndc = ((vec2(p) + 0.5) / pc.a.zw * 2.0 - 1.0 - pc.b.zw) / pc.b.xy;
    vec3 dir = vec3(ndc.x / pc.a.x, ndc.y / pc.a.y, 1.0);
    rayQueryEXT q;
    float tol = 0.03 * w + 0.2;   // only the pixel's own surface counts: search just around its depth (far cheaper than from the camera)
    rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xff, vec3(0.0), max(0.0, w - tol), dir, w + tol);
    rayQueryProceedEXT(q);
    bool dbg = pc.c.y > 1.5;
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT) { if (dbg) imageStore(sceneImg, p, vec4(0.0, 0.0, 1.0, 1.0)); return; }
    float t = rayQueryGetIntersectionTEXT(q, true);
    if (abs(t - w) > tol) { if (dbg) imageStore(sceneImg, p, vec4(1.0, 0.0, 1.0, 1.0)); return; }   // what the pixel shows is not in the captured scene (foliage, glass)
    uint pr = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    vec3 v0 = vtx[ind[3u * pr]].xyz, v1 = vtx[ind[3u * pr + 1u]].xyz, v2 = vtx[ind[3u * pr + 2u]].xyz;
    vec3 n = normalize(cross(v1 - v0, v2 - v0));
    if (dot(n, dir) > 0.0) n = -n;
    vec3 o = dir * t + n * (0.003 * t + 0.01);
    vec3 tg = normalize(abs(n.y) < 0.9 ? cross(n, vec3(0.0, 1.0, 0.0)) : cross(n, vec3(1.0, 0.0, 0.0))), bt = cross(n, tg);
    uint s = uint(p.x) * 1973u + uint(p.y) * 9277u + uint(pc.c.z) * 26699u;
    float occ = 0.0;
    int rays = int(pc.c.w);
    for (int i = 0; i < rays; ++i) {
        float u1 = rnd(s), u2 = rnd(s), r = sqrt(u1), ph = 6.2831853 * u2;
        vec3 d = normalize(tg * (r * cos(ph)) + bt * (r * sin(ph)) + n * sqrt(max(0.0, 1.0 - u1)));
        rayQueryEXT a;
        rayQueryInitializeEXT(a, tlas, gl_RayFlagsOpaqueEXT | gl_RayFlagsTerminateOnFirstHitEXT, 0xff, o, 0.0, d, pc.c.x);
        rayQueryProceedEXT(a);
        if (rayQueryGetIntersectionTypeEXT(a, true) == gl_RayQueryCommittedIntersectionTriangleEXT) {
            float h = rayQueryGetIntersectionTEXT(a, true) / pc.c.x;
            occ += 1.0 - h;   // near geometry darkens most: a contact shadow, not a wide halo
        }
    }
    if (dbg) { imageStore(sceneImg, p, vec4(vec3(1.0 - occ / float(rays)), 1.0)); return; }
    imageStore(aoImg, p, vec4(occ / float(rays)));
}
)";
// reflections: the pixel's surface (found by a ray around its depth) mirrors a ray into the scene; where that ray lands on
// something visible on screen, its real colour replaces the game's environment map, more at grazing angles (Fresnel)
const char* const kRtReflCs = R"(#version 460
#extension GL_EXT_ray_query : require
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform accelerationStructureEXT tlas;
layout(set = 0, binding = 1, rgba8) uniform image2D sceneImg;
layout(set = 0, binding = 2) uniform sampler2D mvTex;
layout(std430, set = 0, binding = 3) readonly buffer V { vec4 vtx[]; };
layout(std430, set = 0, binding = 4) readonly buffer I { uint ind[]; };
layout(set = 0, binding = 6) uniform sampler2D sceneCopy;
layout(std430, set = 0, binding = 7) readonly buffer N { ivec4 nrm[]; };
layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; } pc;   // a: P00 P11 w h | b: viewport | c: -, strength, -, debug
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(pc.a.z) || p.y >= int(pc.a.w)) return;
    vec4 m = texelFetch(mvTex, p, 0);
    if (m.w < 1.5 || m.z <= 0.0) return;
    bool dbg = pc.c.w > 0.5;
    float w = m.z, tol = 0.03 * w + 0.2;
    vec2 ndc = ((vec2(p) + 0.5) / pc.a.zw * 2.0 - 1.0 - pc.b.zw) / pc.b.xy;
    vec3 dir = vec3(ndc.x / pc.a.x, ndc.y / pc.a.y, 1.0);
    rayQueryEXT q;
    rayQueryInitializeEXT(q, tlas, gl_RayFlagsOpaqueEXT, 0xff, vec3(0.0), max(0.0, w - tol), dir, w + tol);
    rayQueryProceedEXT(q);
    if (rayQueryGetIntersectionTypeEXT(q, true) != gl_RayQueryCommittedIntersectionTriangleEXT) { if (dbg) imageStore(sceneImg, p, vec4(0, 0, 1, 1)); return; }
    float t = rayQueryGetIntersectionTEXT(q, true);
    uint pr = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true));
    uint i0 = ind[3u * pr], i1 = ind[3u * pr + 1u], i2 = ind[3u * pr + 2u];
    vec3 nf = normalize(cross(vtx[i1].xyz - vtx[i0].xyz, vtx[i2].xyz - vtx[i0].xyz)), v = normalize(dir);
    vec2 bc = rayQueryGetIntersectionBarycentricsEXT(q, true);
    vec3 ns = vec3(nrm[i0].xyz) * (1.0 - bc.x - bc.y) + vec3(nrm[i1].xyz) * bc.x + vec3(nrm[i2].xyz) * bc.y;
    if (dot(nf, v) > 0.0) nf = -nf;   // facing the camera
    float ls = length(ns);
    vec3 n = ls > 1.0 ? ns / ls : nf;
    if (dot(n, nf) < 0.0) n = -n;     // same side as the face
    if (dot(n, v) > -0.02) n = nf;    // a smoothed normal turned away from the eye: the flat one
    vec3 r = reflect(v, n), o = dir * t + n * (0.003 * t + 0.01);
    rayQueryEXT a;
    rayQueryInitializeEXT(a, tlas, gl_RayFlagsOpaqueEXT, 0xff, o, 0.0, r, 300.0);
    rayQueryProceedEXT(a);
    if (rayQueryGetIntersectionTypeEXT(a, true) != gl_RayQueryCommittedIntersectionTriangleEXT) { if (dbg) imageStore(sceneImg, p, vec4(0, 1, 1, 1)); return; }
    vec3 h = o + r * rayQueryGetIntersectionTEXT(a, true);
    if (h.z < 0.05) { if (dbg) imageStore(sceneImg, p, vec4(1, 0, 1, 1)); return; }
    vec2 g = vec2(h.x * pc.a.x, h.y * pc.a.y) / h.z * pc.b.xy + pc.b.zw, uv = g * 0.5 + 0.5;
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) { if (dbg) imageStore(sceneImg, p, vec4(1, 1, 0, 1)); return; }
    float hz = texelFetch(mvTex, ivec2(uv * pc.a.zw), 0).z;
    if (abs(hz - h.z) > 0.05 * h.z + 0.3) { if (dbg) imageStore(sceneImg, p, vec4(1, 0, 0, 1)); return; }   // hidden behind something on screen
    vec3 rc = textureLod(sceneCopy, uv, 0.0).rgb;
    if (dbg) { imageStore(sceneImg, p, vec4(0, 1, 0, 1)); return; }
    float f = 1.0 - max(dot(-v, n), 0.0), k = (0.12 + 0.6 * f * f * f * f * f) * pc.c.y;
    // fade out where the screen ends, so the switch to the game's own reflection is not a hard line
    vec2 e = min(uv, 1.0 - uv); k *= clamp(min(e.x, e.y) * 12.0, 0.0, 1.0);
    vec4 c = imageLoad(sceneImg, p);
    imageStore(sceneImg, p, vec4(mix(c.rgb, rc, clamp(k, 0.0, 1.0)), c.a));
}
)";
// smooth vertex normals: every triangle adds its face normal to its three corners (fixed point: integer atomics are core)
const char* const kRtNrmCs = R"(#version 460
layout(local_size_x = 64) in;
layout(std430, set = 0, binding = 3) readonly buffer V { vec4 vtx[]; };
layout(std430, set = 0, binding = 4) readonly buffer I { uint ind[]; };
layout(std430, set = 0, binding = 7) buffer N { ivec4 nrm[]; };
layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; } pc;   // c.x: triangles
void main() {
    uint t = gl_GlobalInvocationID.x;
    if (t >= uint(pc.c.x)) return;
    uint i0 = ind[3u * t], i1 = ind[3u * t + 1u], i2 = ind[3u * t + 2u];
    vec3 c = cross(vtx[i1].xyz - vtx[i0].xyz, vtx[i2].xyz - vtx[i0].xyz);
    float l = length(c);
    if (l < 1e-12) return;
    ivec3 n = ivec3(c / l * 4096.0);
    for (int k = 0; k < 3; ++k) {
        uint i = k == 0 ? i0 : k == 1 ? i1 : i2;
        atomicAdd(nrm[i].x, n.x); atomicAdd(nrm[i].y, n.y); atomicAdd(nrm[i].z, n.z);
    }
}
)";
// smooths the few noisy rays over 9x9 pixels of the same surface (depth-aware), then darkens the scene
const char* const kRtBlurCs = R"(#version 460
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 1, rgba8) uniform image2D sceneImg;
layout(set = 0, binding = 2) uniform sampler2D mvTex;
layout(set = 0, binding = 5, r32f) uniform readonly image2D aoImg;
layout(push_constant) uniform P { vec4 a; vec4 b; vec4 c; } pc;
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy), sz = ivec2(pc.a.zw);
    if (p.x >= sz.x || p.y >= sz.y || pc.c.y > 1.5) return;
    if (imageLoad(aoImg, p).x < 0.0) return;
    float w0 = texelFetch(mvTex, p, 0).z, tol = 0.04 * w0 + 0.05, sum = 0.0, wsum = 0.0;
    for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x) {
            ivec2 q = clamp(p + ivec2(x, y) * 2, ivec2(0), sz - 1);
            float a = imageLoad(aoImg, q).x;
            if (a < 0.0) continue;
            float k = exp(-abs(texelFetch(mvTex, q, 0).z - w0) / tol - float(x * x + y * y) * 0.25);
            sum += a * k; wsum += k;
        }
    float f = 1.0 - sum / max(wsum, 1e-4) * pc.c.y;
    vec4 c = imageLoad(sceneImg, p);
    imageStore(sceneImg, p, vec4(c.rgb * f, c.a));
}
)";

bool rt_init() {
    if (!rtSupported) return false;
#define RTF(var, name) var = reinterpret_cast<decltype(var)>(vkGetDeviceProcAddr(dev, name)); if (!var) { RLOG("[rt] missing %s\n", name); return false; }
    RTF(pGetBufAddr, "vkGetBufferDeviceAddress") RTF(pCreateAS, "vkCreateAccelerationStructureKHR") RTF(pASSizes, "vkGetAccelerationStructureBuildSizesKHR")
    RTF(pBuildAS, "vkCmdBuildAccelerationStructuresKHR") RTF(pASAddr, "vkGetAccelerationStructureDeviceAddressKHR") RTF(pCreateCompute, "vkCreateComputePipelines")
    RTF(pDispatch, "vkCmdDispatch") RTF(pCreateBuffer, "vkCreateBuffer") RTF(pBufReqs, "vkGetBufferMemoryRequirements") RTF(pAllocMem, "vkAllocateMemory")
    RTF(pBindBuf, "vkBindBufferMemory") RTF(pMapMem, "vkMapMemory") RTF(pFill, "vkCmdFillBuffer")
    if (std::getenv("RTTIME")) {
        RTF(pTs, "vkCmdWriteTimestamp") RTF(pQReset, "vkCmdResetQueryPool") RTF(pQGet, "vkGetQueryPoolResults")
        auto pCreateQp = reinterpret_cast<PFN_vkCreateQueryPool>(vkGetDeviceProcAddr(dev, "vkCreateQueryPool"));
        VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, nullptr, 0, VK_QUERY_TYPE_TIMESTAMP, 12};
        VkPhysicalDeviceProperties pp; vkGetPhysicalDeviceProperties(phys, &pp); rtTsPeriod = pp.limits.timestampPeriod;
        if (pCreateQp) pCreateQp(dev, &qi, nullptr, &rtQp);
    }
#undef RTF
    const VkBufferUsageFlags asIn = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    if (!rt_buffer(rtVerts, VkDeviceSize(kRtMaxVerts) * 16, asIn, false)) return false;
    if (!rt_buffer(rtNrm, VkDeviceSize(kRtMaxVerts) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, false)) return false;
    for (int i = 0; i < 3; ++i)
        if (!rt_buffer(rtIdx[i], VkDeviceSize(kRtMaxTris) * 12, asIn, true) || !rt_buffer(rtInst[i], sizeof(VkAccelerationStructureInstanceKHR), asIn, true)) return false;
    // sizes for the largest frame
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR, nullptr, VK_FORMAT_R32G32B32_SFLOAT, {rtVerts.addr}, 16, kRtMaxVerts - 1, VK_INDEX_TYPE_UINT32, {rtIdx[0].addr}, {}};
    VkAccelerationStructureBuildGeometryInfoKHR bg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR; bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; bg.geometryCount = 1; bg.pGeometries = &g;
    VkAccelerationStructureBuildSizesInfoKHR bs{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    const uint32_t maxTris = kRtMaxTris;
    pASSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &bg, &maxTris, &bs);
    VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR; tg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tg.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR, nullptr, VK_FALSE, {rtInst[0].addr}};
    VkAccelerationStructureBuildGeometryInfoKHR tb = bg;
    tb.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR; tb.pGeometries = &tg;
    VkAccelerationStructureBuildSizesInfoKHR ts{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR};
    const uint32_t one = 1;
    pASSizes(dev, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &tb, &one, &ts);
    const VkDeviceSize al = 256;
    rtTlasScratchOff = (bs.buildScratchSize + al - 1) & ~(al - 1);
    const VkBufferUsageFlags asSt = VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR;
    if (!rt_buffer(rtBlasBuf, bs.accelerationStructureSize, asSt, false) || !rt_buffer(rtTlasBuf, ts.accelerationStructureSize, asSt, false) ||
        !rt_buffer(rtScratch, rtTlasScratchOff + ts.buildScratchSize + al, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false)) return false;
    VkAccelerationStructureCreateInfoKHR ac{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR, nullptr, 0, rtBlasBuf.buf, 0, bs.accelerationStructureSize, VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, 0};
    if (pCreateAS(dev, &ac, nullptr, &rtBlas) != VK_SUCCESS) return false;
    ac.buffer = rtTlasBuf.buf; ac.size = ts.accelerationStructureSize; ac.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR;
    if (pCreateAS(dev, &ac, nullptr, &rtTlas) != VK_SUCCESS) return false;
    VkAccelerationStructureDeviceAddressInfoKHR ai{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR, nullptr, rtBlas};
    const VkDeviceAddress blasAddr = pASAddr(dev, &ai);
    for (int i = 0; i < 3; ++i) {
        VkAccelerationStructureInstanceKHR in{};
        in.transform.matrix[0][0] = in.transform.matrix[1][1] = in.transform.matrix[2][2] = 1.f;
        in.mask = 0xff; in.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR; in.accelerationStructureReference = blasAddr;
        std::memcpy(rtInst[i].ptr, &in, sizeof in);
    }
    // the occlusion pass
    VkDescriptorSetLayoutBinding b[8] = {{0, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {5, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {6, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 8, b};
    if (vkCreateDescriptorSetLayout(dev, &lci, nullptr, &rtAoSetLayout) != VK_SUCCESS) return false;
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 48};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &rtAoSetLayout, 1, &pr};
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &rtAoLayout) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[4] = {{VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, 3}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 6}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 6}, {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 9}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 4, ps};
    VkDescriptorPool pool;
    if (vkCreateDescriptorPool(dev, &pci, nullptr, &pool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout lays[3] = {rtAoSetLayout, rtAoSetLayout, rtAoSetLayout};
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 3, lays};
    if (vkAllocateDescriptorSets(dev, &dai, rtAoSet) != VK_SUCCESS) return false;
    auto compute = [](const char* src, const char* name, VkPipeline& pipe) {
        std::vector<uint32_t> spv;
        if (!to_spirv(src, EShLangCompute, spv, name)) return false;
        VkShaderModuleCreateInfo sci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, spv.size() * 4, spv.data()};
        VkShaderModule sm;
        if (vkCreateShaderModule(dev, &sci, nullptr, &sm) != VK_SUCCESS) return false;
        VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr}, rtAoLayout, VK_NULL_HANDLE, 0};
        return pCreateCompute(dev, pipeCache, 1, &cci, nullptr, &pipe) == VK_SUCCESS;
    };
    if (!compute(kRtAoCs, "rtao", rtAoPipe) || !compute(kRtBlurCs, "rtaoblur", rtBlurPipe) || !compute(kRtReflCs, "rtrefl", rtReflPipe) || !compute(kRtNrmCs, "rtnrm", rtNrmPipe)) return false;
    rtOk = true;
    RLOG("[rt] ray traced ambient occlusion ready (BLAS %llu MB)\n", (unsigned long long)(bs.accelerationStructureSize >> 20));
    return true;
}

// first scene draw of a frame: the camera, a new capture
void rt_scene_begin() {
    if (rtFrame) return;
    static const bool forceRefl = std::getenv("RTREFL") != nullptr;
    rtFrame = rtOk && dlssFrame && (settings().rt > 0 || settings().rtRefl > 0 || forceRefl);
    rtNumVerts = rtNumIdx = 0;
    // the camera: a 4x4 block whose fourth row is a unit vector and whose first two rows have the screen's aspect
    for (int i = 0; i + 3 < 468; ++i) {
        float n[4];
        for (int r = 0; r < 4; ++r) { const float* v = vpConst + 4 * (i + r); n[r] = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]); }
        if (n[3] > 0.5f && n[0] > 0.1f && n[1] > 0.1f && std::fabs(n[0] / n[1] - 0.5625f) < 0.01f) { rtP00 = n[0] / n[3]; rtP11 = n[1] / n[3]; break; }
    }
}
// a scene draw: where its vertices go in rtVerts (-1: not captured)
int rt_reserve(uint32_t nv, bool opaque) {
    if (!rtFrame || !opaque || rtNumVerts + nv > kRtMaxVerts) return -1;
    const int base = int(rtNumVerts);
    rtNumVerts += nv;
    return base;
}
// its triangles (indices as drawn: strip with restart for 6/9, else a list)
void rt_add(int base, const std::vector<uint32_t>& idx, uint32_t sub, uint32_t prim) {
    if (base < 0) return;
    uint32_t* out = reinterpret_cast<uint32_t*>(rtIdx[histPart].ptr);
    const uint32_t cap = kRtMaxTris * 3;
    auto put = [&](uint32_t a, uint32_t b, uint32_t c) {
        if (rtNumIdx + 3 > cap || a == b || b == c || a == c) return;
        out[rtNumIdx] = uint32_t(base) + a - sub; out[rtNumIdx + 1] = uint32_t(base) + b - sub; out[rtNumIdx + 2] = uint32_t(base) + c - sub; rtNumIdx += 3;
    };
    if (prim == 6 || prim == 9) {
        size_t run = 0;
        for (size_t i = 0; i < idx.size(); ++i) {
            if (idx[i] == 0xffffffffu) { run = 0; continue; }
            if (++run >= 3) put(idx[i - 2], idx[i - 1], idx[i]);
        }
    } else
        for (size_t i = 0; i + 2 < idx.size(); i += 3)
            if (idx[i] != 0xffffffffu && idx[i + 1] != 0xffffffffu && idx[i + 2] != 0xffffffffu) put(idx[i], idx[i + 1], idx[i + 2]);
}
// before DLSS: build the frame's acceleration structure and darken the scene by its occlusion
void rt_ao() {
    if (!rtFrame) return;
    rtFrame = false;
    if (rtNumIdx < 3) return;
    VkCommandBuffer c = cmd();
    VkAccelerationStructureGeometryKHR g{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    g.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR; g.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    g.geometry.triangles = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR, nullptr, VK_FORMAT_R32G32B32_SFLOAT, {rtVerts.addr}, 16, std::max(1u, rtNumVerts) - 1, VK_INDEX_TYPE_UINT32, {rtIdx[histPart].addr}, {}};
    VkAccelerationStructureBuildGeometryInfoKHR bg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR};
    bg.type = VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR; bg.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_BUILD_BIT_KHR;
    bg.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR; bg.dstAccelerationStructure = rtBlas; bg.geometryCount = 1; bg.pGeometries = &g;
    bg.scratchData.deviceAddress = rtScratch.addr;
    VkAccelerationStructureBuildRangeInfoKHR br{rtNumIdx / 3, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* pbr = &br;
    end_rendering();
    if (rtQp) {   // the last use of this frame part is finished: its times, then the new ones
        uint64_t t[4];
        if (rtTsN >= 0 && pQGet(dev, rtQp, uint32_t(histPart) * 4, 4, sizeof t, t, 8, VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && t[3] > t[0]) {
            for (int i = 0; i < 3; ++i) rtTsMs[i] += double(t[i + 1] - t[i]) * rtTsPeriod * 1e-6;
            if (++rtTsN == 240) { RLOG("[rttime] BLAS+TLAS %.2f ms, AO %.2f ms, hasta DLSS %.2f ms (%u tris)\n", rtTsMs[0] / 240, rtTsMs[1] / 240, rtTsMs[2] / 240, rtNumIdx / 3); rtTsN = 0; rtTsMs[0] = rtTsMs[1] = rtTsMs[2] = 0; }
        }
        pQReset(c, rtQp, uint32_t(histPart) * 4, 4);
        rtTsOn = true;
    }
    rt_ts(0);
    barrier_all();
    pBuildAS(c, 1, &bg, &pbr);
    barrier_all();
    VkAccelerationStructureGeometryKHR tg{VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR};
    tg.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR; tg.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
    tg.geometry.instances = {VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR, nullptr, VK_FALSE, {rtInst[histPart].addr}};
    VkAccelerationStructureBuildGeometryInfoKHR tb = bg;
    tb.type = VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR; tb.dstAccelerationStructure = rtTlas; tb.pGeometries = &tg;
    tb.scratchData.deviceAddress = rtScratch.addr + rtTlasScratchOff;
    VkAccelerationStructureBuildRangeInfoKHR tr{1, 0, 0, 0};
    const VkAccelerationStructureBuildRangeInfoKHR* ptr = &tr;
    pBuildAS(c, 1, &tb, &ptr);
    barrier_all();
    rt_ts(1);
    if (!rtAoImg.img || rtAoImg.w != dl.color.w || rtAoImg.h != dl.color.h) {
        if (rtAoImg.img) { Image old = rtAoImg; VkImageView ov = rtAoView; later([old, ov]() mutable { vkDestroyImageView(dev, ov, nullptr); vkDestroyImage(dev, old.img, nullptr); free_mem(old.mem); }); }
        rtAoImg = Image{}; rtAoView = VK_NULL_HANDLE;
        if (!make_image(rtAoImg, VK_FORMAT_R32_SFLOAT, dl.color.w, dl.color.h, 1, 1, VK_IMAGE_USAGE_STORAGE_BIT, false)) return;
        rtAoView = make_view(rtAoImg.img, rtAoImg.fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        image_barrier(rtAoImg.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    VkDescriptorSet set = rtAoSet[histPart];
    VkWriteDescriptorSetAccelerationStructureKHR wa{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR, nullptr, 1, &rtTlas};
    VkDescriptorImageInfo im{VK_NULL_HANDLE, dl.color.view, VK_IMAGE_LAYOUT_GENERAL}, mvI{linearClamp, dl.mvView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo vb{rtVerts.buf, 0, VK_WHOLE_SIZE}, ib{rtIdx[histPart].buf, 0, VK_WHOLE_SIZE};
    const bool refl = settings().rtRefl > 0 || std::getenv("RTREFL");
    if (refl && (!rtCopy.img || rtCopy.w != dl.color.w || rtCopy.h != dl.color.h)) {
        if (rtCopy.img) { Image old = rtCopy; VkImageView ov = rtCopyView; later([old, ov]() mutable { vkDestroyImageView(dev, ov, nullptr); vkDestroyImage(dev, old.img, nullptr); free_mem(old.mem); }); }
        rtCopy = Image{}; rtCopyView = VK_NULL_HANDLE;
        if (!make_image(rtCopy, dl.color.fmt, dl.color.w, dl.color.h, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false)) return;
        rtCopyView = make_view(rtCopy.img, rtCopy.fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        image_barrier(rtCopy.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    VkDescriptorImageInfo aoI{VK_NULL_HANDLE, rtAoView, VK_IMAGE_LAYOUT_GENERAL}, cpI{linearClamp, rtCopy.img ? rtCopyView : dl.mvView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorBufferInfo nb{rtNrm.buf, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet w[8]{};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, &wa, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR, nullptr, nullptr, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &im, nullptr, nullptr};
    w[2] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 2, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &mvI, nullptr, nullptr};
    w[3] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vb, nullptr};
    w[4] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 4, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &ib, nullptr};
    w[5] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 5, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &aoI, nullptr, nullptr};
    w[6] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 6, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &cpI, nullptr, nullptr};
    w[7] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 7, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &nb, nullptr};
    vkUpdateDescriptorSets(dev, 8, w, 0, nullptr);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, rtAoPipe);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, rtAoLayout, 0, 1, &set, 0, nullptr);
    static const char* eR = std::getenv("RTAORADIUS"); static const char* eS = std::getenv("RTAOSTRENGTH");
    const bool high = settings().rt >= 2;   // "Alta": more rays, wider and stronger
    const float radius = eR ? float(std::atof(eR)) : high ? 1.5f : 1.0f, strength = eS ? float(std::atof(eS)) : high ? 0.9f : 0.8f;
    const float rays = high ? 4.f : 2.f;
    const float pc[12] = {rtP00, rtP11, float(dl.color.w), float(dl.color.h), rtVp[0], rtVp[1], rtVp[2], rtVp[3], radius, strength, float(rtFrameNo++ & 0xffff), rays};
    const uint32_t gx = (dl.color.w + 7) / 8, gy = (dl.color.h + 7) / 8;
    if (settings().rt > 0) {
        vkCmdPushConstants_(c, rtAoLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
        pDispatch(c, gx, gy, 1);
        barrier_all();
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, rtBlurPipe);
        pDispatch(c, gx, gy, 1);
        barrier_all();
    }
    if (refl && rtCopy.img) {
        VkImageCopy cp{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {dl.color.w, dl.color.h, 1}};
        vkCmdCopyImage(c, dl.color.img, VK_IMAGE_LAYOUT_GENERAL, rtCopy.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
        barrier_all();
        static const char* eK = std::getenv("RTREFLK");
        const float rp[12] = {rtP00, rtP11, float(dl.color.w), float(dl.color.h), rtVp[0], rtVp[1], rtVp[2], rtVp[3], 0, eK ? float(std::atof(eK)) : settings().rtRefl >= 2 ? 2.5f : 1.5f, 0, std::getenv("RTREFLDBG") ? 1.f : 0.f};
        pFill(c, rtNrm.buf, 0, VkDeviceSize(rtNumVerts) * 16, 0);
        barrier_all();
        const float np[12] = {0, 0, 0, 0, 0, 0, 0, 0, float(rtNumIdx / 3), 0, 0, 0};
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, rtNrmPipe);
        vkCmdPushConstants_(c, rtAoLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof np, np);
        pDispatch(c, (rtNumIdx / 3 + 63) / 64, 1, 1);
        barrier_all();
        vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, rtReflPipe);
        vkCmdPushConstants_(c, rtAoLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof rp, rp);
        pDispatch(c, gx, gy, 1);
        barrier_all();
    }
    rt_ts(2);
}
