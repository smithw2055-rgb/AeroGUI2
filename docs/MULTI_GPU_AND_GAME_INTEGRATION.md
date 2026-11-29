# AeroGUI2 多 GPU 统一渲染层与游戏引擎集成架构规划

本规划基于对 [ARCHITECTURE_DESIGN.md](ARCHITECTURE_DESIGN.md)、配套游戏运行时 `Realscript-Gamepack` 以及旧版 `NsRender` 参考渲染层的源码调研与架构对齐制定，确立同时覆盖 **独立跨平台应用** 与 **现代游戏引擎（HUD / Menu / 3D 世界空间 UI）** 的统一架构基线。

> [!IMPORTANT]
> **命名与编译红线**：C++ 接口统一置于 `namespace aero` 下，**不加冗余 `Aero` 前缀**（如 `IRenderDevice`、`IView`、`IRenderer`、`ITextureProvider`、`IStreamProvider`、`IAudioProvider`、`IAllocator`）；仅面向跨语言导出的纯 C99 ABI（`include/aero/c_api.h`）使用 `aero_` 前缀。运行时核心全线保持 **C++17、零 RTTI（`/GR-` / `-fno-rtti`）、零第三方重型库依赖、零运行时着色器编译器依赖**。

---

## 1. 总体分层与 CMake 目标拓扑演进

在保留现有微内核优势的基础上，将窗口系统、SwapChain 上下文、渲染设备（RHI）与游戏引擎桥接彻底解耦（对齐 `Noesis` 核心库与 `NoesisApp` 宿主库的双层拆分）：

```mermaid
flowchart TB
    subgraph GameAndApp["上层宿主与业务接入"]
        StandaloneApp["独立桌面/移动/Web 应用 (aerogui_app_runtime)"]
        GamePackEngine["RealScript 游戏引擎 (自研 / RTS / Rollback)"]
        ThirdPartyEngine["第三方商业/自研引擎 (UE5 / Unity / Godot / Rust)"]
    end

    subgraph Bridges["宿主适配层 (按需链接)"]
        HostApp["aerogui_host (IDisplaySurface + IRenderContext)"]
        GPBridge["aerogui_gamepack_bridge (simHeap 双堆直连 + ECS + Mod)"]
        CApi["aerogui_c_api (纯 C99 稳定 ABI 导出层)"]
    end

    subgraph CoreSDK["AeroGUI2 无窗口核心运行时 (/GR- 零窗口依赖)"]
        ViewCore["aerogui_visual (IView + VisualWorld + XYFocus + InputRouter)"]
        RenderCore["aerogui_render (IRenderer + IRenderDevice + RenderFramePacket)"]
        Foundation["aerogui_foundation (IStream/ITexture/IAudioProvider + ExecutionDomainContext)"]
    end

    subgraph Backends["官方内置 RHI 后端插件 (aerogui_rhi_*)"]
        B_D3D11["D3D11"]
        B_D3D12["D3D12"]
        B_VK["Vulkan"]
        B_MTL["Metal"]
        B_GL["OpenGL 3.3 / GLES3"]
        B_WGL["WebGL2"]
        B_WGPU["WebGPU"]
        B_SW["Software"]
    end

    StandaloneApp --> HostApp
    HostApp --> ViewCore
    HostApp --> Backends

    GamePackEngine --> GPBridge
    GPBridge --> ViewCore
    GamePackEngine --> Backends

    ThirdPartyEngine --> CApi
    CApi --> ViewCore
    ThirdPartyEngine --> RenderCore

    ViewCore --> RenderCore
    RenderCore --> Foundation
    Backends --> RenderCore
```

### 核心 CMake 目标拆分规划

