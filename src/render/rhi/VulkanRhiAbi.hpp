#pragma once

#include <cstddef>
#include <cstdint>

namespace aero::rhi::vk {

#if defined(_WIN32)
#define AERO_VKAPI __stdcall
#else
#define AERO_VKAPI
#endif

#define AERO_VK_DEFINE_HANDLE(object) struct object##_T; using object = object##_T*;
#define AERO_VK_DEFINE_ND_HANDLE(object) using object = std::uint64_t;

AERO_VK_DEFINE_HANDLE(VkInstance)
AERO_VK_DEFINE_HANDLE(VkPhysicalDevice)
AERO_VK_DEFINE_HANDLE(VkDevice)
AERO_VK_DEFINE_HANDLE(VkQueue)
AERO_VK_DEFINE_HANDLE(VkCommandBuffer)

AERO_VK_DEFINE_ND_HANDLE(VkDeviceMemory)
AERO_VK_DEFINE_ND_HANDLE(VkBuffer)
AERO_VK_DEFINE_ND_HANDLE(VkImage)
AERO_VK_DEFINE_ND_HANDLE(VkImageView)
AERO_VK_DEFINE_ND_HANDLE(VkSampler)
AERO_VK_DEFINE_ND_HANDLE(VkShaderModule)
AERO_VK_DEFINE_ND_HANDLE(VkDescriptorSetLayout)
AERO_VK_DEFINE_ND_HANDLE(VkDescriptorPool)
AERO_VK_DEFINE_ND_HANDLE(VkDescriptorSet)
AERO_VK_DEFINE_ND_HANDLE(VkPipelineLayout)
AERO_VK_DEFINE_ND_HANDLE(VkRenderPass)
AERO_VK_DEFINE_ND_HANDLE(VkFramebuffer)
AERO_VK_DEFINE_ND_HANDLE(VkPipeline)
AERO_VK_DEFINE_ND_HANDLE(VkPipelineCache)
AERO_VK_DEFINE_ND_HANDLE(VkCommandPool)
AERO_VK_DEFINE_ND_HANDLE(VkFence)
AERO_VK_DEFINE_ND_HANDLE(VkSemaphore)
AERO_VK_DEFINE_ND_HANDLE(VkSurfaceKHR)
AERO_VK_DEFINE_ND_HANDLE(VkSwapchainKHR)
AERO_VK_DEFINE_ND_HANDLE(VkDebugUtilsMessengerEXT)

using VkFlags = std::uint32_t;
using VkBool32 = std::uint32_t;
using VkDeviceSize = std::uint64_t;
using VkSampleMask = std::uint32_t;
using VkResult = std::int32_t;
using VkFormat = std::int32_t;
using VkStructureType = std::uint32_t;
using VkImageLayout = std::int32_t;

inline constexpr VkBool32 VK_FALSE = 0u;
inline constexpr VkBool32 VK_TRUE = 1u;
inline constexpr std::uint64_t VK_NULL_HANDLE = 0u;
inline constexpr std::uint64_t VK_WHOLE_SIZE = ~0ULL;
inline constexpr std::uint32_t VK_QUEUE_FAMILY_IGNORED = ~0u;
inline constexpr std::uint32_t VK_SUBPASS_EXTERNAL = ~0u;
inline constexpr std::uint32_t VK_API_VERSION_1_0 = (1u << 22u);
inline constexpr std::uint32_t VK_API_VERSION_1_1 = (1u << 22u) | (1u << 12u);
inline constexpr std::uint32_t VK_API_VERSION_1_2 = (1u << 22u) | (2u << 12u);
inline constexpr std::uint32_t VK_API_VERSION_1_3 = (1u << 22u) | (3u << 12u);

// VkResult
inline constexpr VkResult VK_SUCCESS = 0;
inline constexpr VkResult VK_NOT_READY = 1;
inline constexpr VkResult VK_TIMEOUT = 2;
inline constexpr VkResult VK_SUBOPTIMAL_KHR = 1000001003;
inline constexpr VkResult VK_ERROR_OUT_OF_DATE_KHR = -1000001004;

// VkStructureType
inline constexpr VkStructureType VK_STRUCTURE_TYPE_APPLICATION_INFO = 0u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO = 2u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO = 3u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_SUBMIT_INFO = 4u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO = 9u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO = 14u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO = 15u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO = 16u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO = 18u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO = 19u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO = 20u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO = 22u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO = 23u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO = 24u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO = 25u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO = 26u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO = 27u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO = 28u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO = 30u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO = 31u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO = 32u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO = 33u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO = 34u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET = 35u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO = 37u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO = 38u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO = 43u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR = 1000001000u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PRESENT_INFO_KHR = 1000001001u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR = 1000004000u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR = 1000009000u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_RENDERING_INFO = 1000044000u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO = 1000044001u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO = 1000044002u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES = 1000044003u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 = 1000059000u;
inline constexpr VkStructureType VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT = 1000128004u;

// VkPhysicalDeviceType
inline constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_OTHER = 0u;
inline constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU = 1u;
inline constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU = 2u;
inline constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU = 3u;
inline constexpr std::uint32_t VK_PHYSICAL_DEVICE_TYPE_CPU = 4u;

// VkFormat
inline constexpr VkFormat VK_FORMAT_UNDEFINED = 0;
inline constexpr VkFormat VK_FORMAT_R8_UNORM = 9;
inline constexpr VkFormat VK_FORMAT_R8G8B8A8_UNORM = 37;
inline constexpr VkFormat VK_FORMAT_R8G8B8A8_SRGB = 43;
inline constexpr VkFormat VK_FORMAT_B8G8R8A8_UNORM = 44;
inline constexpr VkFormat VK_FORMAT_B8G8R8A8_SRGB = 50;
inline constexpr VkFormat VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64;
inline constexpr VkFormat VK_FORMAT_R16G16B16A16_SFLOAT = 97;
inline constexpr VkFormat VK_FORMAT_R32_UINT = 98;
inline constexpr VkFormat VK_FORMAT_R32_SFLOAT = 100;
inline constexpr VkFormat VK_FORMAT_R32G32_SFLOAT = 103;
inline constexpr VkFormat VK_FORMAT_BC1_RGB_UNORM_BLOCK = 131;
inline constexpr VkFormat VK_FORMAT_BC1_RGB_SRGB_BLOCK = 132;
inline constexpr VkFormat VK_FORMAT_BC1_RGBA_UNORM_BLOCK = 133;
inline constexpr VkFormat VK_FORMAT_BC1_RGBA_SRGB_BLOCK = 134;
inline constexpr VkFormat VK_FORMAT_BC2_UNORM_BLOCK = 135;
inline constexpr VkFormat VK_FORMAT_BC2_SRGB_BLOCK = 136;
inline constexpr VkFormat VK_FORMAT_BC3_UNORM_BLOCK = 137;
inline constexpr VkFormat VK_FORMAT_BC3_SRGB_BLOCK = 138;
inline constexpr VkFormat VK_FORMAT_BC4_UNORM_BLOCK = 139;
inline constexpr VkFormat VK_FORMAT_BC5_UNORM_BLOCK = 141;
inline constexpr VkFormat VK_FORMAT_BC6H_UFLOAT_BLOCK = 143;
inline constexpr VkFormat VK_FORMAT_BC7_UNORM_BLOCK = 145;
inline constexpr VkFormat VK_FORMAT_BC7_SRGB_BLOCK = 146;
inline constexpr VkFormat VK_FORMAT_ASTC_4x4_UNORM_BLOCK = 157;
inline constexpr VkFormat VK_FORMAT_ASTC_4x4_SRGB_BLOCK = 158;
inline constexpr VkFormat VK_FORMAT_ASTC_6x6_UNORM_BLOCK = 165;
inline constexpr VkFormat VK_FORMAT_ASTC_6x6_SRGB_BLOCK = 166;
inline constexpr VkFormat VK_FORMAT_ASTC_8x8_UNORM_BLOCK = 171;
inline constexpr VkFormat VK_FORMAT_ASTC_8x8_SRGB_BLOCK = 172;
inline constexpr VkFormat VK_FORMAT_S8_UINT = 127;
inline constexpr VkFormat VK_FORMAT_D24_UNORM_S8_UINT = 129;
inline constexpr VkFormat VK_FORMAT_D32_SFLOAT_S8_UINT = 130;

// VkImageLayout
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_UNDEFINED = 0;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_GENERAL = 1;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7;
inline constexpr VkImageLayout VK_IMAGE_LAYOUT_PRESENT_SRC_KHR = 1000001002;

// VkColorSpaceKHR
inline constexpr std::uint32_t VK_COLOR_SPACE_SRGB_NONLINEAR_KHR = 0u;
inline constexpr std::uint32_t VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT = 1000104002u;
inline constexpr std::uint32_t VK_COLOR_SPACE_HDR10_ST2084_EXT = 1000104008u;

// Queue / Command / Memory / Usage / Stage / Access / Component / Blend / Filter flags
inline constexpr VkFlags VK_QUEUE_GRAPHICS_BIT = 0x00000001u;
inline constexpr VkFlags VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x00000002u;
inline constexpr VkFlags VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 0x00000001u;
inline constexpr VkFlags VK_FENCE_CREATE_SIGNALED_BIT = 0x00000001u;

inline constexpr VkFlags VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 0x00000001u;
inline constexpr VkFlags VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 0x00000002u;
inline constexpr VkFlags VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 0x00000004u;

inline constexpr VkFlags VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x00000001u;
inline constexpr VkFlags VK_BUFFER_USAGE_TRANSFER_DST_BIT = 0x00000002u;
inline constexpr VkFlags VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT = 0x00000010u;
inline constexpr VkFlags VK_BUFFER_USAGE_INDEX_BUFFER_BIT = 0x00000040u;
inline constexpr VkFlags VK_BUFFER_USAGE_VERTEX_BUFFER_BIT = 0x00000080u;

inline constexpr VkFlags VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT = 0x00000008u;
inline constexpr VkFlags VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x00000001u;
inline constexpr VkFlags VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x00000002u;
inline constexpr VkFlags VK_IMAGE_USAGE_SAMPLED_BIT = 0x00000004u;
inline constexpr VkFlags VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x00000010u;
inline constexpr VkFlags VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT = 0x00000020u;
inline constexpr VkFlags VK_IMAGE_ASPECT_COLOR_BIT = 0x00000001u;
inline constexpr VkFlags VK_IMAGE_ASPECT_DEPTH_BIT = 0x00000002u;
inline constexpr VkFlags VK_IMAGE_ASPECT_STENCIL_BIT = 0x00000004u;

inline constexpr std::uint32_t VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT = 0x00000001u;
inline constexpr std::uint32_t VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT = 0x00000080u;
inline constexpr std::uint32_t VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT = 0x00000200u;
inline constexpr std::uint32_t VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT = 0x00001000u;

inline constexpr VkFlags VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x00000001u;
inline constexpr VkFlags VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT = 0x00000100u;
inline constexpr VkFlags VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT = 0x00000200u;
inline constexpr VkFlags VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT = 0x00000400u;
inline constexpr VkFlags VK_PIPELINE_STAGE_TRANSFER_BIT = 0x00001000u;
inline constexpr VkFlags VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT = 0x00002000u;
inline constexpr VkFlags VK_PIPELINE_STAGE_VERTEX_SHADER_BIT = 0x00000008u;
inline constexpr VkFlags VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT = 0x00000080u;
inline constexpr VkFlags VK_PIPELINE_STAGE_ALL_COMMANDS_BIT = 0x00010000u;

inline constexpr VkFlags VK_ACCESS_COLOR_ATTACHMENT_READ_BIT = 0x00000080u;
inline constexpr VkFlags VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT = 0x00000100u;
inline constexpr VkFlags VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT = 0x00000200u;
inline constexpr VkFlags VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT = 0x00000400u;
inline constexpr VkFlags VK_ACCESS_TRANSFER_READ_BIT = 0x00000800u;
inline constexpr VkFlags VK_ACCESS_TRANSFER_WRITE_BIT = 0x00001000u;
inline constexpr VkFlags VK_ACCESS_SHADER_READ_BIT = 0x00000020u;

inline constexpr std::uint32_t VK_COMPONENT_SWIZZLE_IDENTITY = 0u;
inline constexpr std::uint32_t VK_COMPONENT_SWIZZLE_ONE = 2u;
inline constexpr std::uint32_t VK_COMPONENT_SWIZZLE_R = 3u;

inline constexpr VkFlags VK_SHADER_STAGE_VERTEX_BIT = 0x00000001u;
inline constexpr VkFlags VK_SHADER_STAGE_FRAGMENT_BIT = 0x00000010u;

inline constexpr std::uint32_t VK_DESCRIPTOR_TYPE_SAMPLER = 0u;
inline constexpr std::uint32_t VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE = 2u;
inline constexpr std::uint32_t VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER = 6u;

inline constexpr VkFlags VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT = 0x00000001u;

inline constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_LOAD = 0u;
inline constexpr std::uint32_t VK_ATTACHMENT_LOAD_OP_CLEAR = 1u;
inline constexpr std::uint32_t VK_ATTACHMENT_STORE_OP_STORE = 0u;

inline constexpr std::uint32_t VK_BLEND_FACTOR_ZERO = 0u;
inline constexpr std::uint32_t VK_BLEND_FACTOR_ONE = 1u;
inline constexpr std::uint32_t VK_BLEND_FACTOR_DST_COLOR = 4u;
inline constexpr std::uint32_t VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR = 3u;
inline constexpr std::uint32_t VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA = 7u;
inline constexpr std::uint32_t VK_BLEND_OP_ADD = 0u;

inline constexpr std::uint32_t VK_COMPARE_OP_NEVER = 0u;
inline constexpr std::uint32_t VK_COMPARE_OP_EQUAL = 2u;
inline constexpr std::uint32_t VK_COMPARE_OP_NOT_EQUAL = 5u;
inline constexpr std::uint32_t VK_COMPARE_OP_ALWAYS = 7u;

inline constexpr std::uint32_t VK_STENCIL_OP_KEEP = 0u;
inline constexpr std::uint32_t VK_STENCIL_OP_ZERO = 1u;
inline constexpr std::uint32_t VK_STENCIL_OP_REPLACE = 2u;
inline constexpr std::uint32_t VK_STENCIL_OP_INVERT = 5u;
inline constexpr std::uint32_t VK_STENCIL_OP_INCREMENT_AND_WRAP = 6u;
inline constexpr std::uint32_t VK_STENCIL_OP_DECREMENT_AND_WRAP = 7u;

inline constexpr std::uint32_t VK_FILTER_NEAREST = 0u;
inline constexpr std::uint32_t VK_FILTER_LINEAR = 1u;
inline constexpr std::uint32_t VK_SAMPLER_MIPMAP_MODE_NEAREST = 0u;
inline constexpr std::uint32_t VK_SAMPLER_MIPMAP_MODE_LINEAR = 1u;
inline constexpr std::uint32_t VK_SAMPLER_ADDRESS_MODE_REPEAT = 0u;
inline constexpr std::uint32_t VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT = 1u;
inline constexpr std::uint32_t VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE = 2u;

inline constexpr std::uint32_t VK_PRESENT_MODE_IMMEDIATE_KHR = 0u;
inline constexpr std::uint32_t VK_PRESENT_MODE_MAILBOX_KHR = 1u;
inline constexpr std::uint32_t VK_PRESENT_MODE_FIFO_KHR = 2u;

inline constexpr std::uint32_t VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR = 0x00000001u;
inline constexpr std::uint32_t VK_SHARING_MODE_EXCLUSIVE = 0u;

inline constexpr VkFlags VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT = 0x00000100u;
inline constexpr VkFlags VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT = 0x00001000u;
inline constexpr VkFlags VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT = 0x00000001u;
inline constexpr VkFlags VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT = 0x00000002u;
inline constexpr VkFlags VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT = 0x00000004u;

struct VkApplicationInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    const void* pNext = nullptr;
    const char* pApplicationName = nullptr;
    std::uint32_t applicationVersion = 0u;
    const char* pEngineName = nullptr;
    std::uint32_t engineVersion = 0u;
    std::uint32_t apiVersion = VK_API_VERSION_1_0;
};

