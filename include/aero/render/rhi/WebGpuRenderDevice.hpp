#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

#include "aero/render/RenderDevice.hpp"

namespace aero {

namespace rhi::detail {
class WebGpuRhiDeviceImpl;
} // namespace rhi::detail

using AeroWGPUBool = std::uint32_t;
inline constexpr AeroWGPUBool kAeroWGPUFalse = 0u;
inline constexpr AeroWGPUBool kAeroWGPUTrue = 1u;
inline constexpr std::uint32_t kAeroWGPUArrayLayerCountUndefined = 0xFFFFFFFFu;
inline constexpr std::uint32_t kAeroWGPUMipLevelCountUndefined = 0xFFFFFFFFu;
inline constexpr std::size_t kAeroWGPUWholeSize = ~std::size_t{0u};
inline constexpr std::uint64_t kAeroWGPUWholeMapSize = ~std::uint64_t{0u};

using AeroWGPUInstance = void*;
using AeroWGPUAdapter = void*;
using AeroWGPUDevice = void*;
using AeroWGPUQueue = void*;
using AeroWGPUSurface = void*;
using AeroWGPUBuffer = void*;
using AeroWGPUTexture = void*;
using AeroWGPUTextureView = void*;
using AeroWGPUSampler = void*;
using AeroWGPUShaderModule = void*;
using AeroWGPUBindGroupLayout = void*;
using AeroWGPUPipelineLayout = void*;
using AeroWGPUBindGroup = void*;
using AeroWGPURenderPipeline = void*;
using AeroWGPUCommandEncoder = void*;
using AeroWGPURenderPassEncoder = void*;
using AeroWGPUCommandBuffer = void*;

enum class WebGpuAbiDialect : std::uint8_t {
    StandardV1 = 0,
    EmscriptenV1 = 1,
    DawnV2 = 2,
};

enum AeroWGPUTextureFormat : std::uint32_t {
    AeroWGPUTextureFormat_Undefined = 0x00000000u,
    AeroWGPUTextureFormat_R8Unorm = 0x00000001u,
    AeroWGPUTextureFormat_RGBA8Unorm = 0x00000012u,
    AeroWGPUTextureFormat_RGBA8UnormSrgb = 0x00000013u,
    AeroWGPUTextureFormat_BGRA8Unorm = 0x00000017u,
    AeroWGPUTextureFormat_BGRA8UnormSrgb = 0x00000018u,
    AeroWGPUTextureFormat_RGB10A2Unorm = 0x0000001Au,
    AeroWGPUTextureFormat_RGBA16Float = 0x00000024u,
    AeroWGPUTextureFormat_Depth24PlusStencil8 = 0x00000029u,
    AeroWGPUTextureFormat_BC1RGBAUnorm = 0x0000002Cu,
    AeroWGPUTextureFormat_BC1RGBAUnormSrgb = 0x0000002Du,
    AeroWGPUTextureFormat_BC2RGBAUnorm = 0x0000002Eu,
    AeroWGPUTextureFormat_BC2RGBAUnormSrgb = 0x0000002Fu,
    AeroWGPUTextureFormat_BC3RGBAUnorm = 0x00000030u,
    AeroWGPUTextureFormat_BC3RGBAUnormSrgb = 0x00000031u,
    AeroWGPUTextureFormat_BC4RUnorm = 0x00000032u,
    AeroWGPUTextureFormat_BC5RGUnorm = 0x00000034u,
    AeroWGPUTextureFormat_BC6HRGBUfloat = 0x00000036u,
    AeroWGPUTextureFormat_BC7RGBAUnorm = 0x00000038u,
    AeroWGPUTextureFormat_BC7RGBAUnormSrgb = 0x00000039u,
    AeroWGPUTextureFormat_ASTC4x4Unorm = 0x0000003Au,
    AeroWGPUTextureFormat_ASTC4x4UnormSrgb = 0x0000003Bu,
    AeroWGPUTextureFormat_ASTC6x6Unorm = 0x00000040u,
    AeroWGPUTextureFormat_ASTC6x6UnormSrgb = 0x00000041u,
    AeroWGPUTextureFormat_ASTC8x8Unorm = 0x00000046u,
    AeroWGPUTextureFormat_ASTC8x8UnormSrgb = 0x00000047u,
};

enum AeroWGPUBufferUsage : std::uint32_t {
    AeroWGPUBufferUsage_None = 0x00000000u,
    AeroWGPUBufferUsage_MapRead = 0x00000001u,
    AeroWGPUBufferUsage_MapWrite = 0x00000002u,
    AeroWGPUBufferUsage_CopySrc = 0x00000004u,
    AeroWGPUBufferUsage_CopyDst = 0x00000008u,
    AeroWGPUBufferUsage_Index = 0x00000010u,
    AeroWGPUBufferUsage_Vertex = 0x00000020u,
    AeroWGPUBufferUsage_Uniform = 0x00000040u,
};

enum AeroWGPUTextureUsage : std::uint32_t {
    AeroWGPUTextureUsage_None = 0x00000000u,
    AeroWGPUTextureUsage_CopySrc = 0x00000001u,
    AeroWGPUTextureUsage_CopyDst = 0x00000002u,
    AeroWGPUTextureUsage_TextureBinding = 0x00000004u,
    AeroWGPUTextureUsage_RenderAttachment = 0x00000010u,
};

enum AeroWGPUVertexStepMode : std::uint32_t {
    AeroWGPUVertexStepMode_Vertex = 0x00000000u,
    AeroWGPUVertexStepMode_Instance = 0x00000001u,
};

enum AeroWGPUVertexFormat : std::uint32_t {
    AeroWGPUVertexFormat_Float32 = 0x0000001Cu,
    AeroWGPUVertexFormat_Float32x2 = 0x0000001Du,
    AeroWGPUVertexFormat_Uint32 = 0x00000020u,
};

enum AeroWGPUIndexFormat : std::uint32_t {
    AeroWGPUIndexFormat_Uint16 = 0x00000001u,
    AeroWGPUIndexFormat_Uint32 = 0x00000002u,
};

enum AeroWGPULoadOp : std::uint32_t {
    AeroWGPULoadOp_Clear = 0x00000001u,
    AeroWGPULoadOp_Load = 0x00000002u,
};

enum AeroWGPUStoreOp : std::uint32_t {
    AeroWGPUStoreOp_Store = 0x00000001u,
    AeroWGPUStoreOp_Discard = 0x00000002u,
};

enum AeroWGPUFilterMode : std::uint32_t {
    AeroWGPUFilterMode_Nearest = 0x00000000u,
    AeroWGPUFilterMode_Linear = 0x00000001u,
};

enum AeroWGPUAddressMode : std::uint32_t {
    AeroWGPUAddressMode_Repeat = 0x00000000u,
    AeroWGPUAddressMode_MirrorRepeat = 0x00000001u,
    AeroWGPUAddressMode_ClampToEdge = 0x00000002u,
};

enum AeroWGPUBlendFactor : std::uint32_t {
    AeroWGPUBlendFactor_Zero = 0x00000000u,
    AeroWGPUBlendFactor_One = 0x00000001u,
    AeroWGPUBlendFactor_Src = 0x00000002u,
    AeroWGPUBlendFactor_OneMinusSrc = 0x00000003u,
    AeroWGPUBlendFactor_OneMinusSrcAlpha = 0x00000005u,
    AeroWGPUBlendFactor_Dst = 0x00000006u,
};

enum AeroWGPUBlendOperation : std::uint32_t {
    AeroWGPUBlendOperation_Add = 0x00000000u,
};

enum AeroWGPUShaderStage : std::uint32_t {
    AeroWGPUShaderStage_Vertex = 0x00000001u,
    AeroWGPUShaderStage_Fragment = 0x00000002u,
};

enum AeroWGPUBufferBindingType : std::uint32_t {
    AeroWGPUBufferBindingType_Undefined = 0x00000000u,
    AeroWGPUBufferBindingType_Uniform = 0x00000001u,
};

enum AeroWGPUSamplerBindingType : std::uint32_t {
    AeroWGPUSamplerBindingType_Undefined = 0x00000000u,
    AeroWGPUSamplerBindingType_Filtering = 0x00000001u,
};

enum AeroWGPUTextureSampleType : std::uint32_t {
    AeroWGPUTextureSampleType_Undefined = 0x00000000u,
    AeroWGPUTextureSampleType_Float = 0x00000001u,
};

enum AeroWGPUTextureViewDimension : std::uint32_t {
    AeroWGPUTextureViewDimension_Undefined = 0x00000000u,
    AeroWGPUTextureViewDimension_2D = 0x00000002u,
};

enum AeroWGPUSType : std::uint32_t {
    AeroWGPUSType_ShaderModuleWGSLDescriptor_V1 = 0x00000006u,
    AeroWGPUSType_ShaderSourceWGSL_V2 = 0x00000002u,
};

struct AeroWGPUChainedStruct {
    const AeroWGPUChainedStruct* next = nullptr;
    std::uint32_t sType = 0u;
};

struct AeroWGPUShaderModuleWGSLDescriptor {
    AeroWGPUChainedStruct chain{};
    const char* code = nullptr;
};

struct AeroWGPUShaderModuleDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
};