| CMake Target | 职责边界 | 外部依赖 |
| :--- | :--- | :--- |
| `AeroGUI::Foundation` | 几何、句柄池、`ExecutionDomainContext`、顶层 `IAllocator` / `IStreamProvider` / `IAudioProvider` 接口 | `RealScript::SlimRuntime` |
| `AeroGUI::Render` | 图集、`PagedRenderTree`、`RenderFramePacket` 快照、`IRenderDevice` / `ITextureProvider` 抽象接口、内置离线预编译 Shader 包与 `Software` 后端 | `AeroGUI::Foundation` |
| `AeroGUI::RhiD3D11` / `D3D12` / `Vulkan` / `Metal` / `GL` / `WebGPU` | 各图形 API 的零第三方依赖 `IRenderDevice` 实现（按平台宏与 CMake 选项按需编译静态库或插件 DLL） | 仅系统图形头文件或动态加载函数表 |
| `AeroGUI::Visual` | **无窗口核心入口**：封装多实例 `IView`、`VisualWorld`、多指/手柄 `VisualInputRouter`、`Track-B` 锚点绑定 | `AeroGUI::Render` |
| `AeroGUI::C_API` | 零 STL 污染的纯 C99 导出层（供 Unity C# P/Invoke、Godot GDExtension、Rust FFI、UE5 模块调用） | `AeroGUI::Visual` |
| `AeroGUI::GamePackBridge` | **可选一级桥接目标**：对接 `Realscript-Gamepack` 的 `RealScript::GameRuntime` | `AeroGUI::Visual` + `RealScript::GameRuntime` |
| `AeroGUI::Host` | **仅独立 App 使用**：拆分 `IDisplaySurface`（窗口/IME/DPI/0% CPU 休眠）+ `IRenderContext`（各后端 SwapChain 创建与翻转） | `AeroGUI::Visual` + 平台选定 `AeroGUI::Rhi*` |

---

## 2. 极简 UI 专用 RHI（`aero::IRenderDevice`）核心设计

AeroGUI2 全部 9 类解析 SDF/MTSDF 图元已收敛到 **单一 24B `AeroVertex` 顶点流 + 可选 `float clipW` 3D 透视流**（见 [PagedRenderTree.hpp](../include/aero/render/PagedRenderTree.hpp)），无需维护传统的数十套路径细分管线与多套顶点格式，使得 `IRenderDevice` 极度精简，极易在 7 大硬件后端与第三方游戏引擎内部实现。

### 2.1 统一设备能力与跨 API 坐标/裁剪语义 (`DeviceCaps`)

各后端通过 `DeviceCaps` 声明底层差异，由上层矩阵与 Shader 常量自动抹平，业务层统一采用 **左上角原点逻辑像素坐标系**：

| 后端 | NDC Y 轴方向 | NDC Z 深度范围 | 纹理原点 | 默认独立 App 平台归属 |
| :--- | :--- | :--- | :--- | :--- |
| **D3D11** | 向上 (`+1` Top) | `[0, 1]` | 左上角 | **Windows 默认首选**（DXGI 1.4 Flip Model，冷启动最快、基础显存最低） |
| **D3D12** | 向上 (`+1` Top) | `[0, 1]` | 左上角 | Windows 高性能游戏宿主 / `--backend d3d12` |
| **Vulkan** | 向下 (`-1` Top) 或 Viewport Flip | `[0, 1]` | 左上角 | **Linux / Android 默认首选**，跨平台现代引擎 |
| **Metal** | 向上 (`+1` Top) | `[0, 1]` | 左上角 | **macOS / iOS 默认首选**（`CAMetalLayer`） |
| **WebGPU** | 向上 (`+1` Top) | `[0, 1]` | 左上角 | Web 现代高吞吐可选后端 / Wasm 原生演进 |
| **WebGL2** | 向上 (`+1` Top) | `[-1, 1]` | 左下角 | **Web (Emscripten) 默认首选**（浏览器覆盖率 >98%） |
| **OpenGL 3.3 / GLES3** | 向上 (`+1` Top) | `[-1, 1]` | 左下角 | Linux 旧驱动回退 / 存量 GL 引擎接入 |
| **Software** | CPU 光栅 | N/A | 左上角 | Headless CI 黄金帧比对 / 无 GPU 终极兜底 |

### 2.2 64 位类型安全原生句柄（替代现有 `uint32_t externalGpuHandle`）

重构 [ImageAtlas.hpp](../include/aero/render/ImageAtlas.hpp) 中的 32 位句柄限制，引入 64 位标签结构以承载显式 API 指针与描述符：