struct VkInstanceCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    const VkApplicationInfo* pApplicationInfo = nullptr;
    std::uint32_t enabledLayerCount = 0u;
    const char* const* ppEnabledLayerNames = nullptr;
    std::uint32_t enabledExtensionCount = 0u;
    const char* const* ppEnabledExtensionNames = nullptr;
};

struct VkLayerProperties {
    char layerName[256]{};
    std::uint32_t specVersion = 0u;
    std::uint32_t implementationVersion = 0u;
    char description[256]{};
};

struct VkExtensionProperties {
    char extensionName[256]{};
    std::uint32_t specVersion = 0u;
};

struct VkPhysicalDeviceLimits {
    std::uint32_t maxImageDimension1D;
    std::uint32_t maxImageDimension2D;
    std::uint32_t maxImageDimension3D;
    std::uint32_t maxImageDimensionCube;
    std::uint32_t maxImageArrayLayers;
    std::uint32_t maxTexelBufferElements;
    std::uint32_t maxUniformBufferRange;
    std::uint32_t maxStorageBufferRange;
    std::uint32_t maxPushConstantsSize;
    std::uint32_t maxMemoryAllocationCount;
    std::uint32_t maxSamplerAllocationCount;
    VkDeviceSize bufferImageGranularity;
    VkDeviceSize sparseAddressSpaceSize;
    std::uint32_t maxBoundDescriptorSets;
    std::uint32_t maxPerStageDescriptorSamplers;
    std::uint32_t maxPerStageDescriptorUniformBuffers;
    std::uint32_t maxPerStageDescriptorStorageBuffers;
    std::uint32_t maxPerStageDescriptorSampledImages;
    std::uint32_t maxPerStageDescriptorStorageImages;
    std::uint32_t maxPerStageDescriptorInputAttachments;
    std::uint32_t maxPerStageResources;
    std::uint32_t maxDescriptorSetSamplers;
    std::uint32_t maxDescriptorSetUniformBuffers;
    std::uint32_t maxDescriptorSetUniformBuffersDynamic;
    std::uint32_t maxDescriptorSetStorageBuffers;
    std::uint32_t maxDescriptorSetStorageBuffersDynamic;
    std::uint32_t maxDescriptorSetSampledImages;
    std::uint32_t maxDescriptorSetStorageImages;
    std::uint32_t maxDescriptorSetInputAttachments;
    std::uint32_t maxVertexInputAttributes;
    std::uint32_t maxVertexInputBindings;
    std::uint32_t maxVertexInputAttributeOffset;
    std::uint32_t maxVertexInputBindingStride;
    std::uint32_t maxVertexOutputComponents;
    std::uint32_t maxTessellationGenerationLevel;
    std::uint32_t maxTessellationPatchSize;
    std::uint32_t maxTessellationControlPerVertexInputComponents;
    std::uint32_t maxTessellationControlPerVertexOutputComponents;
    std::uint32_t maxTessellationControlPerPatchOutputComponents;
    std::uint32_t maxTessellationControlTotalOutputComponents;
    std::uint32_t maxTessellationEvaluationInputComponents;
    std::uint32_t maxTessellationEvaluationOutputComponents;
    std::uint32_t maxGeometryShaderInvocations;
    std::uint32_t maxGeometryInputComponents;
    std::uint32_t maxGeometryOutputComponents;
    std::uint32_t maxGeometryOutputVertices;
    std::uint32_t maxGeometryTotalOutputComponents;
    std::uint32_t maxFragmentInputComponents;
    std::uint32_t maxFragmentOutputAttachments;
    std::uint32_t maxFragmentDualSrcAttachments;
    std::uint32_t maxFragmentCombinedOutputResources;
    std::uint32_t maxComputeSharedMemorySize;
    std::uint32_t maxComputeWorkGroupCount[3];
    std::uint32_t maxComputeWorkGroupInvocations;
    std::uint32_t maxComputeWorkGroupSize[3];
    std::uint32_t subPixelPrecisionBits;
    std::uint32_t subTexelPrecisionBits;
    std::uint32_t mipmapPrecisionBits;
    std::uint32_t maxDrawIndexedIndexValue;
    std::uint32_t maxDrawIndirectCount;
    float maxSamplerLodBias;
    float maxSamplerAnisotropy;
    std::uint32_t maxViewports;
    std::uint32_t maxViewportDimensions[2];
    float viewportBoundsRange[2];
    std::uint32_t viewportSubPixelBits;
    std::size_t minMemoryMapAlignment;
    VkDeviceSize minTexelBufferOffsetAlignment;
    VkDeviceSize minUniformBufferOffsetAlignment;
    VkDeviceSize minStorageBufferOffsetAlignment;
    std::int32_t minTexelOffset;
    std::uint32_t maxTexelOffset;
    std::int32_t minTexelGatherOffset;
    std::uint32_t maxTexelGatherOffset;
    float minInterpolationOffset;
    float maxInterpolationOffset;
    std::uint32_t subPixelInterpolationOffsetBits;
    std::uint32_t maxFramebufferWidth;
    std::uint32_t maxFramebufferHeight;
    std::uint32_t maxFramebufferLayers;
    VkFlags framebufferColorSampleCounts;
    VkFlags framebufferDepthSampleCounts;
    VkFlags framebufferStencilSampleCounts;
    VkFlags framebufferNoAttachmentsSampleCounts;
    std::uint32_t maxColorAttachments;
    VkFlags sampledImageColorSampleCounts;
    VkFlags sampledImageIntegerSampleCounts;
    VkFlags sampledImageDepthSampleCounts;
    VkFlags sampledImageStencilSampleCounts;
    VkFlags storageImageSampleCounts;
    std::uint32_t maxSampleMaskWords;
    VkBool32 timestampComputeAndGraphics;
    float timestampPeriod;
    std::uint32_t maxClipDistances;
    std::uint32_t maxCullDistances;
    std::uint32_t maxCombinedClipAndCullDistances;
    std::uint32_t discreteQueuePriorities;
    float pointSizeRange[2];
    float lineWidthRange[2];
    float pointSizeGranularity;
    float lineWidthGranularity;
    VkBool32 strictLines;
    VkBool32 standardSampleLocations;
    VkDeviceSize optimalBufferCopyOffsetAlignment;
    VkDeviceSize optimalBufferCopyRowPitchAlignment;
    VkDeviceSize nonCoherentAtomSize;
};