struct AeroWGPUBufferDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::uint64_t usage = 0u;
    std::uint64_t size = 0u;
    AeroWGPUBool mappedAtCreation = kAeroWGPUFalse;
};

struct AeroWGPUExtent3D {
    std::uint32_t width = 1u;
    std::uint32_t height = 1u;
    std::uint32_t depthOrArrayLayers = 1u;
};

struct AeroWGPUOrigin3D {
    std::uint32_t x = 0u;
    std::uint32_t y = 0u;
    std::uint32_t z = 0u;
};

struct AeroWGPUTextureDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::uint64_t usage = 0u;
    std::uint32_t dimension = 1u; // 2D
    AeroWGPUExtent3D size{};
    std::uint32_t format = AeroWGPUTextureFormat_RGBA8Unorm;
    std::uint32_t mipLevelCount = 1u;
    std::uint32_t sampleCount = 1u;
    std::size_t viewFormatCount = 0u;
    const std::uint32_t* viewFormats = nullptr;
};

struct AeroWGPUTextureViewDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::uint32_t format = AeroWGPUTextureFormat_Undefined;
    std::uint32_t dimension = AeroWGPUTextureViewDimension_2D;
    std::uint32_t baseMipLevel = 0u;
    std::uint32_t mipLevelCount = kAeroWGPUMipLevelCountUndefined;
    std::uint32_t baseArrayLayer = 0u;
    std::uint32_t arrayLayerCount = 1u;
    std::uint32_t aspect = 0u; // All
};