```cpp
namespace aero {

enum class BackendKind : std::uint8_t {
    Software = 0, OpenGL, WebGL2, WebGPU, D3D11, D3D12, Vulkan, Metal, CustomEngine
};

struct NativeCommandContext {
    BackendKind backend = BackendKind::Software;
    void* commandList = nullptr;      // ID3D11DeviceContext* / ID3D12GraphicsCommandList* / VkCommandBuffer / id<MTLRenderCommandEncoder>
    void* extraContext = nullptr;     // VkCommandBuffer 关联的 FrameIndex / MTLCommandBuffer 等
    std::uint32_t frameInFlight = 0;  // 0 .. (kMaxFramesInFlight - 1)
};

struct NativeTextureHandle {
    BackendKind backend = BackendKind::Software;
    std::uintptr_t primary = 0;       // GLuint / ID3D11ShaderResourceView* / ID3D12Resource* / VkImageView / id<MTLTexture> / WGPUTextureView
    std::uint64_t descriptor = 0;     // D3D12_GPU_DESCRIPTOR_HANDLE.ptr / VkImageLayout / WebGL 对象表索引
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    bool isSrgb = false;
    bool isPremultiplied = true;
    bool flipY = false;
};

} // namespace aero
```

### 2.3 `IRenderDevice` 核心接口契约

```cpp
namespace aero {

class IRenderDevice {
public:
    virtual ~IRenderDevice() = default;

    [[nodiscard]] virtual BackendKind Kind() const noexcept = 0;
    [[nodiscard]] virtual const DeviceCaps& Caps() const noexcept = 0;

    // 1. 帧生命周期与 N-Frame (默认 3 帧) 紧凑瞬态环形缓冲映射
    virtual void BeginFrame(std::uint64_t frameNumber, std::uint32_t frameInFlightIndex) = 0;
    virtual void* MapVertices(std::size_t byteCount, std::size_t& outByteOffset) = 0;
    virtual void UnmapVertices() = 0;
    virtual float* MapClipW(std::size_t floatCount, std::size_t& outFloatOffset) = 0;
    virtual void UnmapClipW() = 0;
    virtual void EndFrame() = 0;

    // 2. 纹理与离屏 RenderTarget 资源管理 (支持 RGBA8_UNORM, RGBA8_SRGB, R8_UNORM, RGBA16F, BC1-BC7, ASTC)
    virtual TextureHandle CreateTexture(const TextureDesc& desc, const void* initialData = nullptr) = 0;
    virtual void UpdateTextureRegion(TextureHandle tex, const RectU32& region, const void* data, std::uint32_t rowPitch) = 0;
    virtual TextureHandle WrapExternalTexture(const NativeTextureHandle& externalTex) = 0;
    virtual void DestroyTexture(TextureHandle tex) noexcept = 0;

    virtual RenderTargetHandle CreateRenderTarget(const RenderTargetDesc& desc) = 0;
    virtual TextureHandle GetRenderTargetTexture(RenderTargetHandle rt) const noexcept = 0;
    virtual void DestroyRenderTarget(RenderTargetHandle rt) noexcept = 0;

    // 3. 自定义像素着色器扩展槽位 (离线 .ashader 字节码包 或 引擎原生 PSO 句柄)
    virtual CustomShaderHandle RegisterCustomShader(const CustomShaderPackage& pkg) = 0;
    virtual void UnregisterCustomShader(CustomShaderHandle handle) noexcept = 0;

    // 4. 两阶段渲染录制入口 (严禁在主 Pass 内中途切换 RenderTarget)
    virtual void BeginOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle rt, const ClearDesc& clear) = 0;
    virtual void EndOffscreenPass(const NativeCommandContext& ctx, RenderTargetHandle rt) = 0;
    virtual void CopyBackdropRegion(const NativeCommandContext& ctx, TextureHandle srcSceneOrRt, const RectU32& srcRect, RenderTargetHandle dstRt) = 0;

    virtual void DrawBatch(const NativeCommandContext& ctx, const RenderBatchCommand& cmd) = 0;
};

} // namespace aero
```