struct VkPhysicalDeviceSparseProperties {
    VkBool32 residencyStandard2DBlockShape;
    VkBool32 residencyStandard2DMultisampleBlockShape;
    VkBool32 residencyStandard3DBlockShape;
    VkBool32 residencyAlignedMipSize;
    VkBool32 residencyNonResidentStrict;
};

struct VkPhysicalDeviceProperties {
    std::uint32_t apiVersion;
    std::uint32_t driverVersion;
    std::uint32_t vendorID;
    std::uint32_t deviceID;
    std::uint32_t deviceType;
    char deviceName[256];
    std::uint8_t pipelineCacheUUID[16];
    VkPhysicalDeviceLimits limits;
    VkPhysicalDeviceSparseProperties sparseProperties;
};

struct VkPhysicalDeviceFeatures {
    VkBool32 data[55]{};
};

struct VkPhysicalDeviceFeatures2 {
    VkStructureType sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    void* pNext = nullptr;
    VkPhysicalDeviceFeatures features{};
};

struct VkPhysicalDeviceDynamicRenderingFeatures {
    VkStructureType sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
    void* pNext = nullptr;
    VkBool32 dynamicRendering = VK_FALSE;
};

struct VkMemoryType {
    VkFlags propertyFlags;
    std::uint32_t heapIndex;
};

