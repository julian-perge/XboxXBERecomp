#pragma once
// Vulkan through vulkan-1.dll, loaded at run time: a PC without it still starts on Direct3D
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#if defined(__APPLE__) && !defined(VK_ENABLE_BETA_EXTENSIONS)
// VK_KHR_portability_subset, which tells what MoltenVK leaves out, is a beta extension of the headers.
#define VK_ENABLE_BETA_EXTENSIONS
#endif
#include <vulkan/vulkan.h>
#ifdef _WIN32
#include <vulkan/vulkan_win32.h>
#endif

namespace gpu {

// Off Windows SDL makes the window's surface, so no surface function of a platform is loaded.
#ifdef _WIN32
#define VK_PLATFORM_FUNCTIONS(X) X(vkCreateWin32SurfaceKHR)
#else
#define VK_PLATFORM_FUNCTIONS(X)
#endif

#define VK_GLOBAL_FUNCTIONS(X)              \
    X(vkCreateInstance)                     \
    X(vkEnumerateInstanceExtensionProperties) \
    X(vkEnumerateInstanceVersion)

#define VK_INSTANCE_FUNCTIONS(X)                   \
    X(vkDestroyInstance)                           \
    X(vkEnumeratePhysicalDevices)                  \
    X(vkGetPhysicalDeviceProperties)               \
    X(vkGetPhysicalDeviceProperties2)              \
    X(vkGetPhysicalDeviceFeatures2)                \
    X(vkGetPhysicalDeviceQueueFamilyProperties)    \
    X(vkGetPhysicalDeviceMemoryProperties)         \
    X(vkGetPhysicalDeviceFormatProperties)         \
    X(vkEnumerateDeviceExtensionProperties)        \
    X(vkCreateDevice)                              \
    X(vkGetDeviceProcAddr)                         \
    VK_PLATFORM_FUNCTIONS(X)                       \
    X(vkDestroySurfaceKHR)                         \
    X(vkGetPhysicalDeviceSurfaceSupportKHR)        \
    X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR)   \
    X(vkGetPhysicalDeviceSurfaceFormatsKHR)        \
    X(vkGetPhysicalDeviceSurfacePresentModesKHR)

#define VK_DEVICE_FUNCTIONS(X)       \
    X(vkDestroyDevice)               \
    X(vkGetDeviceQueue)              \
    X(vkDeviceWaitIdle)              \
    X(vkQueueSubmit2)                \
    X(vkQueuePresentKHR)             \
    X(vkCreateSwapchainKHR)          \
    X(vkDestroySwapchainKHR)         \
    X(vkGetSwapchainImagesKHR)       \
    X(vkAcquireNextImageKHR)         \
    X(vkCreateCommandPool)           \
    X(vkDestroyCommandPool)          \
    X(vkResetCommandPool)            \
    X(vkAllocateCommandBuffers)      \
    X(vkBeginCommandBuffer)          \
    X(vkEndCommandBuffer)            \
    X(vkCreateSemaphore)             \
    X(vkDestroySemaphore)            \
    X(vkWaitSemaphores)              \
    X(vkGetSemaphoreCounterValue)    \
    X(vkAllocateMemory)              \
    X(vkFreeMemory)                  \
    X(vkMapMemory)                   \
    X(vkCreateBuffer)                \
    X(vkDestroyBuffer)               \
    X(vkGetBufferMemoryRequirements) \
    X(vkBindBufferMemory)            \
    X(vkCreateImage)                 \
    X(vkDestroyImage)                \
    X(vkGetImageMemoryRequirements)  \
    X(vkBindImageMemory)             \
    X(vkCreateImageView)             \
    X(vkDestroyImageView)            \
    X(vkCreateSampler)               \
    X(vkDestroySampler)              \
    X(vkCreateShaderModule)          \
    X(vkDestroyShaderModule)         \
    X(vkCreateDescriptorSetLayout)   \
    X(vkDestroyDescriptorSetLayout)  \
    X(vkCreatePipelineLayout)        \
    X(vkDestroyPipelineLayout)       \
    X(vkCreateGraphicsPipelines)     \
    X(vkDestroyPipeline)             \
    X(vkCreatePipelineCache)         \
    X(vkDestroyPipelineCache)        \
    X(vkGetPipelineCacheData)        \
    X(vkCreateDescriptorPool)        \
    X(vkDestroyDescriptorPool)       \
    X(vkCmdPipelineBarrier2)         \
    X(vkCmdBeginRendering)           \
    X(vkCmdEndRendering)             \
    X(vkCmdBindPipeline)             \
    X(vkCmdPushDescriptorSetKHR)     \
    X(vkCmdSetViewport)              \
    X(vkCmdSetScissor)               \
    X(vkCmdSetBlendConstants)        \
    X(vkCmdSetStencilReference)      \
    X(vkCmdSetPrimitiveTopology)     \
    X(vkCmdSetCullMode)              \
    X(vkCmdSetFrontFace)             \
    X(vkCmdSetDepthTestEnable)       \
    X(vkCmdSetDepthWriteEnable)      \
    X(vkCmdSetDepthCompareOp)        \
    X(vkCmdSetStencilTestEnable)     \
    X(vkCmdSetStencilOp)             \
    X(vkCmdSetStencilCompareMask)    \
    X(vkCmdSetStencilWriteMask)      \
    X(vkCmdSetDepthBiasEnable)       \
    X(vkCmdSetDepthBias)             \
    X(vkCmdBindVertexBuffers2)       \
    X(vkCmdBindIndexBuffer)          \
    X(vkCmdDraw)                     \
    X(vkCmdDrawIndexed)              \
    X(vkCmdClearAttachments)         \
    X(vkCmdClearColorImage)          \
    X(vkCmdClearDepthStencilImage)   \
    X(vkCmdCopyImage)                \
    X(vkCmdCopyBufferToImage)        \
    X(vkCmdCopyImageToBuffer)        \
    X(vkCmdResolveImage)             \
    X(vkCreateQueryPool)             \
    X(vkDestroyQueryPool)            \
    X(vkGetQueryPoolResults)         \
    X(vkCmdResetQueryPool)           \
    X(vkCmdBeginQuery)               \
    X(vkCmdEndQuery)

#define VK_DECLARE_FUNCTION(name) extern PFN_##name name;
extern PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr;
VK_GLOBAL_FUNCTIONS(VK_DECLARE_FUNCTION)
VK_INSTANCE_FUNCTIONS(VK_DECLARE_FUNCTION)
VK_DEVICE_FUNCTIONS(VK_DECLARE_FUNCTION)
#undef VK_DECLARE_FUNCTION

// vulkan-1.dll and the functions before an instance; false when the PC has no Vulkan
bool LoadVulkan();
void LoadInstanceFunctions(VkInstance instance);
// the name of the first function the driver lacks, null when it has them all
const char* LoadDeviceFunctions(VkDevice device);

}  // namespace gpu