> [!TIP]
> **有状态 API 现场保护**：在 `OpenGL`、`WebGL2` 与 `D3D11` 后端中，`IRenderDevice` 提供可选 `saveAndRestoreState = true` 开关，在主 Pass 前后仅备份/还原被 AeroGUI 触碰的少量状态槽（Blend、Scissor、Viewport、VAO/InputLayout、Slot 0/1 SRV），避免污染宿主游戏引擎后续渲染。在 `D3D12` 与 `Vulkan` 中，默认维护内部 Ring Descriptor Heap，同时开放可选描述符分配回调以接入引擎全局 Bindless Heap。

---

## 3. 逻辑/渲染线程解耦与 GPU 顶点流式内存模型

针对现代游戏引擎普遍采用的 **Game Thread + Render Thread 双线程流水线** 及 **2~3 Frames-in-Flight** 硬件并发，演进现有 [ZeroCopyGpuStream.cpp](../src/render/ZeroCopyGpuStream.cpp) 与 [GpuBackend.cpp](../src/render/GpuBackend.cpp)：

1. **CPU 侧保留 `PagedRenderTree` 4KB 增量缓存**：
   - 未脏控件子树跳过 Layout、双向文本塑形（Bidi Shaping）与 SDF 顶点编码，CPU 侧热点开销维持微秒级。
2. **线程边界生成自包含 `RenderFramePacket` 快照**：
   - 逻辑线程在 `IView::Update(dt)` 末尾提取图集增量（`AtlasDeltaUpload`）、离屏特效任务图（`OffscreenPassNode`）与合并后的绘制批次，生成**零脚本堆指针、零可变引用**的只读帧包移交渲染线程，彻底消除跨线程锁竞争。
3. **GPU 侧采用全局共享 `N-Frame Compact Upload Ring`（废除页尾补零与 Pass 前 `CopyBuffer` 屏障）**：
   - 渲染线程通过 `IRenderDevice::MapVertices` 将活跃批次顶点**紧密顺序拼接**写入当前在飞帧（`frameIdx % 3`）的持久映射上传环（D3D12 `UPLOAD` / Vulkan `HOST_VISIBLE | HOST_COHERENT` / Metal `MTLStorageModeShared` / D3D11 `MAP_WRITE_NO_OVERWRITE`）。
   - **收益**：彻底移除未满页补零逻辑，允许跨不相邻页合并同状态 DrawCall，消除 Vulkan / D3D12 RenderPass 前强制 `CopyBuffer + BufferMemoryBarrier` 造成的 GPU 管线气泡，且单个 `IRenderDevice` 环形缓冲可供任意数量的 `IView` 共享。

---

## 4. 跨后端离线 Shader 管线、自定义 Shader 与色彩/HDR 架构

### 4.1 单一权威源码 + 构建期离线烘焙（AOT Shader Baking）
- **源码收敛**：将主 `UberShader` 与 `EffectShader` 统一维护为一份权威 **HLSL SM6 / Slang 源码**（取代手工同步多份 GLSL/WGSL 字符串的做法）。
- **构建期离线编译工具（`aero-shader-baker`）**：在构建阶段离线产出 7 套目标产物并嵌入 C++ 常量数组头文件（或 `.ashader` 资源包）：
  - **D3D11**：`DXBC` (`vs_5_0` / `ps_5_0`)
  - **D3D12**：`DXIL` (`vs_6_0` / `ps_6_0`)
  - **Vulkan**：`SPIR-V`
  - **Metal**：`MSL` 源码及可选预编译 `.metallib`
  - **OpenGL 3.3 / WebGL2 / WebGPU**：交叉生成的干净 `GLSL 330 core`、`GLSL ES 300`、`WGSL`
- **运行时零编译器负担**：发行版二进制不链接 `d3dcompiler_47.dll`、`dxcompiler.dll`、`shaderc` 或 `spirv-cross`，满足主机、iOS 与 Web 极速冷启动要求。