struct VkMemoryHeap {
    VkDeviceSize size;
    VkFlags flags;
};

struct VkPhysicalDeviceMemoryProperties {
    std::uint32_t memoryTypeCount;
    VkMemoryType memoryTypes[32];
    std::uint32_t memoryHeapCount;
    VkMemoryHeap memoryHeaps[16];
};

struct VkFormatProperties {
    VkFlags linearTilingFeatures;
    VkFlags optimalTilingFeatures;
    VkFlags bufferFeatures;
};

struct VkExtent3D {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t depth = 1u;
};

struct VkExtent2D {
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
};

struct VkOffset2D {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

struct VkOffset3D {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t z = 0;
};

struct VkRect2D {
    VkOffset2D offset{};
    VkExtent2D extent{};
};

struct VkViewport {
    float x = 0.0f;
    float y = 0.0f;
    float width = 1.0f;
    float height = 1.0f;
    float minDepth = 0.0f;
    float maxDepth = 1.0f;
};

struct VkQueueFamilyProperties {
    VkFlags queueFlags;
    std::uint32_t queueCount;
    std::uint32_t timestampValidBits;
    VkExtent3D minImageTransferGranularity;
};

struct VkDeviceQueueCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t queueFamilyIndex = 0u;
    std::uint32_t queueCount = 1u;
    const float* pQueuePriorities = nullptr;
};

struct VkDeviceCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t queueCreateInfoCount = 0u;
    const VkDeviceQueueCreateInfo* pQueueCreateInfos = nullptr;
    std::uint32_t enabledLayerCount = 0u;
    const char* const* ppEnabledLayerNames = nullptr;
    std::uint32_t enabledExtensionCount = 0u;
    const char* const* ppEnabledExtensionNames = nullptr;
    const VkPhysicalDeviceFeatures* pEnabledFeatures = nullptr;
};

struct VkMemoryRequirements {
    VkDeviceSize size;
    VkDeviceSize alignment;
    std::uint32_t memoryTypeBits;
};

struct VkMemoryAllocateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    const void* pNext = nullptr;
    VkDeviceSize allocationSize = 0u;
    std::uint32_t memoryTypeIndex = 0u;
};

struct VkBufferCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkDeviceSize size = 0u;
    VkFlags usage = 0u;
    std::uint32_t sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    std::uint32_t queueFamilyIndexCount = 0u;
    const std::uint32_t* pQueueFamilyIndices = nullptr;
};

struct VkImageCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t imageType = 1u; // VK_IMAGE_TYPE_2D
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkExtent3D extent{};
    std::uint32_t mipLevels = 1u;
    std::uint32_t arrayLayers = 1u;
    std::uint32_t samples = 1u;
    std::uint32_t tiling = 0u; // VK_IMAGE_TILING_OPTIMAL
    VkFlags usage = 0u;
    std::uint32_t sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    std::uint32_t queueFamilyIndexCount = 0u;
    const std::uint32_t* pQueueFamilyIndices = nullptr;
    VkImageLayout initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
};

struct VkComponentMapping {
    std::uint32_t r = VK_COMPONENT_SWIZZLE_IDENTITY;
    std::uint32_t g = VK_COMPONENT_SWIZZLE_IDENTITY;
    std::uint32_t b = VK_COMPONENT_SWIZZLE_IDENTITY;
    std::uint32_t a = VK_COMPONENT_SWIZZLE_IDENTITY;
};

struct VkImageSubresourceRange {
    VkFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    std::uint32_t baseMipLevel = 0u;
    std::uint32_t levelCount = 1u;
    std::uint32_t baseArrayLayer = 0u;
    std::uint32_t layerCount = 1u;
};

struct VkImageSubresourceLayers {
    VkFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    std::uint32_t mipLevel = 0u;
    std::uint32_t baseArrayLayer = 0u;
    std::uint32_t layerCount = 1u;
};

struct VkImageViewCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkImage image = VK_NULL_HANDLE;
    std::uint32_t viewType = 1u; // VK_IMAGE_VIEW_TYPE_2D
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkComponentMapping components{};
    VkImageSubresourceRange subresourceRange{};
};

struct VkSamplerCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t magFilter = VK_FILTER_LINEAR;
    std::uint32_t minFilter = VK_FILTER_LINEAR;
    std::uint32_t mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    std::uint32_t addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    std::uint32_t addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    std::uint32_t addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    float mipLodBias = 0.0f;
    VkBool32 anisotropyEnable = VK_FALSE;
    float maxAnisotropy = 1.0f;
    VkBool32 compareEnable = VK_FALSE;
    std::uint32_t compareOp = 0u;
    float minLod = 0.0f;
    float maxLod = 0.0f;
    std::uint32_t borderColor = 0u;
    VkBool32 unnormalizedCoordinates = VK_FALSE;
};

struct VkShaderModuleCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::size_t codeSize = 0u;
    const std::uint32_t* pCode = nullptr;
};

struct VkDescriptorSetLayoutBinding {
    std::uint32_t binding = 0u;
    std::uint32_t descriptorType = 0u;
    std::uint32_t descriptorCount = 1u;
    VkFlags stageFlags = 0u;
    const VkSampler* pImmutableSamplers = nullptr;
};

struct VkDescriptorSetLayoutCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t bindingCount = 0u;
    const VkDescriptorSetLayoutBinding* pBindings = nullptr;
};

struct VkDescriptorPoolSize {
    std::uint32_t type = 0u;
    std::uint32_t descriptorCount = 0u;
};

struct VkDescriptorPoolCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t maxSets = 0u;
    std::uint32_t poolSizeCount = 0u;
    const VkDescriptorPoolSize* pPoolSizes = nullptr;
};

struct VkDescriptorSetAllocateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    const void* pNext = nullptr;
    VkDescriptorPool descriptorPool = VK_NULL_HANDLE;
    std::uint32_t descriptorSetCount = 0u;
    const VkDescriptorSetLayout* pSetLayouts = nullptr;
};

struct VkDescriptorImageInfo {
    VkSampler sampler = VK_NULL_HANDLE;
    VkImageView imageView = VK_NULL_HANDLE;
    VkImageLayout imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
};

struct VkDescriptorBufferInfo {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceSize offset = 0u;
    VkDeviceSize range = 0u;
};

struct VkWriteDescriptorSet {
    VkStructureType sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    const void* pNext = nullptr;
    VkDescriptorSet dstSet = VK_NULL_HANDLE;
    std::uint32_t dstBinding = 0u;
    std::uint32_t dstArrayElement = 0u;
    std::uint32_t descriptorCount = 1u;
    std::uint32_t descriptorType = 0u;
    const VkDescriptorImageInfo* pImageInfo = nullptr;
    const VkDescriptorBufferInfo* pBufferInfo = nullptr;
    const std::uint64_t* pTexelBufferView = nullptr;
};

