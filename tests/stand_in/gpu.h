#pragma once
#define VK_ENABLE_BETA_EXTENSIONS
#include <vulkan/vulkan.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

#define VK(x)                                                        \
    do {                                                             \
        VkResult r_ = (x);                                           \
        if (r_ != VK_SUCCESS) {                                      \
            fprintf(stderr, "%s:%d %s = %d\n", __FILE__, __LINE__, #x, int(r_)); \
            exit(2);                                                 \
        }                                                            \
    } while (0)

struct Buffer {
    VkBuffer buffer{};
    VkDeviceMemory memory{};
    uint8_t* cpu = nullptr;
    VkDeviceSize size = 0, used = 0;
};
struct Slice {
    VkDeviceSize offset;
    uint8_t* cpu;
};
struct Image {
    VkImage image{};
    VkDeviceMemory memory{};
    VkImageView view{};
    VkFormat format{};
    uint32_t w = 0, h = 0;
};

struct Binds {
    VkDescriptorBufferInfo ubo[4]{};
    VkDescriptorBufferInfo vertices{}, sink{};
    VkImageView views[4]{};
    VkSampler samplers[4]{};
};

struct PipelineDesc {
    VkShaderModule vs{}, ps{};
    std::vector<VkVertexInputAttributeDescription> attrs;
    std::vector<VkVertexInputBindingDescription> binds;
    VkFormat color = VK_FORMAT_UNDEFINED, depth = VK_FORMAT_UNDEFINED;
    VkCompareOp compare = VK_COMPARE_OP_ALWAYS;
    bool depth_write = false;
    VkPrimitiveTopology topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
};

struct Gpu {
    VkInstance instance{};
    VkPhysicalDevice physical{};
    VkDevice device{};
    VkQueue queue{};
    VkCommandPool pool{};
    VkDescriptorSetLayout set_layout{};
    VkPipelineLayout layout{};
    PFN_vkCmdPushDescriptorSetKHR push{};
    VkPhysicalDeviceMemoryProperties memory{};

    void Open();
    Buffer MakeBuffer(VkDeviceSize size);
    void Free(Buffer& b);
    Slice Take(Buffer& b, VkDeviceSize size, VkDeviceSize align = 256);
    Image MakeImage(VkFormat f, uint32_t w, uint32_t h, VkImageUsageFlags usage, uint32_t depth = 1, uint32_t levels = 1,
                    bool cube = false);
    VkShaderModule Module(const void* code, size_t bytes);
    VkPipeline MakePipeline(const PipelineDesc& d);
    void Run(const std::function<void(VkCommandBuffer)>& record);
    void Bind(VkCommandBuffer cb, const Binds& b);
    void Barrier(VkCommandBuffer cb, VkImage image, VkImageAspectFlags aspect, VkImageLayout from, VkImageLayout to);
};