### 4.2 可扩展 Custom Pixel Shader（含 `PlasmaBrush` GPU 化）
- 定义统一的自定义像素着色器入口签名：`float4 CustomBrushMain(AeroPixelInput pin, cbuffer UserParams : register(b1))`（支持最多 128 字节用户自定义动画 Uniform 块 + 2 张自定义纹理槽）。
- 支持两种接入路径：
  1. **AeroGUI 工具链打包**：通过 `aero-compiler` 编译为多后端 `.ashader` 二进制包，在 XAML / RealScript 中直接声明并绑定 Storyboard 动画属性（将 [Samples/BrushShaders](../Samples/BrushShaders/Data/MainPage.xaml) 中的 CPU 纹理合成 `PlasmaBrush` 升级为纯 GPU 着色器）。
  2. **游戏引擎原生材质注入**：允许引擎将自身编译好的原生 PSO / Shader 句柄注册为 `CustomShaderHandle`，供 HUD 实现全息故障、能量护盾流光、消融转场等特效。

### 4.3 两阶段离屏管线与纯 GPU 毛玻璃（`BackdropBlur`）
- **两阶段严格分离**：
  ```mermaid
  sequenceDiagram
      participant GT as 游戏逻辑线程 (Game Thread)
      participant RT as 渲染线程 (Render Thread)
      participant Dev as aero::IRenderDevice
      participant GPU as 引擎 CommandList / RenderGraph

      GT->>GT: Gameplay Tick + IView::Update(dt)
      GT-->>RT: 提交无锁 RenderFramePacket 快照
      RT->>Dev: BeginFrame(frameNo, frameInFlight)
      opt NeedsOffscreen() == true (含 Blur / DropShadow / VisualBrush / BackdropBlur)
          RT->>Dev: RenderOffscreen(cmdCtx, optExternalSceneColorTex)
          Dev->>GPU: 录制局部 1/2~1/8 Kawase/高斯金字塔 Pass + 转换至 SRV 状态
      end
      Note over RT,GPU: 游戏引擎开启主 UI RenderPass (或绑定 3D 世界空间离屏 RT)
      RT->>Dev: RenderMainPass(cmdCtx, targetRenderTargetDesc)
      Dev->>GPU: 零切 Pass 纯写入 DrawIndexed 批次
      RT->>Dev: EndFrame()
  ```
- **彻底废除 `glReadPixels`**：
  - **游戏引擎模式**：引擎在调用 `RenderOffscreen` 时可选传入 `SceneColor` 纹理句柄（或引擎现成 Post-Process 降采样 Mip 纹理），AeroGUI 仅针对毛玻璃控件包围盒执行 GPU 降采样与模糊；若引擎未传入背景纹理，自动优雅降级为高质感半透明染色磨砂面板，绝不回读阻塞流水线。
  - **独立 App 模式**：由 `IRenderContext` 通过 GPU 内部 `CopyBackdropRegion` 截取当前后备缓冲局部矩形送入金字塔模糊管线。

### 4.4 色彩空间与 HDR Paper-White 管线
- **纹理视图精确分流**：彩色位图图集（`ImageAtlas`）在色彩空间为 Linear/HDR 时创建 `_SRGB` 采样视图（硬件自动 sRGB→Linear）；而 **SDF 字库、MTSDF 矢量图集与 Alpha 遮罩图集强制保持 `RGBA8_UNORM` / `R8_UNORM` 线性采样**，杜绝线性管线下文字笔画变细或发虚。
- **4 种目标输出编码**：`OutputColorEncoding` 支持 `GammaSRGB`（独立 App 默认，对齐 Web/WPF 混合观感）、`LinearSRGB`（对接 UE5/Unity `_SRGB` RT）、`HdrScRgb`（`RGBA16_FLOAT` 线性扩展，乘以 `paperWhiteNits / 80.0`）与 `HdrPq10`（`RGB10A2_UNORM` ST.2084 PQ 编码）。

---

## 5. 游戏引擎深度集成架构（`AeroGUI2` × `Realscript-Gamepack` × 第三方引擎）