struct VkPipelineLayoutCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t setLayoutCount = 0u;
    const VkDescriptorSetLayout* pSetLayouts = nullptr;
    std::uint32_t pushConstantRangeCount = 0u;
    const void* pPushConstantRanges = nullptr;
};

struct VkPipelineShaderStageCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkFlags stage = 0u;
    VkShaderModule module = VK_NULL_HANDLE;
    const char* pName = "main";
    const void* pSpecializationInfo = nullptr;
};

struct VkVertexInputBindingDescription {
    std::uint32_t binding = 0u;
    std::uint32_t stride = 0u;
    std::uint32_t inputRate = 0u; // 0=VERTEX, 1=INSTANCE
};

struct VkVertexInputAttributeDescription {
    std::uint32_t location = 0u;
    std::uint32_t binding = 0u;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::uint32_t offset = 0u;
};

struct VkPipelineVertexInputStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t vertexBindingDescriptionCount = 0u;
    const VkVertexInputBindingDescription* pVertexBindingDescriptions = nullptr;
    std::uint32_t vertexAttributeDescriptionCount = 0u;
    const VkVertexInputAttributeDescription* pVertexAttributeDescriptions = nullptr;
};

struct VkPipelineInputAssemblyStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t topology = 3u; // VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST
    VkBool32 primitiveRestartEnable = VK_FALSE;
};

struct VkPipelineViewportStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t viewportCount = 1u;
    const VkViewport* pViewports = nullptr;
    std::uint32_t scissorCount = 1u;
    const VkRect2D* pScissors = nullptr;
};

struct VkPipelineRasterizationStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkBool32 depthClampEnable = VK_FALSE;
    VkBool32 rasterizerDiscardEnable = VK_FALSE;
    std::uint32_t polygonMode = 0u; // FILL
    VkFlags cullMode = 0u;          // NONE
    std::uint32_t frontFace = 1u;   // CLOCKWISE
    VkBool32 depthBiasEnable = VK_FALSE;
    float depthBiasConstantFactor = 0.0f;
    float depthBiasClamp = 0.0f;
    float depthBiasSlopeFactor = 0.0f;
    float lineWidth = 1.0f;
};

struct VkPipelineMultisampleStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t rasterizationSamples = 1u;
    VkBool32 sampleShadingEnable = VK_FALSE;
    float minSampleShading = 1.0f;
    const VkSampleMask* pSampleMask = nullptr;
    VkBool32 alphaToCoverageEnable = VK_FALSE;
    VkBool32 alphaToOneEnable = VK_FALSE;
};

struct VkStencilOpState {
    std::uint32_t failOp = 0u;
    std::uint32_t passOp = 0u;
    std::uint32_t depthFailOp = 0u;
    std::uint32_t compareOp = 0u;
    std::uint32_t compareMask = 0u;
    std::uint32_t writeMask = 0u;
    std::uint32_t reference = 0u;
};

struct VkPipelineDepthStencilStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkBool32 depthTestEnable = VK_FALSE;
    VkBool32 depthWriteEnable = VK_FALSE;
    std::uint32_t depthCompareOp = 7u; // ALWAYS
    VkBool32 depthBoundsTestEnable = VK_FALSE;
    VkBool32 stencilTestEnable = VK_FALSE;
    VkStencilOpState front{};
    VkStencilOpState back{};
    float minDepthBounds = 0.0f;
    float maxDepthBounds = 1.0f;
};

struct VkPipelineColorBlendAttachmentState {
    VkBool32 blendEnable = VK_FALSE;
    std::uint32_t srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    std::uint32_t dstColorBlendFactor = VK_BLEND_FACTOR_ZERO;
    std::uint32_t colorBlendOp = VK_BLEND_OP_ADD;
    std::uint32_t srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    std::uint32_t dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
    std::uint32_t alphaBlendOp = VK_BLEND_OP_ADD;
    VkFlags colorWriteMask = 0xFu;
};

struct VkPipelineColorBlendStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkBool32 logicOpEnable = VK_FALSE;
    std::uint32_t logicOp = 0u;
    std::uint32_t attachmentCount = 0u;
    const VkPipelineColorBlendAttachmentState* pAttachments = nullptr;
    float blendConstants[4]{0.0f, 0.0f, 0.0f, 0.0f};
};

struct VkPipelineDynamicStateCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t dynamicStateCount = 0u;
    const std::uint32_t* pDynamicStates = nullptr;
};

struct VkPipelineRenderingCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    const void* pNext = nullptr;
    std::uint32_t viewMask = 0u;
    std::uint32_t colorAttachmentCount = 0u;
    const VkFormat* pColorAttachmentFormats = nullptr;
    VkFormat depthAttachmentFormat = VK_FORMAT_UNDEFINED;
    VkFormat stencilAttachmentFormat = VK_FORMAT_UNDEFINED;
};

struct VkGraphicsPipelineCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t stageCount = 0u;
    const VkPipelineShaderStageCreateInfo* pStages = nullptr;
    const VkPipelineVertexInputStateCreateInfo* pVertexInputState = nullptr;
    const VkPipelineInputAssemblyStateCreateInfo* pInputAssemblyState = nullptr;
    const void* pTessellationState = nullptr;
    const VkPipelineViewportStateCreateInfo* pViewportState = nullptr;
    const VkPipelineRasterizationStateCreateInfo* pRasterizationState = nullptr;
    const VkPipelineMultisampleStateCreateInfo* pMultisampleState = nullptr;
    const VkPipelineDepthStencilStateCreateInfo* pDepthStencilState = nullptr;
    const VkPipelineColorBlendStateCreateInfo* pColorBlendState = nullptr;
    const VkPipelineDynamicStateCreateInfo* pDynamicState = nullptr;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::uint32_t subpass = 0u;
    VkPipeline basePipelineHandle = VK_NULL_HANDLE;
    std::int32_t basePipelineIndex = -1;
};

struct VkAttachmentDescription {
    VkFlags flags = 0u;
    VkFormat format = VK_FORMAT_UNDEFINED;
    std::uint32_t samples = 1u;
    std::uint32_t loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    std::uint32_t storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    std::uint32_t stencilLoadOp = 2u;  // DONT_CARE
    std::uint32_t stencilStoreOp = 1u; // DONT_CARE
    VkImageLayout initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    VkImageLayout finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
};

struct VkAttachmentReference {
    std::uint32_t attachment = 0u;
    VkImageLayout layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
};

struct VkSubpassDescription {
    VkFlags flags = 0u;
    std::uint32_t pipelineBindPoint = 0u; // GRAPHICS
    std::uint32_t inputAttachmentCount = 0u;
    const VkAttachmentReference* pInputAttachments = nullptr;
    std::uint32_t colorAttachmentCount = 0u;
    const VkAttachmentReference* pColorAttachments = nullptr;
    const VkAttachmentReference* pResolveAttachments = nullptr;
    const VkAttachmentReference* pDepthStencilAttachment = nullptr;
    std::uint32_t preserveAttachmentCount = 0u;
    const std::uint32_t* pPreserveAttachments = nullptr;
};

struct VkSubpassDependency {
    std::uint32_t srcSubpass = 0u;
    std::uint32_t dstSubpass = 0u;
    VkFlags srcStageMask = 0u;
    VkFlags dstStageMask = 0u;
    VkFlags srcAccessMask = 0u;
    VkFlags dstAccessMask = 0u;
    VkFlags dependencyFlags = 0u;
};