struct AeroWGPUSamplerDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::uint32_t addressModeU = AeroWGPUAddressMode_ClampToEdge;
    std::uint32_t addressModeV = AeroWGPUAddressMode_ClampToEdge;
    std::uint32_t addressModeW = AeroWGPUAddressMode_ClampToEdge;
    std::uint32_t magFilter = AeroWGPUFilterMode_Linear;
    std::uint32_t minFilter = AeroWGPUFilterMode_Linear;
    std::uint32_t mipmapFilter = AeroWGPUFilterMode_Linear;
    float lodMinClamp = 0.0f;
    float lodMaxClamp = 32.0f;
    std::uint32_t compare = 0u;
    std::uint16_t maxAnisotropy = 1u;
};

struct AeroWGPUBufferBindingLayout {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t type = AeroWGPUBufferBindingType_Undefined;
    AeroWGPUBool hasDynamicOffset = kAeroWGPUFalse;
    std::uint64_t minBindingSize = 0u;
};

struct AeroWGPUSamplerBindingLayout {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t type = AeroWGPUSamplerBindingType_Undefined;
};

struct AeroWGPUTextureBindingLayout {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t sampleType = AeroWGPUTextureSampleType_Undefined;
    std::uint32_t viewDimension = AeroWGPUTextureViewDimension_Undefined;
    AeroWGPUBool multisampled = kAeroWGPUFalse;
};

struct AeroWGPUStorageTextureBindingLayout {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t access = 0u;
    std::uint32_t format = AeroWGPUTextureFormat_Undefined;
    std::uint32_t viewDimension = AeroWGPUTextureViewDimension_Undefined;
};

struct AeroWGPUBindGroupLayoutEntry {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t binding = 0u;
    std::uint64_t visibility = 0u;
    AeroWGPUBufferBindingLayout buffer{};
    AeroWGPUSamplerBindingLayout sampler{};
    AeroWGPUTextureBindingLayout texture{};
    AeroWGPUStorageTextureBindingLayout storageTexture{};
};

struct AeroWGPUBindGroupLayoutDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::size_t entryCount = 0u;
    const AeroWGPUBindGroupLayoutEntry* entries = nullptr;
};

struct AeroWGPUPipelineLayoutDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::size_t bindGroupLayoutCount = 0u;
    const AeroWGPUBindGroupLayout* bindGroupLayouts = nullptr;
};