### 5.1 多实例 `aero::IView` 架构
将目前强耦合了桌面窗口与单实例的 [AeroAppHost](../include/aero/app/AeroAppHost.hpp) 核心能力下沉提取为轻量级、无窗口的 **`aero::IView`**（每个游戏可同时实例化多个 `IView` 并共享同一个 `IRenderDevice` 与全局 `UIResourceStore`）：
- **全屏主 HUD `IView`**：无模糊帧 `NeedsOffscreen() == false`，零全屏 RT 开销直接画入游戏主屏 Pass；
- **全屏菜单/背包 `IView`**：按需挂起/激活，暂停时接管手柄/鼠键焦点并开启背景毛玻璃；
- **3D 世界空间（Diegetic UI）`IView`**：绑定独立离屏 `RenderTargetHandle`，输出纹理直接作为游戏内头盔曲面屏、枪械全息瞄具、场景电脑终端的材质贴图。

### 5.2 与 `Realscript-Gamepack` 的一级原生融合（`AeroGUI::GamePackBridge`）
利用 [AeroExecutionDomains.hpp](../include/aero/runtime/AeroExecutionDomains.hpp) 已有的 `(simHeap, uiHeap)` 双堆隔离设计，与 `Realscript-Gamepack` 无缝咬合：
1. **零封送跨堆只读绑定 + 确定性 Rollback 保护**：
   - `GamePackBridge` 将 `ExecutionDomainContext::simHeap` 直接指向 `GamePack` 的 `SceneScriptRuntime` 托管堆，UI 控件与表现层状态机独立驻留在 `uiHeap`。
   - XAML `{Binding}` 与 UI RealScript 通过 `readCrossHeapFieldFast` 直接零拷贝读取 `GamePack` 中标记 `[SimState]` 的实体/组件属性；而 `GamePack` 执行 `captureRollbackFrame`（`RSGS` 快照与状态哈希）时仅扫描 `simHeap`，**UI 悬停动画、弹窗开关、本地化字符串拼接对确定性帧同步/回滚产生 0 字节污染**。
2. **确定性指令回流**：
   - UI 事件处理器调用 `[SimCommand]` 方法或发送动作信号时，由拦截器自动转换为 `GameplayHost::publish` / `enqueueDirect` 消息，严格在下一个确定性 `GameTick` 边界消费。
3. **共享 ECS 3D 空间锚点快路径（`Track-B`）**：
   - 游戏 C++ 摄像机系统批量计算 `WorldToScreen` 投影数组，同时对接 `GamePack` 的 `bindEcsRawColumnAuto` 与 AeroGUI 的 `VisualWorld::BindEcsColumn`，每帧以 **0 脚本堆分配、0 GC 压力** 驱动同屏上百个怪物头顶血条、伤害飘字与小地图图标。
4. **资产、Mod 与热重载协同**：
   - 桥接 `GamePack` 的 `ResourceRegistry`（支持 `AssetGuid` 引用 UI 贴图/预编译 `.arbc`）、`AbiContractManifest` 预检、允许通过 `ModHost` 在受限 `uiHeap` 内安全加载玩家自定义 HUD 插件，并联动 `SceneScriptRuntime::hotReload` 实现玩法脚本与 UI 界面同步热更新。

### 5.3 面向非 GamePack 引擎（UE5 / Unity / Godot / Rust）的接入模式
- **RealScript 表现层自治**：所有 UI ViewModel、列表筛选、文本格式化与交互动画全部保留在 RealScript（`.arbc` 字节码或 C++17 AOT）内闭环开发，可在独立 `aero-viewer` 中用 Mock 数据秒级热重载预览，彻底告别“改个 UI 绑定的字段要重编整个游戏引擎”的痛点。
- **轻量二进制总线（`UiDataBus`）与 C99 ABI**：第三方引擎无需反射自身对象树，仅通过 `include/aero/c_api.h` 或 `RealScript::BindGen`（`rsbind`）按强类型槽位 ID 推送原始游戏状态结构体与接收 UI 事件回调。