struct VkRenderPassCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t attachmentCount = 0u;
    const VkAttachmentDescription* pAttachments = nullptr;
    std::uint32_t subpassCount = 0u;
    const VkSubpassDescription* pSubpasses = nullptr;
    std::uint32_t dependencyCount = 0u;
    const VkSubpassDependency* pDependencies = nullptr;
};

struct VkFramebufferCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    std::uint32_t attachmentCount = 0u;
    const VkImageView* pAttachments = nullptr;
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    std::uint32_t layers = 1u;
};

union VkClearColorValue {
    float float32[4];
    std::int32_t int32[4];
    std::uint32_t uint32[4];
};

struct VkClearDepthStencilValue {
    float depth;
    std::uint32_t stencil;
};

union VkClearValue {
    VkClearColorValue color;
    VkClearDepthStencilValue depthStencil;
};

struct VkRenderPassBeginInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    const void* pNext = nullptr;
    VkRenderPass renderPass = VK_NULL_HANDLE;
    VkFramebuffer framebuffer = VK_NULL_HANDLE;
    VkRect2D renderArea{};
    std::uint32_t clearValueCount = 0u;
    const VkClearValue* pClearValues = nullptr;
};

struct VkRenderingAttachmentInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    const void* pNext = nullptr;
    VkImageView imageView = VK_NULL_HANDLE;
    VkImageLayout imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    std::uint32_t resolveMode = 0u;
    VkImageView resolveImageView = VK_NULL_HANDLE;
    VkImageLayout resolveImageLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::uint32_t loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    std::uint32_t storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkClearValue clearValue{};
};

struct VkRenderingInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_RENDERING_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkRect2D renderArea{};
    std::uint32_t layerCount = 1u;
    std::uint32_t viewMask = 0u;
    std::uint32_t colorAttachmentCount = 0u;
    const VkRenderingAttachmentInfo* pColorAttachments = nullptr;
    const VkRenderingAttachmentInfo* pDepthAttachment = nullptr;
    const VkRenderingAttachmentInfo* pStencilAttachment = nullptr;
};

struct VkCommandPoolCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    std::uint32_t queueFamilyIndex = 0u;
};

struct VkCommandBufferAllocateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    const void* pNext = nullptr;
    VkCommandPool commandPool = VK_NULL_HANDLE;
    std::uint32_t level = 0u; // PRIMARY
    std::uint32_t commandBufferCount = 1u;
};

struct VkCommandBufferBeginInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    const void* pInheritanceInfo = nullptr;
};

struct VkFenceCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
};

struct VkSemaphoreCreateInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
};

struct VkSubmitInfo {
    VkStructureType sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    const void* pNext = nullptr;
    std::uint32_t waitSemaphoreCount = 0u;
    const VkSemaphore* pWaitSemaphores = nullptr;
    const VkFlags* pWaitDstStageMask = nullptr;
    std::uint32_t commandBufferCount = 0u;
    const VkCommandBuffer* pCommandBuffers = nullptr;
    std::uint32_t signalSemaphoreCount = 0u;
    const VkSemaphore* pSignalSemaphores = nullptr;
};

struct VkBufferCopy {
    VkDeviceSize srcOffset = 0u;
    VkDeviceSize dstOffset = 0u;
    VkDeviceSize size = 0u;
};

struct VkBufferImageCopy {
    VkDeviceSize bufferOffset = 0u;
    std::uint32_t bufferRowLength = 0u;
    std::uint32_t bufferImageHeight = 0u;
    VkImageSubresourceLayers imageSubresource{};
    VkOffset3D imageOffset{};
    VkExtent3D imageExtent{};
};

struct VkImageCopy {
    VkImageSubresourceLayers srcSubresource{};
    VkOffset3D srcOffset{};
    VkImageSubresourceLayers dstSubresource{};
    VkOffset3D dstOffset{};
    VkExtent3D extent{};
};

struct VkImageBlit {
    VkImageSubresourceLayers srcSubresource{};
    VkOffset3D srcOffsets[2]{};
    VkImageSubresourceLayers dstSubresource{};
    VkOffset3D dstOffsets[2]{};
};

struct VkImageMemoryBarrier {
    VkStructureType sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    const void* pNext = nullptr;
    VkFlags srcAccessMask = 0u;
    VkFlags dstAccessMask = 0u;
    VkImageLayout oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VkImageLayout newLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    std::uint32_t srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    std::uint32_t dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    VkImage image = VK_NULL_HANDLE;
    VkImageSubresourceRange subresourceRange{};
};

struct VkSurfaceCapabilitiesKHR {
    std::uint32_t minImageCount;
    std::uint32_t maxImageCount;
    VkExtent2D currentExtent;
    VkExtent2D minImageExtent;
    VkExtent2D maxImageExtent;
    std::uint32_t maxImageArrayLayers;
    VkFlags supportedTransforms;
    std::uint32_t currentTransform;
    VkFlags supportedCompositeAlpha;
    VkFlags supportedUsageFlags;
};

struct VkSurfaceFormatKHR {
    VkFormat format;
    std::uint32_t colorSpace;
};

struct VkWin32SurfaceCreateInfoKHR {
    VkStructureType sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    void* hinstance = nullptr;
    void* hwnd = nullptr;
};

struct VkXlibSurfaceCreateInfoKHR {
    VkStructureType sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    void* dpy = nullptr;
    unsigned long window = 0ul;
};

struct VkSwapchainCreateInfoKHR {
    VkStructureType sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkSurfaceKHR surface = VK_NULL_HANDLE;
    std::uint32_t minImageCount = 0u;
    VkFormat imageFormat = VK_FORMAT_UNDEFINED;
    std::uint32_t imageColorSpace = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D imageExtent{};
    std::uint32_t imageArrayLayers = 1u;
    VkFlags imageUsage = 0u;
    std::uint32_t imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    std::uint32_t queueFamilyIndexCount = 0u;
    const std::uint32_t* pQueueFamilyIndices = nullptr;
    std::uint32_t preTransform = 0u;
    std::uint32_t compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    std::uint32_t presentMode = VK_PRESENT_MODE_FIFO_KHR;
    VkBool32 clipped = VK_TRUE;
    VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE;
};

struct VkPresentInfoKHR {
    VkStructureType sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    const void* pNext = nullptr;
    std::uint32_t waitSemaphoreCount = 0u;
    const VkSemaphore* pWaitSemaphores = nullptr;
    std::uint32_t swapchainCount = 0u;
    const VkSwapchainKHR* pSwapchains = nullptr;
    const std::uint32_t* pImageIndices = nullptr;
    VkResult* pResults = nullptr;
};

struct VkDebugUtilsLabelEXT {
    VkStructureType sType;
    const void* pNext;
    const char* pLabelName;
    float color[4];
};

struct VkDebugUtilsObjectNameInfoEXT {
    VkStructureType sType;
    const void* pNext;
    std::uint32_t objectType;
    std::uint64_t objectHandle;
    const char* pObjectName;
};

struct VkDebugUtilsMessengerCallbackDataEXT {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    const char* pMessageIdName;
    std::int32_t messageIdNumber;
    const char* pMessage;
    std::uint32_t queueLabelCount;
    const VkDebugUtilsLabelEXT* pQueueLabels;
    std::uint32_t cmdBufLabelCount;
    const VkDebugUtilsLabelEXT* pCmdBufLabels;
    std::uint32_t objectCount;
    const VkDebugUtilsObjectNameInfoEXT* pObjects;
};