struct AeroWGPUBindGroupEntry {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t binding = 0u;
    AeroWGPUBuffer buffer = nullptr;
    std::uint64_t offset = 0u;
    std::uint64_t size = 0u;
    AeroWGPUSampler sampler = nullptr;
    AeroWGPUTextureView textureView = nullptr;
};

struct AeroWGPUBindGroupDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    AeroWGPUBindGroupLayout layout = nullptr;
    std::size_t entryCount = 0u;
    const AeroWGPUBindGroupEntry* entries = nullptr;
};

struct AeroWGPUVertexAttribute {
    std::uint32_t format = AeroWGPUVertexFormat_Float32x2;
    std::uint64_t offset = 0u;
    std::uint32_t shaderLocation = 0u;
};

struct AeroWGPUVertexBufferLayout {
    std::uint64_t arrayStride = 0u;
    std::uint32_t stepMode = AeroWGPUVertexStepMode_Vertex;
    std::size_t attributeCount = 0u;
    const AeroWGPUVertexAttribute* attributes = nullptr;
};

struct AeroWGPUVertexState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    AeroWGPUShaderModule module = nullptr;
    const char* entryPoint = "VSMain";
    std::size_t constantCount = 0u;
    const void* constants = nullptr;
    std::size_t bufferCount = 0u;
    const AeroWGPUVertexBufferLayout* buffers = nullptr;
};

struct AeroWGPUBlendComponent {
    std::uint32_t operation = AeroWGPUBlendOperation_Add;
    std::uint32_t srcFactor = AeroWGPUBlendFactor_One;
    std::uint32_t dstFactor = AeroWGPUBlendFactor_Zero;
};

struct AeroWGPUBlendState {
    AeroWGPUBlendComponent color{};
    AeroWGPUBlendComponent alpha{};
};

struct AeroWGPUColorTargetState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t format = AeroWGPUTextureFormat_RGBA8Unorm;
    const AeroWGPUBlendState* blend = nullptr;
    std::uint64_t writeMask = 0xFu;
};

struct AeroWGPUFragmentState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    AeroWGPUShaderModule module = nullptr;
    const char* entryPoint = "PSMain";
    std::size_t constantCount = 0u;
    const void* constants = nullptr;
    std::size_t targetCount = 0u;
    const AeroWGPUColorTargetState* targets = nullptr;
};

struct AeroWGPUPrimitiveState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t topology = 3u; // TriangleList
    std::uint32_t stripIndexFormat = 0u;
    std::uint32_t frontFace = 0u;
    std::uint32_t cullMode = 0u; // None
};

struct AeroWGPUMultisampleState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t count = 1u;
    std::uint32_t mask = 0xFFFFFFFFu;
    AeroWGPUBool alphaToCoverageEnabled = kAeroWGPUFalse;
};

enum AeroWGPUCompareFunction : std::uint32_t {
    AeroWGPUCompareFunction_Undefined = 0x00000000u,
    AeroWGPUCompareFunction_Never = 0x00000001u,
    AeroWGPUCompareFunction_Equal = 0x00000003u,
    AeroWGPUCompareFunction_NotEqual = 0x00000006u,
    AeroWGPUCompareFunction_Always = 0x00000008u,
};

enum AeroWGPUStencilOperation : std::uint32_t {
    AeroWGPUStencilOperation_Keep = 0x00000000u,
    AeroWGPUStencilOperation_Zero = 0x00000001u,
    AeroWGPUStencilOperation_Replace = 0x00000002u,
    AeroWGPUStencilOperation_Invert = 0x00000003u,
    AeroWGPUStencilOperation_IncrementWrap = 0x00000006u,
    AeroWGPUStencilOperation_DecrementWrap = 0x00000007u,
};

struct AeroWGPUStencilFaceState {
    std::uint32_t compare = AeroWGPUCompareFunction_Always;
    std::uint32_t failOp = AeroWGPUStencilOperation_Keep;
    std::uint32_t depthFailOp = AeroWGPUStencilOperation_Keep;
    std::uint32_t passOp = AeroWGPUStencilOperation_Keep;
};

struct AeroWGPUDepthStencilState {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint32_t format = AeroWGPUTextureFormat_Depth24PlusStencil8;
    AeroWGPUBool depthWriteEnabled = kAeroWGPUFalse;
    std::uint32_t depthCompare = AeroWGPUCompareFunction_Always;
    AeroWGPUStencilFaceState stencilFront{};
    AeroWGPUStencilFaceState stencilBack{};
    std::uint32_t stencilReadMask = 0xFFFFFFFFu;
    std::uint32_t stencilWriteMask = 0xFFFFFFFFu;
    std::int32_t depthBias = 0;
    float depthBiasSlopeScale = 0.0f;
    float depthBiasClamp = 0.0f;
};