### 5.4 游戏级输入穿透、手柄 `XYFocus` 与多指触控
升级 [VisualInputRouter.hpp](../include/aero/visual/VisualInputRouter.hpp)：
- **同步消费判定**：`InjectPointerDown/Move/Up/Wheel` 与 `InjectKey` 立即返回 `InputDispatchResult { bool consumed; CursorKind cursor; }`，并暴露 `WantsMouseCapture()` 与 `HasTextInputFocus()`（点击 HUD 空白透明处自动返回 `consumed = false` 穿透给 3D 开火/转视角；聊天输入框激活时自动拦截 `WASD`）。
- **原生手柄导航**：扩展 `GamepadButton` 枚举（`Accept`、`Cancel`、`Menu`、`View`、`DPad*`、`LeftShoulder/RightShoulder`、`LeftTrigger/RightTrigger`）与摇杆轴输入；在 `VisualInputRouter` 内置基于包围盒朝向与投影距离权重的 **2D 空间焦点寻路算法（`XYFocus`）**（同时支持 XAML 显式指定 `XYFocusUp/Down/Left/Right` 覆盖）及右摇杆驱动当前 `ScrollViewer` 平滑滚动。
- **多点触控与 3D 射线 UV 投射**：`NativeInputEvent` 增加 `uint32_t pointerId`（维护最多 10 指独立 Hover/Capture 状态，支持手游左手虚拟摇杆拖拽同时右手点击技能按钮），并提供 `IView::InjectWorldRayUv(float u, float v, ...)` 供 3D 场景内交互屏幕直接映射物理射线命中点。

### 5.5 宿主 Provider 接口族（`namespace aero`，无冗余前缀）
对齐商业引擎打包与中间件生态，在 `Foundation` / `Render` 层定义可插拔接口（未注册时自动回退内置默认实现）：
- **`IStreamProvider`**：按虚拟路径/URI 打开只读字节流（对接 UE5 `FPakPlatformFile`、Unity `StreamingAssets`/Addressables、Godot `PCK`、自研加密 VFS，加载 `.arbc`、`.ttf`、`.ashader`）。
- **`ITextureProvider`**：查询图像尺寸/Mip 信息并直接返回引擎已加载的原生 GPU 纹理句柄 `NativeTextureHandle`（原生直通引擎管理的 **BC1~BC7 / ASTC 硬件压缩贴图**，省去 CPU PNG 解码与 75% 显存占用；对未接管的普通图标仍回退内置 `ImageDecoders` 拼入 Skyline 动态图集）。
- **`IFontProvider`**：按字体族名/字重流式提供字体字节块或复刻系统回退字体流。
- **`IAudioProvider`**：将 XAML 触发音效（如 `PlaySoundAction`）路由至 **Wwise / FMOD / 引擎混音器**（独立 App 默认由内置平台音频实现）。
- **`IAllocator`**：支持全局注入 `Alloc(size, alignment)` / `Realloc` / `Free`，纳入游戏引擎内存分析器（如 Unreal Insights / MemoryProfiler）统一监控。

---

## 6. 独立应用宿主（`aerogui_host`）重构方案

将现有 [NativeWindowHost.cpp](../src/host/NativeWindowHost.cpp) 拆解为正交的两层：
1. **`IDisplaySurface`（纯平台窗口与事件休眠层）**：
   - 实现 `Win32Display`、`X11Display`（预留 `WaylandDisplay`）、`CocoaDisplay` / `UIKitDisplay`、`AndroidDisplay`、`EmscriptenDisplay`、`HeadlessDisplay`。
   - 完整保留现有 **0% CPU 空闲休眠机制**（`MsgWaitForMultipleObjects` / 自管道 `poll()` / 按需 `rAF`）、Per-Monitor DPI v2、原生 IME 光标跟随与剪贴板。
2. **`IRenderContext`（SwapChain 与设备桥接层）**：
   - 负责从 `IDisplaySurface` 的原生窗口句柄创建 SwapChain（如 Windows `IDXGISwapChain3` Flip Discard + 可选 DirectComposition 透明异形窗口、`VkSwapchainKHR`、`CAMetalLayer`、WGL/EGL、WebGL2/WebGPU Canvas Context），管理帧同步 Fence，并实例化对应的 `IRenderDevice`。
   - `aero-viewer` 与 `aero-sample-launcher` 新增命令行参数 `--backend auto|d3d11|d3d12|vk|mtl|gl|webgl2|wgpu|sw`，便于在同一台开发机上一键切换任意后端做像素级回归对比。

---

## 7. 分阶段实施路线图（Roadmap）

