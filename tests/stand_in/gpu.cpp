#include "gpu.h"

void Gpu::Open() {
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.apiVersion = VK_API_VERSION_1_3;
    const char* iext[] = {VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME};
    VkInstanceCreateInfo ii{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ii.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
    ii.pApplicationInfo = &app;
    ii.enabledExtensionCount = 1;
    ii.ppEnabledExtensionNames = iext;
    VK(vkCreateInstance(&ii, nullptr, &instance));
    uint32_t n = 1;
    vkEnumeratePhysicalDevices(instance, &n, &physical);
    VkPhysicalDeviceProperties p;
    vkGetPhysicalDeviceProperties(physical, &p);
    printf("device %s, driver %08X\n", p.deviceName, p.driverVersion);
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    float one = 1;
    VkDeviceQueueCreateInfo qi{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    qi.queueCount = 1;
    qi.pQueuePriorities = &one;
    VkPhysicalDevicePortabilitySubsetFeaturesKHR subset{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PORTABILITY_SUBSET_FEATURES_KHR};
    VkPhysicalDeviceFeatures2 has{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &subset};
    vkGetPhysicalDeviceFeatures2(physical, &has);
    VkPhysicalDeviceVulkan13Features f13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES, &subset};
    f13.dynamicRendering = f13.synchronization2 = VK_TRUE;
    VkPhysicalDeviceFeatures2 f{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2, &f13};
    f.features.vertexPipelineStoresAndAtomics = VK_TRUE;
    f.features.robustBufferAccess = has.features.robustBufferAccess;
    const char* dext[] = {VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME, VK_KHR_PORTABILITY_SUBSET_EXTENSION_NAME};
    VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, &f};
    di.queueCreateInfoCount = 1;
    di.pQueueCreateInfos = &qi;
    di.enabledExtensionCount = 2;
    di.ppEnabledExtensionNames = dext;
    VK(vkCreateDevice(physical, &di, nullptr, &device));
    vkGetDeviceQueue(device, 0, 0, &queue);
    push = PFN_vkCmdPushDescriptorSetKHR(vkGetDeviceProcAddr(device, "vkCmdPushDescriptorSetKHR"));
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    VK(vkCreateCommandPool(device, &pi, nullptr, &pool));

    std::vector<VkDescriptorSetLayoutBinding> b;
    auto add = [&](uint32_t at, VkDescriptorType t) { b.push_back({at, t, 1, VK_SHADER_STAGE_ALL_GRAPHICS, nullptr}); };
    for (uint32_t i = 0; i < 4; i++) add(i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER);
    for (uint32_t i = 0; i < 4; i++) add(4 + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE);
    for (uint32_t i = 0; i < 4; i++) add(8 + i, VK_DESCRIPTOR_TYPE_SAMPLER);
    add(12, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    add(20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER);
    VkDescriptorSetLayoutCreateInfo si{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    si.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    si.bindingCount = uint32_t(b.size());
    si.pBindings = b.data();
    VK(vkCreateDescriptorSetLayout(device, &si, nullptr, &set_layout));
    VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    li.setLayoutCount = 1;
    li.pSetLayouts = &set_layout;
    VK(vkCreatePipelineLayout(device, &li, nullptr, &layout));
}

Buffer Gpu::MakeBuffer(VkDeviceSize size) {
    Buffer b;
    b.size = size;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size;
    bi.usage = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
               VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    VK(vkCreateBuffer(device, &bi, nullptr, &b.buffer));
    VkMemoryRequirements mr;
    vkGetBufferMemoryRequirements(device, b.buffer, &mr);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mi.allocationSize = mr.size;
    constexpr VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++)
        if ((mr.memoryTypeBits >> i & 1) && (memory.memoryTypes[i].propertyFlags & want) == want) mi.memoryTypeIndex = i;
    VK(vkAllocateMemory(device, &mi, nullptr, &b.memory));
    VK(vkBindBufferMemory(device, b.buffer, b.memory, 0));
    VK(vkMapMemory(device, b.memory, 0, VK_WHOLE_SIZE, 0, reinterpret_cast<void**>(&b.cpu)));
    return b;
}

void Gpu::Free(Buffer& b) {
    vkDestroyBuffer(device, b.buffer, nullptr);
    vkFreeMemory(device, b.memory, nullptr);
    b = {};
}

Slice Gpu::Take(Buffer& b, VkDeviceSize size, VkDeviceSize align) {
    VkDeviceSize at = (b.used + align - 1) / align * align;
    if (at + size > b.size) {
        fprintf(stderr, "the test's buffer is too small: %llu + %llu > %llu\n", at, size, b.size);
        exit(2);
    }
    b.used = at + size;
    return {at, b.cpu + at};
}

Image Gpu::MakeImage(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage, uint32_t depth, uint32_t levels, bool cube) {
    Image im;
    im.format = f;
    im.w = w;
    im.h = h;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ii.imageType = depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ii.format = f;
    ii.extent = {w, h, depth};
    ii.mipLevels = levels;
    ii.arrayLayers = cube ? 6 : 1;
    ii.samples = VK_SAMPLE_COUNT_1_BIT;
    ii.usage = usage;
    VK(vkCreateImage(device, &ii, nullptr, &im.image));
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(device, im.image, &mr);
    VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    mi.allocationSize = mr.size;
    for (uint32_t i = 0; i < memory.memoryTypeCount; i++) {
        bool local = memory.memoryTypes[i].propertyFlags & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
        if ((mr.memoryTypeBits >> i & 1) && local) {
            mi.memoryTypeIndex = i;
            break;
        }
    }
    VK(vkAllocateMemory(device, &mi, nullptr, &im.memory));
    VK(vkBindImageMemory(device, im.image, im.memory, 0));
    bool z = f == VK_FORMAT_D32_SFLOAT;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = im.image;
    vi.viewType = cube ? VK_IMAGE_VIEW_TYPE_CUBE : depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    vi.format = f;
    vi.subresourceRange = {VkImageAspectFlags(z ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT), 0, levels, 0,
                           cube ? 6u : 1u};
    VK(vkCreateImageView(device, &vi, nullptr, &im.view));
    return im;
}

VkShaderModule Gpu::Module(const void* code, size_t bytes) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = bytes;
    ci.pCode = static_cast<const uint32_t*>(code);
    VkShaderModule m;
    VK(vkCreateShaderModule(device, &ci, nullptr, &m));
    return m;
}