struct AeroWGPURenderPassDepthStencilAttachment {
    AeroWGPUTextureView view = nullptr;
    std::uint32_t depthLoadOp = AeroWGPULoadOp_Clear;
    std::uint32_t depthStoreOp = AeroWGPUStoreOp_Discard;
    float depthClearValue = 1.0f;
    AeroWGPUBool depthReadOnly = kAeroWGPUFalse;
    std::uint32_t stencilLoadOp = AeroWGPULoadOp_Load;
    std::uint32_t stencilStoreOp = AeroWGPUStoreOp_Store;
    std::uint32_t stencilClearValue = 0u;
    AeroWGPUBool stencilReadOnly = kAeroWGPUFalse;
};

struct AeroWGPURenderPipelineDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    AeroWGPUPipelineLayout layout = nullptr;
    AeroWGPUVertexState vertex{};
    AeroWGPUPrimitiveState primitive{};
    const void* depthStencil = nullptr;
    AeroWGPUMultisampleState multisample{};
    const AeroWGPUFragmentState* fragment = nullptr;
};

struct AeroWGPUColor {
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
    double a = 0.0;
};

struct AeroWGPURenderPassColorAttachment {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    AeroWGPUTextureView view = nullptr;
    std::uint32_t depthSlice = 0xFFFFFFFFu;
    AeroWGPUTextureView resolveTarget = nullptr;
    std::uint32_t loadOp = AeroWGPULoadOp_Clear;
    std::uint32_t storeOp = AeroWGPUStoreOp_Store;
    AeroWGPUColor clearValue{};
};

struct AeroWGPURenderPassDescriptor {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    const char* label = nullptr;
    std::size_t colorAttachmentCount = 0u;
    const AeroWGPURenderPassColorAttachment* colorAttachments = nullptr;
    const void* depthStencilAttachment = nullptr;
    void* occlusionQuerySet = nullptr;
    const void* timestampWrites = nullptr;
};

struct AeroWGPUImageCopyTexture {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    AeroWGPUTexture texture = nullptr;
    std::uint32_t mipLevel = 0u;
    AeroWGPUOrigin3D origin{};
    std::uint32_t aspect = 0u;
};

struct AeroWGPUImageCopyBuffer {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    struct {
        const AeroWGPUChainedStruct* nextInChain = nullptr;
        std::uint64_t offset = 0u;
        std::uint32_t bytesPerRow = 0u;
        std::uint32_t rowsPerImage = 0u;
    } layout;
    AeroWGPUBuffer buffer = nullptr;
};

struct AeroWGPUTextureDataLayout {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    std::uint64_t offset = 0u;
    std::uint32_t bytesPerRow = 0u;
    std::uint32_t rowsPerImage = 0u;
};

struct AeroWGPUSurfaceConfiguration {
    const AeroWGPUChainedStruct* nextInChain = nullptr;
    AeroWGPUDevice device = nullptr;
    std::uint32_t format = AeroWGPUTextureFormat_BGRA8Unorm;
    std::uint64_t usage = AeroWGPUTextureUsage_RenderAttachment;
    std::size_t viewFormatCount = 0u;
    const std::uint32_t* viewFormats = nullptr;
    std::uint32_t alphaMode = 0u;
    std::uint32_t width = 1u;
    std::uint32_t height = 1u;
    std::uint32_t presentMode = 0u;
};

struct AeroWGPUSurfaceTexture {
    AeroWGPUTexture texture = nullptr;
    AeroWGPUBool suboptimal = kAeroWGPUFalse;
    std::uint32_t status = 0u;
};