> [!NOTE]
> 每一阶段均以现有 `ctest` 测试套件与 24 个内置 `Samples`（含 `Gallery`、`Menu3D`、`BackgroundBlur`、`BrushShaders`、`Inventory`、`CustomRender`）的 Headless / GPU 黄金帧像素一致性作为准出红线。

| 阶段 | 核心交付目标 | 关键验证里程碑 |
| :--- | :--- | :--- |
| **Phase 1：RHI 底座、离线 Shader 管线与 `IView` 解耦** | 1. 落地 `IRenderDevice`、64 位 `NativeTextureHandle`、Provider 接口族（`IStream`/`ITexture`/`IAudio`/`IAllocator`）；<br>2. 建立权威 HLSL/Slang 源码与 `aero-shader-baker` 离线构建管线，补齐 Linear/HDR 色彩编码与 `CustomShader` 槽位（`PlasmaBrush` GPU 化）；<br>3. 实现 `RenderFramePacket` 无锁快照、`N-Frame Compact Upload Ring` 与 `RenderOffscreen` + `RenderMainPass` 两阶段调度；<br>4. 迁移现有 `OpenGL 3.3`、`WebGL2` 与 `Software` 到新架构，拆分 `IDisplaySurface` + `IRenderContext`。 | 全量单元测试与 24 个 Sample 在 GL3.3 / WebGL2 / Software 下零回退通过；彻底移除 `glReadPixels` 与主 Pass 中途切 FBO 逻辑。 |
| **Phase 2：D3D11 与 D3D12 双后端落地（Windows 默认切换）** | 1. 实现零外部依赖 `D3D11RenderDevice` + DXGI Flip SwapChain（设为 Windows 独立 App 新默认后端）；<br>2. 实现 `D3D12RenderDevice`（含 3-Frame Fence 同步、Ring Upload Heap、内部/外部 Descriptor Heap 与 PSO 缓存，参考旧版 `D3D12RenderDevice` 经验但精简为单顶点布局）。 | `aero-sample-launcher` 支持 `--backend d3d11\|d3d12\|gl\|sw` 实时切换，D3D12 Debug Layer 零 Warning/Error，120Hz 高刷与窗口拖拽缩放零闪烁。 |
| **Phase 3：Vulkan、Metal 与 WebGPU 全平台后端闭环** | 1. 实现 `VulkanRenderDevice`（动态加载 `vulkan-1.dll`/`libvulkan.so`，支持 `VK_KHR_dynamic_rendering` 与传统 RenderPass 双路径，无强制第三方加载库依赖）；<br>2. 实现 Apple `MetalRenderDevice`（Objective-C++ `.mm` 封装 `MTLRenderPipelineState` 与 `MTLStorageModeShared` 零拷贝环）；<br>3. 实现 `WebGpuRenderDevice`（对接 Emscripten WebGPU / 原生 `webgpu.h` C ABI）。 | 8 大后端矩阵全线点亮，同一套 `.arbc` + `.ashader` 包在 Windows / Linux / macOS / Web 输出一致视觉结果。 |
| **Phase 4：游戏引擎集成套件与 `GamePackBridge` 实战验证** | 1. 升级 `VisualInputRouter`（同步 `consumed` 穿透、手柄 `XYFocus` 2D 寻路、多指 `pointerId`、3D 射线 UV 注入）；<br>2. 落地 `AeroGUI::GamePackBridge`（打通 `simHeap` 双堆只读绑定、`[SimCommand]` 确定性投递、`Track-B` 3D 锚点与 `ModHost`）及纯 C99 `aero/c_api.h`；<br>3. 新增 **`Samples/GameEngineIntegration` 综合沙盒 Demo**：在一个实时 3D 场景中同时演示主 Pass 直绘 HUD（含毛玻璃暂停菜单模糊实时 3D 画面、百级头顶血条跟随）、3D 场景内可交互电脑屏幕 RT 以及手柄全流程操控。 | `GamePack` Rollback 状态哈希在操作 UI 动画/菜单时保持 100% 确定性不变；3D 游戏沙盒在 D3D12 / Vulkan / D3D11 下稳定跑通。 |
