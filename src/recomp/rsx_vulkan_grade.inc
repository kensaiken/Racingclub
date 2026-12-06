// Colour enhancement ("Realce de color"): a compute pass over the 3D scene after DLSS (the HUD and menus are drawn
// later by the game, so they keep their colours). The game's image is LDR and its light is baked into the textures:
// this gives it a more modern look with a filmic contrast curve, vibrance (dull colours gain more than vivid ones),
// a touch of warmth for the Riviera sun and a soft glow around the brightest areas. Part of rsx_vulkan.cpp.

const char* const kGradeCs = R"(#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0, rgba8) uniform image2D img;
layout(set = 0, binding = 1) uniform sampler2D src;   // the same image, read through a sampler (blurred taps for the glow)
layout(push_constant) uniform P { vec4 a; } pc;        // a: w h strength -
void main() {
    ivec2 p = ivec2(gl_GlobalInvocationID.xy);
    if (p.x >= int(pc.a.x) || p.y >= int(pc.a.y)) return;
    float k = pc.a.z;
    vec2 uv = (vec2(p) + 0.5) / pc.a.xy, px = 1.0 / pc.a.xy;
    vec3 c = texelFetch(src, p, 0).rgb;
    // glow: bright parts (sky, sun on white walls, lights) bleed a little light around them
    vec3 g = vec3(0.0);
    for (int i = 0; i < 12; ++i) {
        float an = float(i) * 2.3998, r = 6.0 + 2.2 * float(i);
        vec3 s = textureLod(src, uv + vec2(cos(an), sin(an)) * r * px, 0.0).rgb;
        g += max(s - 0.72, 0.0);
    }
    c += g / 12.0 * 0.9 * k;
    // vibrance: lifts dull colours, leaves vivid ones
    float l = dot(c, vec3(0.2126, 0.7152, 0.0722));
    float sat = max(c.r, max(c.g, c.b)) - min(c.r, min(c.g, c.b));
    c = mix(vec3(l), c, 1.0 + k * 0.45 * (1.0 - sat));
    // filmic contrast: deeper shadows, brighter highlights, mid tones kept
    vec3 x = clamp(c, 0.0, 1.0);
    vec3 s = x * x * (3.0 - 2.0 * x);
    c = mix(c, s, k * 0.4);
    // warmth
    c *= vec3(1.0 + 0.035 * k, 1.0 + 0.01 * k, 1.0 - 0.04 * k);
    imageStore(img, p, vec4(clamp(c, 0.0, 1.0), 1.0));
}
)";

namespace grade {
VkPipeline pipe = VK_NULL_HANDLE;
VkPipelineLayout layout = VK_NULL_HANDLE;
VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
VkDescriptorSet sets[3] = {};
Image tmp;                          // the input copy (a pixel's glow reads its neighbours, which the pass overwrites)
VkImageView tmpView = VK_NULL_HANDLE;
PFN_vkCreateComputePipelines createCompute = nullptr;
PFN_vkCmdDispatch dispatch = nullptr;
bool ok = false;

bool init() {
    createCompute = reinterpret_cast<PFN_vkCreateComputePipelines>(vkGetDeviceProcAddr(dev, "vkCreateComputePipelines"));
    dispatch = reinterpret_cast<PFN_vkCmdDispatch>(vkGetDeviceProcAddr(dev, "vkCmdDispatch"));
    if (!createCompute || !dispatch) return false;
    VkDescriptorSetLayoutBinding b[2] = {{0, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                         {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    VkDescriptorSetLayoutCreateInfo lci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, b};
    if (vkCreateDescriptorSetLayout(dev, &lci, nullptr, &setLayout) != VK_SUCCESS) return false;
    VkPushConstantRange pr{VK_SHADER_STAGE_COMPUTE_BIT, 0, 16};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 1, &setLayout, 1, &pr};
    if (vkCreatePipelineLayout(dev, &pl, nullptr, &layout) != VK_SUCCESS) return false;
    VkDescriptorPoolSize ps[2] = {{VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 3}, {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}};
    VkDescriptorPoolCreateInfo pci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 2, ps};
    VkDescriptorPool pool;
    if (vkCreateDescriptorPool(dev, &pci, nullptr, &pool) != VK_SUCCESS) return false;
    VkDescriptorSetLayout lays[3] = {setLayout, setLayout, setLayout};
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, pool, 3, lays};
    if (vkAllocateDescriptorSets(dev, &dai, sets) != VK_SUCCESS) return false;
    std::vector<uint32_t> spv;
    if (!to_spirv(kGradeCs, EShLangCompute, spv, "grade")) return false;
    VkShaderModuleCreateInfo sci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO, nullptr, 0, spv.size() * 4, spv.data()};
    VkShaderModule sm;
    if (vkCreateShaderModule(dev, &sci, nullptr, &sm) != VK_SUCCESS) return false;
    VkComputePipelineCreateInfo cci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO, nullptr, 0, {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, sm, "main", nullptr}, layout, VK_NULL_HANDLE, 0};
    ok = createCompute(dev, pipeCache, 1, &cci, nullptr, &pipe) == VK_SUCCESS;
    return ok;
}

// in place on a storage image in GENERAL layout (outside rendering)
void apply(const Image& im, VkImageView view, float strength) {
    if (!ok || strength <= 0.f) return;
    if (!tmp.img || tmp.w != im.w || tmp.h != im.h) {
        if (tmp.img) { Image old = tmp; VkImageView ov = tmpView; later([old, ov]() mutable { vkDestroyImageView(dev, ov, nullptr); vkDestroyImage(dev, old.img, nullptr); free_mem(old.mem); }); }
        tmp = Image{}; tmpView = VK_NULL_HANDLE;
        if (!make_image(tmp, im.fmt, im.w, im.h, 1, 1, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, false)) return;
        tmpView = make_view(tmp.img, tmp.fmt, VK_IMAGE_VIEW_TYPE_2D, VK_IMAGE_ASPECT_COLOR_BIT, 1, 1);
        image_barrier(tmp.img, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL);
    }
    VkCommandBuffer c = cmd();
    VkImageCopy cp{{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {}, {im.w, im.h, 1}};
    vkCmdCopyImage(c, im.img, VK_IMAGE_LAYOUT_GENERAL, tmp.img, VK_IMAGE_LAYOUT_GENERAL, 1, &cp);
    barrier_all();
    VkDescriptorSet set = sets[histPart];
    VkDescriptorImageInfo io{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL}, ii{linearClamp, tmpView, VK_IMAGE_LAYOUT_GENERAL};
    VkWriteDescriptorSet w[2] = {{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &io, nullptr, nullptr},
                                 {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr}};
    vkUpdateDescriptorSets(dev, 2, w, 0, nullptr);
    vkCmdBindPipeline(c, VK_PIPELINE_BIND_POINT_COMPUTE, pipe);
    vkCmdBindDescriptorSets(c, VK_PIPELINE_BIND_POINT_COMPUTE, layout, 0, 1, &set, 0, nullptr);
    const float pc[4] = {float(im.w), float(im.h), strength, 0};
    vkCmdPushConstants_(c, layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof pc, pc);
    dispatch(c, (im.w + 7) / 8, (im.h + 7) / 8, 1);
    barrier_all();
}
}  // namespace grade