struct WebGpuProcTable {
    AeroWGPUInstance (*CreateInstance)(const void* desc) = nullptr;
    void (*InstanceProcessEvents)(AeroWGPUInstance instance) = nullptr;
    void (*InstanceRelease)(AeroWGPUInstance instance) = nullptr;
    void (*AdapterRequestDevice)(
        AeroWGPUAdapter adapter,
        const void* desc,
        void (*cb)(std::uint32_t status, AeroWGPUDevice device, const char* msg, void* userData),
        void* userData) = nullptr;
    AeroWGPUQueue (*DeviceGetQueue)(AeroWGPUDevice device) = nullptr;
    void (*DeviceTick)(AeroWGPUDevice device) = nullptr;
    AeroWGPUBuffer (*DeviceCreateBuffer)(AeroWGPUDevice device, const AeroWGPUBufferDescriptor* desc) = nullptr;
    AeroWGPUTexture (*DeviceCreateTexture)(AeroWGPUDevice device, const AeroWGPUTextureDescriptor* desc) = nullptr;
    AeroWGPUSampler (*DeviceCreateSampler)(AeroWGPUDevice device, const AeroWGPUSamplerDescriptor* desc) = nullptr;
    AeroWGPUShaderModule (*DeviceCreateShaderModule)(AeroWGPUDevice device, const AeroWGPUShaderModuleDescriptor* desc) = nullptr;
    AeroWGPUBindGroupLayout (*DeviceCreateBindGroupLayout)(AeroWGPUDevice device, const AeroWGPUBindGroupLayoutDescriptor* desc) = nullptr;
    AeroWGPUPipelineLayout (*DeviceCreatePipelineLayout)(AeroWGPUDevice device, const AeroWGPUPipelineLayoutDescriptor* desc) = nullptr;
    AeroWGPUBindGroup (*DeviceCreateBindGroup)(AeroWGPUDevice device, const AeroWGPUBindGroupDescriptor* desc) = nullptr;
    AeroWGPURenderPipeline (*DeviceCreateRenderPipeline)(AeroWGPUDevice device, const AeroWGPURenderPipelineDescriptor* desc) = nullptr;
    AeroWGPUCommandEncoder (*DeviceCreateCommandEncoder)(AeroWGPUDevice device, const void* desc) = nullptr;
    void (*DeviceRelease)(AeroWGPUDevice device) = nullptr;

    void (*QueueWriteBuffer)(AeroWGPUQueue queue, AeroWGPUBuffer buffer, std::uint64_t offset, const void* data, std::size_t size) = nullptr;
    void (*QueueWriteTexture)(
        AeroWGPUQueue queue,
        const AeroWGPUImageCopyTexture* dst,
        const void* data,
        std::size_t dataSize,
        const AeroWGPUTextureDataLayout* dataLayout,
        const AeroWGPUExtent3D* writeSize) = nullptr;
    void (*QueueSubmit)(AeroWGPUQueue queue, std::size_t commandCount, const AeroWGPUCommandBuffer* commands) = nullptr;
    void (*QueueRelease)(AeroWGPUQueue queue) = nullptr;

    const void* (*BufferGetConstMappedRange)(AeroWGPUBuffer buffer, std::size_t offset, std::size_t size) = nullptr;
    void* (*BufferGetMappedRange)(AeroWGPUBuffer buffer, std::size_t offset, std::size_t size) = nullptr;
    void (*BufferMapAsync)(
        AeroWGPUBuffer buffer,
        std::uint64_t mode,
        std::size_t offset,
        std::size_t size,
        void (*cb)(std::uint32_t status, void* userData),
        void* userData) = nullptr;
    void (*BufferUnmap)(AeroWGPUBuffer buffer) = nullptr;
    void (*BufferDestroy)(AeroWGPUBuffer buffer) = nullptr;
    void (*BufferRelease)(AeroWGPUBuffer buffer) = nullptr;

    AeroWGPUTextureView (*TextureCreateView)(AeroWGPUTexture texture, const AeroWGPUTextureViewDescriptor* desc) = nullptr;
    void (*TextureDestroy)(AeroWGPUTexture texture) = nullptr;
    void (*TextureRelease)(AeroWGPUTexture texture) = nullptr;
    void (*TextureViewRelease)(AeroWGPUTextureView view) = nullptr;
    void (*SamplerRelease)(AeroWGPUSampler sampler) = nullptr;
    void (*ShaderModuleRelease)(AeroWGPUShaderModule shaderModule) = nullptr;
    void (*BindGroupLayoutRelease)(AeroWGPUBindGroupLayout layout) = nullptr;
    void (*PipelineLayoutRelease)(AeroWGPUPipelineLayout layout) = nullptr;
    void (*BindGroupRelease)(AeroWGPUBindGroup group) = nullptr;
    void (*RenderPipelineRelease)(AeroWGPURenderPipeline pipeline) = nullptr;