using PFN_vkDebugUtilsMessengerCallbackEXT = VkBool32 (AERO_VKAPI*)(
    VkFlags messageSeverity,
    VkFlags messageTypes,
    const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
    void* pUserData);

struct VkDebugUtilsMessengerCreateInfoEXT {
    VkStructureType sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
    const void* pNext = nullptr;
    VkFlags flags = 0u;
    VkFlags messageSeverity = 0u;
    VkFlags messageType = 0u;
    PFN_vkDebugUtilsMessengerCallbackEXT pfnUserCallback = nullptr;
    void* pUserData = nullptr;
};

// PFN typedefs
using PFN_vkVoidFunction = void (AERO_VKAPI*)(void);
using PFN_vkGetInstanceProcAddr = PFN_vkVoidFunction (AERO_VKAPI*)(VkInstance, const char*);
using PFN_vkGetDeviceProcAddr = PFN_vkVoidFunction (AERO_VKAPI*)(VkDevice, const char*);

using PFN_vkEnumerateInstanceVersion = VkResult (AERO_VKAPI*)(std::uint32_t*);
using PFN_vkEnumerateInstanceLayerProperties = VkResult (AERO_VKAPI*)(std::uint32_t*, VkLayerProperties*);
using PFN_vkEnumerateInstanceExtensionProperties = VkResult (AERO_VKAPI*)(const char*, std::uint32_t*, VkExtensionProperties*);
using PFN_vkCreateInstance = VkResult (AERO_VKAPI*)(const VkInstanceCreateInfo*, const void*, VkInstance*);
using PFN_vkDestroyInstance = void (AERO_VKAPI*)(VkInstance, const void*);

using PFN_vkEnumeratePhysicalDevices = VkResult (AERO_VKAPI*)(VkInstance, std::uint32_t*, VkPhysicalDevice*);
using PFN_vkGetPhysicalDeviceProperties = void (AERO_VKAPI*)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
using PFN_vkGetPhysicalDeviceMemoryProperties = void (AERO_VKAPI*)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
using PFN_vkGetPhysicalDeviceFormatProperties = void (AERO_VKAPI*)(VkPhysicalDevice, VkFormat, VkFormatProperties*);
using PFN_vkGetPhysicalDeviceQueueFamilyProperties = void (AERO_VKAPI*)(VkPhysicalDevice, std::uint32_t*, VkQueueFamilyProperties*);
using PFN_vkEnumerateDeviceExtensionProperties = VkResult (AERO_VKAPI*)(VkPhysicalDevice, const char*, std::uint32_t*, VkExtensionProperties*);
using PFN_vkGetPhysicalDeviceFeatures2 = void (AERO_VKAPI*)(VkPhysicalDevice, VkPhysicalDeviceFeatures2*);
using PFN_vkCreateDevice = VkResult (AERO_VKAPI*)(VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*);
using PFN_vkDestroyDevice = void (AERO_VKAPI*)(VkDevice, const void*);
using PFN_vkGetDeviceQueue = void (AERO_VKAPI*)(VkDevice, std::uint32_t, std::uint32_t, VkQueue*);
using PFN_vkDeviceWaitIdle = VkResult (AERO_VKAPI*)(VkDevice);
using PFN_vkQueueSubmit = VkResult (AERO_VKAPI*)(VkQueue, std::uint32_t, const VkSubmitInfo*, VkFence);
using PFN_vkQueueWaitIdle = VkResult (AERO_VKAPI*)(VkQueue);

using PFN_vkAllocateMemory = VkResult (AERO_VKAPI*)(VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*);
using PFN_vkFreeMemory = void (AERO_VKAPI*)(VkDevice, VkDeviceMemory, const void*);
using PFN_vkMapMemory = VkResult (AERO_VKAPI*)(VkDevice, VkDeviceMemory, VkDeviceSize, VkDeviceSize, VkFlags, void**);
using PFN_vkUnmapMemory = void (AERO_VKAPI*)(VkDevice, VkDeviceMemory);
using PFN_vkCreateBuffer = VkResult (AERO_VKAPI*)(VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*);
using PFN_vkDestroyBuffer = void (AERO_VKAPI*)(VkDevice, VkBuffer, const void*);
using PFN_vkGetBufferMemoryRequirements = void (AERO_VKAPI*)(VkDevice, VkBuffer, VkMemoryRequirements*);
using PFN_vkBindBufferMemory = VkResult (AERO_VKAPI*)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
using PFN_vkCreateImage = VkResult (AERO_VKAPI*)(VkDevice, const VkImageCreateInfo*, const void*, VkImage*);
using PFN_vkDestroyImage = void (AERO_VKAPI*)(VkDevice, VkImage, const void*);
using PFN_vkGetImageMemoryRequirements = void (AERO_VKAPI*)(VkDevice, VkImage, VkMemoryRequirements*);
using PFN_vkBindImageMemory = VkResult (AERO_VKAPI*)(VkDevice, VkImage, VkDeviceMemory, VkDeviceSize);
using PFN_vkCreateImageView = VkResult (AERO_VKAPI*)(VkDevice, const VkImageViewCreateInfo*, const void*, VkImageView*);
using PFN_vkDestroyImageView = void (AERO_VKAPI*)(VkDevice, VkImageView, const void*);
using PFN_vkCreateSampler = VkResult (AERO_VKAPI*)(VkDevice, const VkSamplerCreateInfo*, const void*, VkSampler*);
using PFN_vkDestroySampler = void (AERO_VKAPI*)(VkDevice, VkSampler, const void*);
using PFN_vkCreateShaderModule = VkResult (AERO_VKAPI*)(VkDevice, const VkShaderModuleCreateInfo*, const void*, VkShaderModule*);
using PFN_vkDestroyShaderModule = void (AERO_VKAPI*)(VkDevice, VkShaderModule, const void*);
using PFN_vkCreateDescriptorSetLayout = VkResult (AERO_VKAPI*)(VkDevice, const VkDescriptorSetLayoutCreateInfo*, const void*, VkDescriptorSetLayout*);
using PFN_vkDestroyDescriptorSetLayout = void (AERO_VKAPI*)(VkDevice, VkDescriptorSetLayout, const void*);
using PFN_vkCreateDescriptorPool = VkResult (AERO_VKAPI*)(VkDevice, const VkDescriptorPoolCreateInfo*, const void*, VkDescriptorPool*);
using PFN_vkDestroyDescriptorPool = void (AERO_VKAPI*)(VkDevice, VkDescriptorPool, const void*);
using PFN_vkResetDescriptorPool = VkResult (AERO_VKAPI*)(VkDevice, VkDescriptorPool, VkFlags);
using PFN_vkAllocateDescriptorSets = VkResult (AERO_VKAPI*)(VkDevice, const VkDescriptorSetAllocateInfo*, VkDescriptorSet*);
using PFN_vkUpdateDescriptorSets = void (AERO_VKAPI*)(VkDevice, std::uint32_t, const VkWriteDescriptorSet*, std::uint32_t, const void*);
using PFN_vkCreatePipelineLayout = VkResult (AERO_VKAPI*)(VkDevice, const VkPipelineLayoutCreateInfo*, const void*, VkPipelineLayout*);
using PFN_vkDestroyPipelineLayout = void (AERO_VKAPI*)(VkDevice, VkPipelineLayout, const void*);
using PFN_vkCreateRenderPass = VkResult (AERO_VKAPI*)(VkDevice, const VkRenderPassCreateInfo*, const void*, VkRenderPass*);
using PFN_vkDestroyRenderPass = void (AERO_VKAPI*)(VkDevice, VkRenderPass, const void*);
using PFN_vkCreateFramebuffer = VkResult (AERO_VKAPI*)(VkDevice, const VkFramebufferCreateInfo*, const void*, VkFramebuffer*);
using PFN_vkDestroyFramebuffer = void (AERO_VKAPI*)(VkDevice, VkFramebuffer, const void*);
using PFN_vkCreateGraphicsPipelines = VkResult (AERO_VKAPI*)(VkDevice, VkPipelineCache, std::uint32_t, const VkGraphicsPipelineCreateInfo*, const void*, VkPipeline*);
using PFN_vkDestroyPipeline = void (AERO_VKAPI*)(VkDevice, VkPipeline, const void*);
using PFN_vkCreateCommandPool = VkResult (AERO_VKAPI*)(VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*);
using PFN_vkDestroyCommandPool = void (AERO_VKAPI*)(VkDevice, VkCommandPool, const void*);
using PFN_vkAllocateCommandBuffers = VkResult (AERO_VKAPI*)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
using PFN_vkFreeCommandBuffers = void (AERO_VKAPI*)(VkDevice, VkCommandPool, std::uint32_t, const VkCommandBuffer*);
using PFN_vkBeginCommandBuffer = VkResult (AERO_VKAPI*)(VkCommandBuffer, const VkCommandBufferBeginInfo*);
using PFN_vkEndCommandBuffer = VkResult (AERO_VKAPI*)(VkCommandBuffer);
using PFN_vkResetCommandBuffer = VkResult (AERO_VKAPI*)(VkCommandBuffer, VkFlags);
using PFN_vkCreateFence = VkResult (AERO_VKAPI*)(VkDevice, const VkFenceCreateInfo*, const void*, VkFence*);
using PFN_vkDestroyFence = void (AERO_VKAPI*)(VkDevice, VkFence, const void*);
using PFN_vkResetFences = VkResult (AERO_VKAPI*)(VkDevice, std::uint32_t, const VkFence*);
using PFN_vkGetFenceStatus = VkResult (AERO_VKAPI*)(VkDevice, VkFence);
using PFN_vkWaitForFences = VkResult (AERO_VKAPI*)(VkDevice, std::uint32_t, const VkFence*, VkBool32, std::uint64_t);
using PFN_vkCreateSemaphore = VkResult (AERO_VKAPI*)(VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*);
using PFN_vkDestroySemaphore = void (AERO_VKAPI*)(VkDevice, VkSemaphore, const void*);