VkPipeline Gpu::MakePipeline(const PipelineDesc& d) {
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, d.vs, "main"};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, d.ps, "main"};
    VkPipelineVertexInputStateCreateInfo in{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    in.vertexAttributeDescriptionCount = uint32_t(d.attrs.size());
    in.pVertexAttributeDescriptions = d.attrs.data();
    in.vertexBindingDescriptionCount = uint32_t(d.binds.size());
    in.pVertexBindingDescriptions = d.binds.data();
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = d.topology;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.rasterizerDiscardEnable = !d.ps;
    rs.cullMode = VK_CULL_MODE_NONE;
    rs.frontFace = VK_FRONT_FACE_CLOCKWISE;
    rs.lineWidth = 1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = d.depth != VK_FORMAT_UNDEFINED;
    ds.depthWriteEnable = d.depth_write;
    ds.depthCompareOp = d.compare;
    VkPipelineColorBlendAttachmentState ba{};
    ba.colorWriteMask = 15;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    uint32_t colors = d.color != VK_FORMAT_UNDEFINED;
    cb.attachmentCount = colors;
    cb.pAttachments = &ba;
    VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_VERTEX_INPUT_BINDING_STRIDE};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = d.binds.empty() ? 2 : 3;
    dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo ri{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    ri.colorAttachmentCount = colors;
    ri.pColorAttachmentFormats = &d.color;
    ri.depthAttachmentFormat = d.depth;
    VkGraphicsPipelineCreateInfo gi{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO, &ri};
    gi.stageCount = d.ps ? 2 : 1;
    gi.pStages = stages;
    gi.pVertexInputState = &in;
    gi.pInputAssemblyState = &ia;
    gi.pViewportState = &vp;
    gi.pRasterizationState = &rs;
    gi.pMultisampleState = &ms;
    gi.pDepthStencilState = &ds;
    gi.pColorBlendState = &cb;
    gi.pDynamicState = &dy;
    gi.layout = layout;
    VkPipeline p = VK_NULL_HANDLE;
    VK(vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &gi, nullptr, &p));
    return p;
}

void Gpu::Run(const std::function<void(VkCommandBuffer)>& record) {
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = pool;
    ai.commandBufferCount = 1;
    VkCommandBuffer cb;
    VK(vkAllocateCommandBuffers(device, &ai, &cb));
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    VK(vkBeginCommandBuffer(cb, &bi));
    record(cb);
    VkMemoryBarrier2 mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    mb.srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    mb.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    mb.dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
    mb.dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.memoryBarrierCount = 1;
    dep.pMemoryBarriers = &mb;
    vkCmdPipelineBarrier2(cb, &dep);
    VK(vkEndCommandBuffer(cb));
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cb;
    VK(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE));
    VK(vkQueueWaitIdle(queue));
    vkFreeCommandBuffers(device, pool, 1, &cb);
}

void Gpu::Bind(VkCommandBuffer cb, const Binds& b) {
    std::vector<VkWriteDescriptorSet> w;
    VkDescriptorImageInfo images[8];
    auto add = [&](uint32_t at, VkDescriptorType t) -> VkWriteDescriptorSet& {
        VkWriteDescriptorSet x{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        x.dstBinding = at;
        x.descriptorCount = 1;
        x.descriptorType = t;
        w.push_back(x);
        return w.back();
    };
    for (uint32_t i = 0; i < 4; i++)
        if (b.ubo[i].buffer) add(i, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER).pBufferInfo = &b.ubo[i];
    if (b.vertices.buffer) add(12, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &b.vertices;
    if (b.sink.buffer) add(20, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER).pBufferInfo = &b.sink;
    for (uint32_t i = 0; i < 4; i++) {
        if (!b.views[i]) continue;
        images[i] = {VK_NULL_HANDLE, b.views[i], VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        images[4 + i] = {b.samplers[i], VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
        add(4 + i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE).pImageInfo = &images[i];
        add(8 + i, VK_DESCRIPTOR_TYPE_SAMPLER).pImageInfo = &images[4 + i];
    }
    push(cb, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, uint32_t(w.size()), w.data());
}

void Gpu::Barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask = b.dstStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    b.srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_2_MEMORY_READ_BIT | VK_ACCESS_2_MEMORY_WRITE_BIT;
    b.oldLayout = from;
    b.newLayout = to;
    b.image = image;
    b.subresourceRange = {aspect, 0, VK_REMAINING_MIP_LEVELS, 0, VK_REMAINING_ARRAY_LAYERS};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers = &b;
    vkCmdPipelineBarrier2(cb, &dep);
}