    AeroWGPURenderPassEncoder (*CommandEncoderBeginRenderPass)(AeroWGPUCommandEncoder encoder, const AeroWGPURenderPassDescriptor* desc) = nullptr;
    void (*CommandEncoderCopyTextureToTexture)(
        AeroWGPUCommandEncoder encoder,
        const AeroWGPUImageCopyTexture* src,
        const AeroWGPUImageCopyTexture* dst,
        const AeroWGPUExtent3D* copySize) = nullptr;
    void (*CommandEncoderCopyTextureToBuffer)(
        AeroWGPUCommandEncoder encoder,
        const AeroWGPUImageCopyTexture* src,
        const AeroWGPUImageCopyBuffer* dst,
        const AeroWGPUExtent3D* copySize) = nullptr;
    AeroWGPUCommandBuffer (*CommandEncoderFinish)(AeroWGPUCommandEncoder encoder, const void* desc) = nullptr;
    void (*CommandEncoderRelease)(AeroWGPUCommandEncoder encoder) = nullptr;

    void (*RenderPassEncoderSetPipeline)(AeroWGPURenderPassEncoder pass, AeroWGPURenderPipeline pipeline) = nullptr;
    void (*RenderPassEncoderSetBindGroup)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t groupIndex,
        AeroWGPUBindGroup group,
        std::size_t dynamicOffsetCount,
        const std::uint32_t* dynamicOffsets) = nullptr;
    void (*RenderPassEncoderSetVertexBuffer)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t slot,
        AeroWGPUBuffer buffer,
        std::uint64_t offset,
        std::uint64_t size) = nullptr;
    void (*RenderPassEncoderSetIndexBuffer)(
        AeroWGPURenderPassEncoder pass,
        AeroWGPUBuffer buffer,
        std::uint32_t format,
        std::uint64_t offset,
        std::uint64_t size) = nullptr;
    void (*RenderPassEncoderSetViewport)(
        AeroWGPURenderPassEncoder pass,
        float x,
        float y,
        float width,
        float height,
        float minDepth,
        float maxDepth) = nullptr;
    void (*RenderPassEncoderSetScissorRect)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t x,
        std::uint32_t y,
        std::uint32_t width,
        std::uint32_t height) = nullptr;
    void (*RenderPassEncoderDrawIndexed)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t indexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstIndex,
        std::int32_t baseVertex,
        std::uint32_t firstInstance) = nullptr;
    void (*RenderPassEncoderEnd)(AeroWGPURenderPassEncoder pass) = nullptr;
    void (*RenderPassEncoderRelease)(AeroWGPURenderPassEncoder pass) = nullptr;
    void (*CommandBufferRelease)(AeroWGPUCommandBuffer commandBuffer) = nullptr;

    // Optional surface methods for host swapchain
    AeroWGPUSurface (*InstanceCreateSurface)(AeroWGPUInstance instance, const void* desc) = nullptr;
    void (*SurfaceConfigure)(AeroWGPUSurface surface, const AeroWGPUSurfaceConfiguration* config) = nullptr;
    void (*SurfaceGetCurrentTexture)(AeroWGPUSurface surface, AeroWGPUSurfaceTexture* surfaceTexture) = nullptr;
    void (*SurfacePresent)(AeroWGPUSurface surface) = nullptr;
    void (*SurfaceUnconfigure)(AeroWGPUSurface surface) = nullptr;
    void (*SurfaceRelease)(AeroWGPUSurface surface) = nullptr;

    // Optional synchronous readback hook for portable test / software readback
    bool (*ReadbackTextureRgba8)(
        AeroWGPUDevice device,
        AeroWGPUTexture texture,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) = nullptr;

    // Optional non-indexed draw & stencil reference for GPU vector stencil batches
    void (*RenderPassEncoderDraw)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t vertexCount,
        std::uint32_t instanceCount,
        std::uint32_t firstVertex,
        std::uint32_t firstInstance) = nullptr;
    void (*RenderPassEncoderSetStencilReference)(
        AeroWGPURenderPassEncoder pass,
        std::uint32_t reference) = nullptr;
};

struct WebGpuRenderDeviceConfig {
    AeroWGPUDevice externalDevice = nullptr;
    AeroWGPUQueue externalQueue = nullptr;
    WebGpuAbiDialect dialect = WebGpuAbiDialect::StandardV1;
    std::uint32_t defaultSwapChainFormat = AeroWGPUTextureFormat_BGRA8Unorm;
    std::uint32_t initialQuadCapacity = 4096u;
    std::uint32_t maxTextureSize = 8192u;
    std::uint32_t uniformRingBytesPerSlot = 256u * 1024u;
    bool supportsCompressedBc = false;
    bool supportsCompressedAstc = false;
    bool saveAndRestoreState = true;
};