using PFN_vkCmdBindPipeline = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, VkPipeline);
using PFN_vkCmdSetViewport = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, std::uint32_t, const VkViewport*);
using PFN_vkCmdSetScissor = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, std::uint32_t, const VkRect2D*);
using PFN_vkCmdBindDescriptorSets = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, VkPipelineLayout, std::uint32_t, std::uint32_t, const VkDescriptorSet*, std::uint32_t, const std::uint32_t*);
using PFN_vkCmdBindIndexBuffer = void (AERO_VKAPI*)(VkCommandBuffer, VkBuffer, VkDeviceSize, std::uint32_t);
using PFN_vkCmdBindVertexBuffers = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, std::uint32_t, const VkBuffer*, const VkDeviceSize*);
using PFN_vkCmdDraw = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, std::uint32_t, std::uint32_t, std::uint32_t);
using PFN_vkCmdDrawIndexed = void (AERO_VKAPI*)(VkCommandBuffer, std::uint32_t, std::uint32_t, std::uint32_t, std::int32_t, std::uint32_t);
using PFN_vkCmdCopyBuffer = void (AERO_VKAPI*)(VkCommandBuffer, VkBuffer, VkBuffer, std::uint32_t, const VkBufferCopy*);
using PFN_vkCmdCopyBufferToImage = void (AERO_VKAPI*)(VkCommandBuffer, VkBuffer, VkImage, VkImageLayout, std::uint32_t, const VkBufferImageCopy*);
using PFN_vkCmdCopyImageToBuffer = void (AERO_VKAPI*)(VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, std::uint32_t, const VkBufferImageCopy*);
using PFN_vkCmdCopyImage = void (AERO_VKAPI*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, std::uint32_t, const VkImageCopy*);
using PFN_vkCmdBlitImage = void (AERO_VKAPI*)(VkCommandBuffer, VkImage, VkImageLayout, VkImage, VkImageLayout, std::uint32_t, const VkImageBlit*, std::uint32_t);
using PFN_vkCmdPipelineBarrier = void (AERO_VKAPI*)(VkCommandBuffer, VkFlags, VkFlags, VkFlags, std::uint32_t, const void*, std::uint32_t, const void*, std::uint32_t, const VkImageMemoryBarrier*);
using PFN_vkCmdBeginRenderPass = void (AERO_VKAPI*)(VkCommandBuffer, const VkRenderPassBeginInfo*, std::uint32_t);
using PFN_vkCmdEndRenderPass = void (AERO_VKAPI*)(VkCommandBuffer);
using PFN_vkCmdBeginRendering = void (AERO_VKAPI*)(VkCommandBuffer, const VkRenderingInfo*);
using PFN_vkCmdEndRendering = void (AERO_VKAPI*)(VkCommandBuffer);

// WSI & Debug Utils PFNs
using PFN_vkCreateWin32SurfaceKHR = VkResult (AERO_VKAPI*)(VkInstance, const VkWin32SurfaceCreateInfoKHR*, const void*, VkSurfaceKHR*);
using PFN_vkCreateXlibSurfaceKHR = VkResult (AERO_VKAPI*)(VkInstance, const VkXlibSurfaceCreateInfoKHR*, const void*, VkSurfaceKHR*);
using PFN_vkDestroySurfaceKHR = void (AERO_VKAPI*)(VkInstance, VkSurfaceKHR, const void*);
using PFN_vkGetPhysicalDeviceSurfaceSupportKHR = VkResult (AERO_VKAPI*)(VkPhysicalDevice, std::uint32_t, VkSurfaceKHR, VkBool32*);
using PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR = VkResult (AERO_VKAPI*)(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR*);
using PFN_vkGetPhysicalDeviceSurfaceFormatsKHR = VkResult (AERO_VKAPI*)(VkPhysicalDevice, VkSurfaceKHR, std::uint32_t*, VkSurfaceFormatKHR*);
using PFN_vkGetPhysicalDeviceSurfacePresentModesKHR = VkResult (AERO_VKAPI*)(VkPhysicalDevice, VkSurfaceKHR, std::uint32_t*, std::uint32_t*);
using PFN_vkCreateSwapchainKHR = VkResult (AERO_VKAPI*)(VkDevice, const VkSwapchainCreateInfoKHR*, const void*, VkSwapchainKHR*);
using PFN_vkDestroySwapchainKHR = void (AERO_VKAPI*)(VkDevice, VkSwapchainKHR, const void*);
using PFN_vkGetSwapchainImagesKHR = VkResult (AERO_VKAPI*)(VkDevice, VkSwapchainKHR, std::uint32_t*, VkImage*);
using PFN_vkAcquireNextImageKHR = VkResult (AERO_VKAPI*)(VkDevice, VkSwapchainKHR, std::uint64_t, VkSemaphore, VkFence, std::uint32_t*);
using PFN_vkQueuePresentKHR = VkResult (AERO_VKAPI*)(VkQueue, const VkPresentInfoKHR*);
using PFN_vkCreateDebugUtilsMessengerEXT = VkResult (AERO_VKAPI*)(VkInstance, const VkDebugUtilsMessengerCreateInfoEXT*, const void*, VkDebugUtilsMessengerEXT*);
using PFN_vkDestroyDebugUtilsMessengerEXT = void (AERO_VKAPI*)(VkInstance, VkDebugUtilsMessengerEXT, const void*);

} // namespace aero::rhi::vk