class WebGpuRenderDevice final : public IRenderDevice {
public:
    WebGpuRenderDevice();
    explicit WebGpuRenderDevice(const WebGpuProcTable& customProcs);
    ~WebGpuRenderDevice() override;

    WebGpuRenderDevice(const WebGpuRenderDevice&) = delete;
    WebGpuRenderDevice& operator=(const WebGpuRenderDevice&) = delete;

    void SetCustomProcTable(const WebGpuProcTable& customProcs) noexcept;
    [[nodiscard]] const WebGpuProcTable& ProcTable() const noexcept;

    bool Initialize(const WebGpuRenderDeviceConfig& config = WebGpuRenderDeviceConfig{});
    void Shutdown() noexcept;
    [[nodiscard]] bool IsInitialized() const noexcept;
    [[nodiscard]] std::string_view LastDiagnostics() const noexcept;

    [[nodiscard]] BackendKind Kind() const noexcept override { return BackendKind::WebGPU; }
    [[nodiscard]] const DeviceCaps& Caps() const noexcept override;

    void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) override;
    [[nodiscard]] std::uint64_t BeginFrameGeneration() const noexcept override;
    void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) override;
    void UnmapVertices() override;
    float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) override;
    void UnmapClipW() override;
    std::uint16_t* MapDynamicIndices(std::size_t indexCount, std::size_t& outIndexOffset) override;
    void UnmapDynamicIndices() override;
    void EndFrame() override;

    TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData = nullptr) override;
    void UpdateTextureRegion(
        TextureHandle tex,
        const RectU32& region,
        const void* data,
        std::uint32_t rowPitch) override;
    TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) override;
    void DestroyTexture(TextureHandle tex) noexcept override;

    RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) override;
    [[nodiscard]] TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept override;
    void DestroyRenderTarget(RenderTargetHandle rt) noexcept override;

    CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) override;
    void UnregisterCustomShader(CustomShaderHandle handle) noexcept override;

    void BeginOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt,
        const ClearDesc& clear) override;
    void EndOffscreenPass(
        const NativeCommandContext& ctx,
        RenderTargetHandle rt) override;
    void CopyBackdropRegion(
        const NativeCommandContext& ctx,
        TextureHandle srcSceneOrRt,
        const RectU32& srcRect,
        RenderTargetHandle dstRt) override;

    void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) override;

    void SetSaveAndRestoreState(bool enabled) noexcept override;
    [[nodiscard]] bool SaveAndRestoreState() const noexcept override;

    [[nodiscard]] bool ReadbackRenderTargetRgba8(
        RenderTargetHandle rt,
        std::uint32_t width,
        std::uint32_t height,
        std::vector<std::uint8_t>& outRgba8) const;

    [[nodiscard]] AeroWGPUDevice NativeDevice() const noexcept;
    [[nodiscard]] AeroWGPUQueue NativeQueue() const noexcept;
    [[nodiscard]] AeroWGPURenderPipeline UberPipelineHandle() const noexcept;
    [[nodiscard]] AeroWGPURenderPipeline EffectPipelineHandle() const noexcept;
    [[nodiscard]] AeroWGPURenderPipeline PlasmaPipelineHandle() const noexcept;
    [[nodiscard]] AeroWGPUBindGroupLayout UberBindGroupLayoutHandle() const noexcept;
    [[nodiscard]] AeroWGPUBindGroupLayout EffectCustomBindGroupLayoutHandle() const noexcept;
    [[nodiscard]] AeroWGPUBuffer RingVertexBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] AeroWGPUBuffer RingClipWBufferHandle(std::uint32_t slotIndex) const noexcept;
    [[nodiscard]] std::size_t PipelineCacheSize() const noexcept;
    [[nodiscard]] std::size_t BindGroupCreateCount() const noexcept;
    [[nodiscard]] std::size_t RingGrowthCount() const noexcept;
    [[nodiscard]] std::uint32_t ActiveFrameSlot() const noexcept;
    [[nodiscard]] std::size_t DrawBatchCount() const noexcept;

private:
    std::unique_ptr<rhi::detail::WebGpuRhiDeviceImpl> impl_;
};

} // namespace aero
