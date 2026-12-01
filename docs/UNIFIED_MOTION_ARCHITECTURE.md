# AeroMotion 统一动画与矢量引擎架构设计（v2.0 评审定稿版）

> 状态：**v2.0（已合入 4-Agent 架构评审全部 P0/P1 修订）**
> 适用范围：`AeroGUI2` 微内核（`aerogui_foundation` / `aerogui_render` / `aerogui_visual` / `aerogui_compiler` / `Aero.UI`）、可选 `aerogui_motion_live_edit` 以及 `AeroStudio` 动画工作区。

---

## 1. 背景与目标：Aero 与 Rive 引擎特性对比

AeroGUI 3.0 已具备高性能 UI 微内核、7 大 GPU RHI 后端、4KB `CommandPage` 批处理、双域隔离（`SimDeterministic` / `UiPresentation`）以及初版独立 Rive 解析渲染器（`src/render/RiveRenderer.cpp`）。但当前系统中，**XAML UI 动画体系** 与 **Rive 交互矢量动画体系** 仍处于双轨并存状态：

| 维度 | AeroGUI 3.0（现状） | Rive 引擎（标准能力 + 现有 `RiveRenderer.cpp`） | 统一后目标（AeroMotion） |
| :--- | :--- | :--- | :--- |
| **场景图模型** | `VisualWorld` 5 原语（`Box`/`Text`/`Image`/`Vector`/`CanvasDraw`），80B 懒加载 `VisualNodeExtras` + 64 级布局解算 | 扁平预索引 `Artboard` 变换树（骨骼、顶点权重、约束拓扑序、独立 `DrawOrder`、嵌套画板） | `VisualWorld` 新增 `VisualKind::MotionScene` 与 `VisualKind::MotionStage`；`VisualNode` 仅增 `uint32_t motionInstanceId` 指向连续池，剥离 `VisualRiveState` |
| **动画驱动** | `VisualAnimationEngine`（12 种 WPF 缓动 + Spring + KeyFrames）+ 脚本侧 `VisualStateManager`（单轨覆盖，无多图层混合） | 多图层 State Machine（Bool/Number/Trigger、条件跳转、Cross-Fade、1D/Direct/Joystick Blend、Listener、Data Binding） | 共享同一 C++ `UnifiedMotionRuntime`，拆分为 **Sim 逻辑确定性层** 与 **Render 插值表现层**，同时服务 UI、矢量骨骼与 2D 游戏，守护 0% CPU Idle |
| **矢量渲染** | XAML `Path` 走 MTSDF / R8 Mask 缓存；基础形状走解析 SDF；仅 GL/WebGL2 支持 Stencil | GPU Stencil-then-Cover + 渐变 / Clip / 羽化（Feather）/ 位图网格变形 | 补齐 5 大现代 RHI Stencil 与 `DynamicMesh` 独立 Ring VB/IB，统一 `VectorEmitter`（Tier 0~3 分层路由） |
| **前端与资产** | XAML（`.xaml` + `.rs`）编译为 `.arbc` / C++17 AOT；`RiveControl` 寄宿在 `VisualKind::Image` 中 | 二进制 `.riv`（v7 TOC + VarUint 对象流） | 100% 保持现有 XAML / `RiveControl` 语法不变；原生 `.amproj`（编辑）+ `.amob`（64B 对齐 `Core + Extension` 零拷贝运行时），双通道兼容 `.riv` |

---

## 2. 核心架构决策记录（ADR — v2.0 修订）

| 编号 | 决策主题 | 最终选型 | 评审修订要点 |
| :--- | :--- | :--- | :--- |
| **ADR-01** | 场景与驱动边界 | **双层统一内核**（`VisualWorld` + `VisualKind::MotionScene`/`MotionStage` + 共享 `UnifiedMotionRuntime`） | `VisualNode` 不增 `Extras` 指针（保持 80B），仅增 `uint32_t motionInstanceId` 指向 Runtime 连续池；Bone→`<MotionSlot>` 在 Post-Layout WorldTransform 阶段叠加 `Stretch` 写入 `overrideLocalMatrix`。 |
| **ADR-02** | 矢量渲染路线 | **分层混合统一管线**（Tier 0 SDF / Tier 1 MTSDF & Mask / Tier 2 全 RHI Stencil+SDF 细描边 & Ring VB/IB `DynamicMesh` / Tier 3 预留 Compute/PLS） | M1 补齐 D3D11/D3D12/Vulkan/Metal/WebGPU Stencil PSO 与 TriangleList；`DynamicMesh` 旁路 4KB Page 走 Ring VB/IB 并修正 `u_ImageAtlas(t1)` 色空；`<1.5px` 细描边走胶囊 SDF AA，自交/深裁剪走 R8 Coverage Mask 或离屏 MSAA Resolve。 |
| **ADR-03** | XAML VSM 融合 | **同构运行期双槽映射** | `VisualWorldSink` 建立 `BaseValue` / `MotionOverride` 双槽完整支持 `FillBehavior=Stop/HoldEnd` 与 Trigger 抢占；含 `{Binding}` 的 KeyFrame 走 `DynamicExprRef` 延迟求值；保留 `ManagedCustom` 桥接。 |
| **ADR-04** | 分层演进 IR | **Core + 可跳过 Extension 分块 IR** | `MotionDocumentView` 全部采用 `std::span<const T>` + 扁平 `(offset,count)` 只读 POD（零 `std::vector`）；Core 块（`ARTB/NODE/PATH/PNT/CLIP/EVNT/SM/STRP`）首期冻结，高阶能力（`MESH/SLOT/CLDR/CNST/PHYS/LSTN/VM/BIND`）以可跳过 Extension 分期启用。 |
| **ADR-05** | 文件格式与 `.riv` | **`.amproj` (JSON) + `.amob` (64B 零拷贝) + `.riv` 双通道** | `AmobHeader` 严格 64B 并含 `irLayoutHash64` 与 `schemaHash64`，目录尾端显式 64B 对齐；`.riv` 单向吸纳（运行直读 + 导入转换，未知 TypeKey 诊断告警不崩，不反向导出 `.riv`）。 |
| **ADR-06** | 前端与 `.rs` 2D 游戏 | **双域合规 + Sim/Render 分层 + 强类型 `.g.rs`（含 `slotRemap[]`）** | 玩法/攻击窗口/Hitbox 判定全部在 `[SimState]::AdvanceTick(fixedDt)` 确定性执行；渲染层仅插值；`.g.rs` 遵循仓库真实 RealScript 语法（`static class` + `__rs_native_` 桩包装）；实例全部使用 `{index, generation}` 代际句柄。 |
| **ADR-07** | AeroStudio 架构 | **轻壳进程隔离 + 统画布不统模型 + LiveEdit 独立可选库** | `AeroGUI2` 保持零编辑器侵入，`MotionLiveEdit` 拆为独立可选库（CoW Overlay + 后台重编原子 `SwapDocument`，Release/WASM 零链接）；AeroStudio 抽无领域语义 `TimelineCanvas` / `NodeGraphCanvas` 复用于各薄领域控制器；砍掉自研钢笔/权重笔刷（外部导入，聚焦编排与 Hitbox/Socket/Event 标注）；未来 3D 进程外高频 Scrub 走 **Shared Memory 无锁双缓冲 + DXGI Fence `frameId` 对齐**。 |

---

## 3. 整体分层架构与仓库模块落位

```mermaid
flowchart TD
    subgraph Authoring["AeroStudio 动画工作区（统画布不统模型，AeroGUI2 自举）"]
        Canvas["无领域语义共享画布层<br/>TimelineCanvas + NodeGraphCanvas"]
        Ctrl["薄领域控制器<br/>XamlStoryboardCtrl | MotionCtrl | SequencerCtrl"]
        LiveEdit["可选库 aerogui_motion_live_edit<br/>CoW Overlay + 后台重编 SwapDocument (Release零链接)"]
    end

    subgraph Formats["资产与编译管线"]
        XAML[".xaml (确定性子集双向同步 + 一键Promote)"]
        AMPROJ[".amproj (编辑期 JSON 工程)"]
        RIV[".riv (单向导入/直读 + 诊断告警)"]
        AMOB[".amob (64B 零拷贝 Core+Extension / ARPK)"]
        GENRS[".motion.g.rs (static class 常量 + schemaHash64 + slotRemap)"]
    end

    subgraph Frontend["前端与 RealScript 层 (严格双域隔离)"]
        SimRS["SimDeterministic 域 (.rs)<br/>[SimState] FixedTick + 逻辑SM + Event + Hitbox"]
        UiRS["UiPresentation 域 (.rs / XAML)<br/>MotionView / RiveControl(兼容) / HUD + [SimCommand]"]
    end

    subgraph Kernel["统一微内核 (C++17 /GR- 零 RTTI)"]
        View["MotionDocumentView (全 std::span 只读 POD)<br/>+ MotionDocumentOwner (mmap / .riv Arena)"]
        Runtime["UnifiedMotionRuntime<br/>Sim逻辑层(FixedDt) + Render插值层(Alpha/IK/Physics/0%Idle)"]
        VW["VisualWorld<br/>5 原语 + MotionScene + MotionStage(代际池化)"]
    end

    subgraph Render["统一渲染管线 (aerogui_render)"]
        VE["VectorEmitter (Tier 0~3 + 滞回防抖)"]
        PRT["PagedRenderTree (4KB Quad Page) + 独立 DynamicMesh Ring VB/IB"]
        RHI["7 大 GPU RHI (全补齐 Stencil PSO) + 软光栅分带扫描线"]
    end

    Canvas --> Ctrl --> LiveEdit
    Ctrl <--> XAML
    Ctrl --> AMPROJ
    RIV -->|导入/转换| AMPROJ
    AMPROJ -->|aerogui_compiler| AMOB & GENRS
    RIV -->|运行直读 Arena| View
    AMOB -->|mmap 零拷贝| View
    LiveEdit -->|原子 SwapDocument| View

    GENRS --> SimRS & UiRS
    SimRS -->|Deterministic FFI| Runtime
    UiRS -->|只读投影 + SimCommand| SimRS
    UiRS --> VW
    View --> Runtime
    Runtime -->|BaseValue/Override 双槽| VW
    VW --> VE --> PRT --> RHI
```

### CMake 目标与模块落位

| 目标 | 模块文件 | 职责 |
| :--- | :--- | :--- |
| **`aerogui_foundation`** | `include/aero/motion/MotionDocumentView.hpp`<br>`src/asset/MotionBinaryCodec.cpp`<br>`src/asset/RiveToMotionCompiler.cpp` | 只读 POD `MotionDocumentView`、`MotionDocumentOwner`（mmap / Arena）、`.amob` Core+Extension 64B 编解码器、`AeroResKind::Motion = 8u`，以及从原 `RiveRenderer.cpp` 拆出的 `.riv` 编译器与诊断列表。 |
| **`aerogui_render`** | `include/aero/render/VectorEmitter.hpp`<br>`src/render/VectorEmitter.cpp`<br>升级 5 大 RHI + `AeroUber.hlsl` + `DynamicMeshRing` | 补齐 D3D11/12/Vulkan/Metal/WebGPU 的 `StencilBatchMode` PSO 与 `TriangleList`；新增独立 **Ring VB/IB** 承载 `DynamicMesh` 并修正 `u_ImageAtlas(t1)` 色空；封装统一 `VectorEmitter`（含滞回防抖、细描边胶囊 SDF AA、池化 Scratch RT 与 Tier 3 `IRenderVectorComputePass` 契约）。 |
| **`aerogui_visual`** | `include/aero/visual/UnifiedMotionRuntime.hpp`<br>`src/visual/UnifiedMotionRuntime.cpp`<br>扩展 `VisualTree.hpp` / `VisualLayoutSolver.cpp` / `VisualInputRouter.cpp` | 升级 `VisualAnimationEngine` 为统一内核；`VisualNode` 增 `uint32_t motionInstanceId`；实现 `BaseValue`/`MotionOverride` 双槽 `VisualWorldSink`、Post-Layout Slot `overrideLocalMatrix` 同步、Sim/Render 分层评估、`MotionStage` 代际池化实例与 `Deterministic` FFI 注册。 |
| **`aerogui_motion_live_edit`** *(可选独立库)* | `include/aero/motion/MotionLiveEdit.hpp`<br>`src/motion_live_edit/MotionLiveEditHost.cpp` | **Release / WASM 零链接**。仅在 DevHost / AeroStudio 中链接：提供 CoW 参数微调 Overlay、后台增量重编 + 原子 `SwapDocument`、`EvaluateAt(t)` Scrub 与曲线采样。 |
| **`aerogui_compiler`** | `src/compiler/MotionSchemaEmitter.cpp`<br>扩展 `XamlBrushAndStoryboardEmitter.cpp` | 输出严格符合仓库 RealScript 语法的 `.motion.g.rs`（`static class` 常量 + `schemaHash64` + `slotRemap` 辅助）；离线将 `.amproj`/`.riv` 打包为 `.amob` 写入 `ARPK`。 |
| **`Aero.UI` & `Toolkit`** | `stdlib/Aero.Native/NativeMotion.rs`<br>`stdlib/Aero.UI.Core/MotionView.rs`<br>重构 `TemplatesAndVsm.rs` & `RiveControl` | 遵循 `__rs_native_` 返回 `int` 桩规范暴露 FFI；提供 `<MotionView>` / `<MotionStage>` / `<MotionSlot>` 及 `Motion.Source`；保留 `<tk:RiveControl><tk:RiveInput/></tk:RiveControl>` 直系子节点语法 100% 兼容。 |

---

## 4. 统一矢量渲染管线（Tiered `VectorEmitter` — 渲染评审修正版）

### 4.1 跨 RHI 硬前置补齐（解决 P0-2 / P0-3 / P0-4）
1. **补齐 5 大现代 RHI 的 Stencil 与 TriangleList**：
   - 将 `GlRhiCommon.hpp` 中已验证的 `StencilBatchMode`（`FillNonZero`、`FillEvenOdd`、`CoverAndZeroWinding`、`PromoteWindingToClip`、`ClearClipBit`）与 `TriangleList` PSO/Draw 逻辑完整移植到 **D3D11、D3D12、Vulkan、Metal、WebGPU**，并将各后端 `supportsGpuVectorStencil` 置 `true`；
   - `SoftwareRasterizer` 明确走并发分带 Analytic 扫描线降级契约（不走 GPU Stencil 模板位）。
2. **`DynamicMesh` 独立 Ring VB/IB 与 Shader 色空修复**：
   - `DynamicMesh` 彻底**旁路**仅支持 168 顶点/页的 4KB `CommandPage`，在 `RenderFramePacket` 中增加独立 **DynamicMesh Indexed Ring VB/IB**（支持任意顶点数与 `uint16` 索引，消除非索引 3x 膨胀）；
   - 修复 `shaders/AeroUber.hlsl` 的 `primType == 6` 分支：改绑 `u_ImageAtlas(t1)` 对齐 sRGB/Linear/HDR 色空，并从 `shaders/AeroCommon.hlsli` 中移除对 `TriangleList` 无效的 `vertexId & 3u` 推导。
3. **无 MSAA 细描边与深嵌套裁剪治理**：
   - 宽度 `< 1.5px` 的细描边一律改走 **解析胶囊段 SDF AA**（彻底避免无 MSAA 像素漏采断线）；
   - 存在自交轮廓或嵌套裁剪超过 3 层（超过当前 3-bit Clip 上限）时，自动路由至 **R8 Coverage Mask** 或 **离屏 MSAA Resolve**，禁止硬锯齿与静默失真。

### 4.2 Tier 0 ~ Tier 3 自动路由与防抖策略

| 层级 | 适用对象 | 底层机制 | 评审新增护栏 |
| :--- | :--- | :--- | :--- |
| **Tier 0：解析 SDF** | 矩形、圆角、椭圆、圆弧、细描边 | `SdfRoundedRect` / `SdfEllipse` / `SdfRadialArc` / 胶囊段 SDF | 补齐 `SdfEllipse` 与渐变圆角的 `softFeatherPx` 解析羽化。 |
| **Tier 1：静态/刚体路径** | 刚体 TRS 变换的 XAML `Path` 与静止 Artboard 路径 | **MTSDF**（填充）+ **R8 Analytic Mask 缓存**（复杂 Dash/Cap/Join 描边） | 与 UI 文字共批，0 MSAA 依赖。 |
| **Tier 2：每帧形变 & 蒙皮** | 骨骼蒙皮路径、Morph 顶点、动态 Trim、位图 FFD 网格 | 矢量走 **全 RHI Stencil-then-Cover + 胶囊细描边**；位图走 **独立 Ring VB/IB `DynamicMesh`** | **滞回冻结防抖**（静止超 N 帧后才切回 Tier 1，防动静频切边缘 AA 跳变）；对边界框不相交的 Stencil 形状合并 Fill/Cover 批次降 DrawCall。 |
| **Tier 3：可插拔高端后端** | 上千动态路径 + 原生矢量 Feather 场景 | `IRenderDevice` 预留 `IRenderVectorComputePass`（Vulkan/D3D12/Metal/WebGPU） | 前置契约：统一输出 **Linear Premultiplied RGBA**，并在 `RenderFramePacket` 声明显式资源屏障语义。 |

### 4.3 高级混合、遮罩与 CustomShader
- **BlendMode（含 `Overlay`）与 Track Matte**：在 `Geometry.hpp` 补齐混合模式枚举，非分离混合与半透明 Track Matte 统一复用 **池化 Scratch Offscreen RT**（规避 GL3.3/WebGL2 FBO 拷贝与 Premul Multiply 在 `dstA < 1` 下的失真）。
- **CustomShaderBrush**：扩展支持 `DynamicMesh` 顶点流，并在 `SoftwareRenderDevice` 侧提供显式静态颜色/贴图回退，避免静默黑块。

---

## 5. 统一驱动内核与零拷贝 IR 布局（内核评审修正版）

### 5.1 严格零拷贝 POD `MotionDocumentView`（解决 P0-1）

运行时内核**严禁出现 `std::vector` 或二级堆指针**。所有数据以 `std::span<const T>` + 扁平二阶索引 `(firstIndex, count)` 表达，保证 `.amob` 文件 `mmap` 后 O(1) 零拷贝直读：

```cpp
namespace aero::motion {

struct Range32 {
    std::uint32_t offset = 0u;
    std::uint32_t count  = 0u;
};

struct StrRef32 {
    std::uint32_t byteOffset = 0u; // 指向 STRP 字符串池
    std::uint32_t byteLen    = 0u;
    std::uint64_t nameHash64 = 0u; // 供热重载 slotRemap 稳定匹配
};

// 所有 *Def 结构体强制 trivially_copyable + 显式对齐，无 std::string / std::vector
struct alignas(16) MotionMeshVertexDef {
    float x, y, u, v;
    std::uint16_t boneIdx[4];
    std::uint8_t  boneWeight[4]; // 归一化权重，总和 255（16B 紧致对齐）
    std::uint32_t pad0;
};
static_assert(std::is_trivially_copyable_v<MotionMeshVertexDef>);

struct MotionDocumentView {
    std::uint64_t irLayoutHash64 = 0u; // 编译期结构体布局校验，防 ABI 错位
    std::uint64_t schemaHash64   = 0u; // Input/Bone/Event/Slot Schema 校验，供热重载比对

    // --- Core Sections（M1 冻结，所有版本必支持）---
    std::span<const char>                 stringPool;
    std::span<const MotionArtboardDef>    artboards;
    std::span<const MotionNodeDef>        nodes;
    std::span<const MotionPathDef>        paths;
    std::span<const MotionPaintDef>       paints;
    std::span<const MotionClipDef>        clips;
    std::span<const MotionTrackDef>       tracks;
    std::span<const MotionKeyFrameDef>    keyFrames;
    std::span<const MotionEventKeyDef>    eventKeys;
    std::span<const MotionStateMachineDef> stateMachines;

    // --- Skippable Extension Sections（按里程碑渐进启用，旧运行时可安全跳过）---
    std::span<const MotionMeshDef>        meshes;       // 含 uint16 索引与 16B 对齐蒙皮顶点
    std::span<const MotionSlotDef>        slots;        // 换装槽与外部 UI 挂点
    std::span<const MotionColliderDef>    colliders;    // 骨骼 Hitbox / Hurtbox
    std::span<const MotionConstraintDef>  constraints;  // 2-Bone IK / FollowPath / LookAt
    std::span<const MotionPhysicsDef>     physics;      // 二次惯性物理
    std::span<const MotionListenerDef>    listeners;    // 指针区域 Listener
    std::span<const MotionViewModelDef>   viewModels;   // 强类型数据绑定 Schema
    std::span<const MotionBindingDef>     bindings;
};

// 所有权封装：支持 mmap 只读零拷贝视图，或 .riv 运行时编译产出的单一连续 Arena
class MotionDocumentOwner {
public:
    [[nodiscard]] const MotionDocumentView& View() const noexcept { return view_; }
private:
    std::vector<std::uint8_t> arenaOrOwnedBytes_; // 若 mmap 则为空
    const std::uint8_t* mappedBase_ = nullptr;
    std::size_t mappedSize_ = 0u;
    MotionDocumentView view_{};
};

} // namespace aero::motion
```

### 5.2 XAML `VisualWorldSink` 双槽语义与动态绑定（解决 P0-6）
- **`BaseValue` / `MotionOverride` 双槽**：对被动画驱动的 `VisualNode` 属性分离存储基值与动画覆盖层；当 Storyboard/State 处于 `FillBehavior=Stop` 退出或被 `ControlTemplate.Triggers` 抢占时，精确回退至 `BaseValue`，绝不污染静态样式值。
- **动态 KeyFrame 绑定**：含 `{Binding ActualHeight}` 等运行时表达式的关键帧不静态固化进 `.amob`，编译为 `DynamicExprRef`，在动画启动及 Post-Layout 阶段由绑定引擎更新求值槽。
- **保留 `ManagedCustom` 桥接**：自定义依赖属性轨道继续走现有托管回调，不强塞进 C++ 固定枚举。

### 5.3 Bone → `<MotionSlot>` 布局/裁剪/HitTest 时序闭环（解决 P0-5）
严格对齐 `AeroAppHost::StepFrame` 真实执行序：
1. **Step 6（Animation Tick）**：仅求解 Artboard 局部空间骨骼/约束矩阵（不触碰 Slot 节点布局脏位）。
2. **Step 7（`UpdateLayout` + `UpdateWorldTransformsRecursive`）**：待 `MotionView` 最终 `layoutRect` 与 `Stretch` 矩阵定稿后，在同一趟 WorldTransform 传播中将 `artboardToNode * boneLocalToArtboard` 直接写入 Slot 子节点的 **`overrideLocalMatrix`（完整 `Matrix2D`，支持骨骼剪切）**，绝不回标 Layout 脏位避免二次布局震荡。
3. **HitTest 与文字清晰度**：`VisualInputRouter` 对 `MotionSlot` 子树使用 Artboard 视口裁剪而非父容器盲裁；`<MotionSlot FollowPositionOnly="True">` 允许仅跟随位移避免非等比骨骼缩放把 UI 文字拉糊。

### 5.4 0% CPU Idle 守护（三态机 + 能量收敛阈值）
- `UnifiedMotionRuntime::InstanceState` 区分三态：**`Active`**（持续每帧 Tick）、**`EventIdle`**（无播放态但挂有指针 Listener，等待 `VisualInputRouter` 事件触发 `wakeHostCallback_` 唤醒）、**`Sleeping`**（彻底静止）。
- **Physics / Spring 强制收敛护栏**：连续 8 帧位移与速度能量均低于阈值（或超过软超时上限）自动 Snap 到目标值并降级为 `EventIdle`/`Sleeping`，杜绝惯性链永不收敛空烧 CPU。

---

## 6. `.amob` 二进制容器与 `.riv` 兼容架构

### 6.1 64 字节对齐 `.amob` 容器（Core + 可跳过 Extension）

```text
+-------------------------------------------------------------------+
| AmobHeader (严格 64 bytes, alignas(64))                           |
|   magic = "AMOB" (0x424F4D41) | version | flags | headerChecksum  |
|   irLayoutHash64 | schemaHash64 | coreSectionCnt | extSectionCnt  |
|   sectionDirOffset | payloadArenaOffset (64B对齐) | totalBytes    |
+-------------------------------------------------------------------+
| SectionDirectory[coreCnt + extCnt] (each 24B: tag,off,size,count) |
|   Core: ARTB | NODE | PATH | PNT | CLIP | TRK | KFRM | EVNT | SM  |
|         STRP                                                      |
|   Ext (含 OPTIONAL 标志，未知可跳过):                              |
|         MESH | SLOT | CLDR | CNST | PHYS | LSTN | VM | BIND       |
+-------------------------------------------------------------------+
| Padding to 64-byte boundary                                       |
+-------------------------------------------------------------------+
| 64B-Aligned Flat POD Payload Arena (支持直接 mmap 零拷贝)          |
+-------------------------------------------------------------------+
```

- 接入 [AeroResourcePack.hpp](file:///c:/Projects/AeroGUI2/include/aero/asset/AeroResourcePack.hpp) 注册 `AeroResKind::Motion = 8u`（保留 `AeroResKind::Rive = 5u`）。
- **`.riv` 双通道策略（单向吸纳）**：
  - 运行时：`RiveToMotionCompiler::CompileFromMemory()` 产出 `MotionDocumentOwner`（单连续 Arena），老项目 `Source="foo.riv"` 零修改直接跑；
  - 离线/设计器：`aero_compiler --convert-motion foo.riv -o foo.amproj / foo.amob`；遇未覆盖的高版本 TypeKey 输出结构化 `MotionImportDiagnostic` 并安全跳过不崩溃；不反向导出 `.riv`。

---

## 7. 前端 XAML 零破坏兼容与 `<MotionView>` 规范

1. **老语法 100% 兼容**：
   - `<Storyboard>` / `<VisualStateManager>` 保持原样；
   - `<tk:RiveControl Source="hero.riv"><tk:RiveInput InputName="Hover" InputValue="..."/></tk:RiveControl>` **必须保留直系子节点语法**（与 `ToolkitXamlRuntimeInit.rs` 一致），底层无损委托给 `<MotionView>`。
2. **新控件 `<MotionView>` 与附加属性 `Motion.Source`**：
   - `<MotionView Source="Hero.amob" Artboard="Main" StateMachine="CardSM">` 支持 `<MotionInput>` 与 `<MotionSlot Target="TitleAnchor" FollowPositionOnly="True">`；
   - 普通 XAML 容器通过 `Motion.Source="Panel.amob" Motion.StateMachine="PanelSM"` 直接驱动内部命名元素。

---

## 8. AeroMotion × RealScript (`.rs`) 深度打通：全流程 2D 游戏架构（脚本评审修正版）

### 8.1 四层打通机制（严格双域隔离 + 确定性分层）

#### L1：真实 RealScript 语法兼容的 `.motion.g.rs` 生成 + 热重载 `slotRemap[]`
- 严格遵循仓库 RealScript 规范：生成 **`static class`** 静态方法/只读字段（不使用仓库未落地的 `struct`+`const int` 与命名参数），底层 `void` FFI 全部按 [NativeVisual.rs](file:///c:/Projects/AeroGUI2/stdlib/Aero.Native/NativeVisual.rs#L5-L6) 规范生成 `int __rs_native_Motion_*` 桩函数包装。
- **热重载防串槽**：`.motion.g.rs` 内嵌 `SchemaHash64` 与每个槽位的稳定 `NameHash64`。开发期热重载 `.amproj` 增删重排 Input/Bone/Event 后，若运行时检测到 `doc.schemaHash64 != proxy.schemaHash64`，自动构建轻量 `int16_t slotRemap[]` 按 `NameHash64` 重映射（已删槽位映射为 `-1` 并输出控制台告警，绝不静默写错槽）。

#### L2：Sim 逻辑层 vs Render 插值层严格解耦（解决 P0-7 / P0-8）
彻底消除 1 帧延迟与不同 FPS 下判定不一致：
- **Sim 逻辑层（运行在 `SimDeterministic` 域，固定时间步 `fixedDt = 1/60s`）**：
  - 由宿主在 `AeroAppHost` Sim 阶段驱动 `[SimState]::AdvanceTick(fixedDt)`；
  - 同步步进**逻辑态 StateMachine**（标为 `Deterministic` 的 FFI）→ 立即消费本步触发的 **Timeline Events**（如 `Evt_HitStart` / `Evt_HitEnd`）→ 在同一固定步内执行 C++ 空间哈希 **Hitbox / Hurtbox 判定**并结算伤害/计分写入 `[SimState]`；
  - **保证 30fps / 60fps / 240fps 下的攻击判定帧与回放结果 100% 比特级一致**。
- **Render 插值层（运行在 `UiPresentation` 域，可变 `dt` + 渲染插值因子 `alpha`）**：
  - 只读投影 `[SimState]` 位置与状态，负责平滑插值、实时鼠标瞄准 **IK**、二次惯性物理（披风/头发）、受击闪白 Shader 参数、粒子与 XAML HUD 渲染；
  - **严禁 Render 层回写 `[SimState]`**；玩家 UI/输入操作一律通过 `[SimCommand]` 入队并在下一固定步由 `FlushPendingSimCommands` 消费。

#### L3：高性能 2D 游戏舞台 `<MotionStage>`（代际句柄 + 延迟回收）
- 在 `VisualWorld` 中仅占 1 个节点，C++ 内部池化管理千级 `MotionInstance`，全部使用 **`{uint32_t index, uint32_t generation}` 代际句柄**（仿 `VisualNodeId`）+ **帧末延迟回收**，杜绝同帧销毁复用导致的事件/碰撞悬空引用。
- 内置 2D 相机（位置/缩放/弹簧跟随/震屏）、视差层、Z-Layer + Y-Sort 自动遮挡排序、视口剔除与 Track-B ECS 批量同步。
- **UI Overlay 明确分层**：`AttachOverlay` 走 Track-B 仅改 `transform2D`（零 Relayout）且限定少量顶层 HUD 浮标；需参与 Y-Sort 遮挡的海量怪物血条/伤害飘字直接在 `MotionStage` 内部合批绘制。

### 8.2 双域合规的端到端 2D 动作游戏示例（RealScript `.rs`）

```csharp
// 1. 编译期自动生成的强类型契约 (PlayerHero.motion.g.rs — 符合真实 RealScript 语法)
module Game.Generated;
import Aero.Native;

public static class PlayerHeroSchema {
    public static int In_MoveSpeed()   { return 0; }
    public static int In_IsGrounded()  { return 1; }
    public static int Trig_Attack()    { return 2; }
    public static int Ik_RightHand()   { return 0; }
    public static int Sock_Head()      { return 0; }
    public static int Hitbox_Sword()   { return 0; }
    public static int Evt_HitStart()   { return 101; }
    public static int Evt_HitEnd()     { return 102; }
    public static int Evt_Footstep()   { return 103; }
}
```

```csharp
// 2. 确定性玩法域 ([SimState] — 唯一可写游戏状态，固定步长 60Hz)
module MyActionGame;
import Aero.UI;
import Aero.Native;
import Game.Generated;

[SimState]
public class ActionGameSim {
    public float PlayerX = 0.0f;
    public float PlayerY = 0.0f;
    public float VelX = 0.0f;
    public float VelY = 0.0f;
    public bool  FacingRight = true;
    public bool  IsAttackWindow = false;
    public float PlayerHpRatio = 1.0f;
    public int   Score = 0;

    // 逻辑输入缓冲（由 UI 域通过 [SimCommand] 写入）
    private float _cmdMoveAxis = 0.0f;
    private bool  _cmdJumpQueued = false;
    private bool  _cmdAttackQueued = false;

    // 确定性逻辑舞台与角色代际句柄（由 Sim 域托管）
    public handle SimStage;
    public handle HeroInst;

    [SimCommand]
    public void PushPlayerInput(float moveAxis, bool jumpPressed, bool attackPressed) {
        this._cmdMoveAxis = moveAxis;
        if (jumpPressed)   { this._cmdJumpQueued = true; }
        if (attackPressed) { this._cmdAttackQueued = true; }
    }

    // 由 AeroAppHost 在 SimDeterministic 域按固定步长调用（非 UI 直调）
    public void AdvanceTick(float fixedDt) {
        // 1. 确定性物理移动
        this.VelX = this._cmdMoveAxis * 320.0f;
        if (this._cmdJumpQueued && this.PlayerY >= -0.01f) {
            this.VelY = -520.0f;
        }
        this._cmdJumpQueued = false;

        this.PlayerX = this.PlayerX + this.VelX * fixedDt;
        this.VelY = this.VelY + 1400.0f * fixedDt;
        this.PlayerY = this.PlayerY + this.VelY * fixedDt;
        if (this.PlayerY > 0.0f) { this.PlayerY = 0.0f; this.VelY = 0.0f; }
        if (this._cmdMoveAxis > 0.05f)       { this.FacingRight = true; }
        else if (this._cmdMoveAxis < -0.05f) { this.FacingRight = false; }

        // 2. 确定性推送逻辑输入并同步步进逻辑状态机（零延迟、跨帧率一致）
        float absSpeed = this.VelX < 0.0f ? -this.VelX : this.VelX;
        MotionSim_SetTransform(this.HeroInst, this.PlayerX, this.PlayerY, this.FacingRight ? 1.0f : -1.0f, 1.0f, 0.0f);
        MotionSim_SetFloatById(this.HeroInst, PlayerHeroSchema.In_MoveSpeed(), absSpeed);
        MotionSim_SetBoolById(this.HeroInst, PlayerHeroSchema.In_IsGrounded(), this.PlayerY >= -0.01f);
        if (this._cmdAttackQueued) {
            MotionSim_FireTriggerById(this.HeroInst, PlayerHeroSchema.Trig_Attack());
            this._cmdAttackQueued = false;
        }

        // 3. 在同一固定步内求解逻辑骨骼/事件/Hitbox
        MotionSim_StepStage(this.SimStage, fixedDt);

        int evCount = MotionSim_ConsumeEvents(this.SimStage);
        for (int i = 0; i < evCount; i = i + 1) {
            int evtId = MotionSim_GetEventId(this.SimStage, i);
            handle src = MotionSim_GetEventSource(this.SimStage, i);
            if (src == this.HeroInst) {
                if (evtId == PlayerHeroSchema.Evt_HitStart()) { this.IsAttackWindow = true; }
                else if (evtId == PlayerHeroSchema.Evt_HitEnd()) { this.IsAttackWindow = false; }
            }
        }

        if (this.IsAttackWindow) {
            int hits = MotionSim_QueryHitOverlaps(this.SimStage, this.HeroInst, PlayerHeroSchema.Hitbox_Sword(), 4);
            for (int h = 0; h < hits; h = h + 1) {
                handle enemy = MotionSim_GetOverlapTarget(this.SimStage, h);
                MotionSim_FireTriggerById(enemy, 5); // Enemy Trig_Hurt
                this.Score = this.Score + 100;
            }
        }
    }
}

// 3. 表现层与 HUD (UiPresentation 域 — 严禁直写 SimState，仅发 SimCommand + 渲染插值)
public partial class GamePage : Page {
    public ActionGameSim Sim { get; private set; }

    public void OnRenderFrame(float renderDt, float interpAlpha) {
        if (this.Sim == null) { return; }

        // 采集输入，经 [SimCommand] 安全入队到 Sim 域
        float axisX = (Input_IsKeyDown(68) ? 1.0f : 0.0f) - (Input_IsKeyDown(65) ? 1.0f : 0.0f);
        this.Sim.PushPlayerInput(axisX, Input_WasKeyPressed(32), Input_WasMousePressed(0));

        // Render 层仅做视觉 IK、相机跟随、音效与只读 HUD 投影
        float mouseWx = MotionStage_ScreenToWorldX(this.WorldStage.NativeNode, Input_MouseX(), Input_MouseY());
        float mouseWy = MotionStage_ScreenToWorldY(this.WorldStage.NativeNode, Input_MouseX(), Input_MouseY());
        MotionRender_SetVisualIkTarget(this.Sim.HeroInst, PlayerHeroSchema.Ik_RightHand(), mouseWx, mouseWy);
        MotionStage_SetCameraFollow(this.WorldStage.NativeNode, this.Sim.PlayerX, this.Sim.PlayerY - 60.0f, 120.0f, 18.0f);
        MotionStage_SyncRenderInterpolation(this.WorldStage.NativeNode, renderDt, interpAlpha);
    }
}
```

### 8.3 `Aero.Game2D` 最小配套运行库（可选 `.aeropkg`）
1. **输入快照**：帧级键鼠/手柄状态（`Down`/`Pressed`/`Released`）+ 动作映射。
2. **2D 空间碰撞**：基于 `Geometry.hpp` 的 C++ 空间哈希（AABB/OBB/Circle/Raycast），直接挂接骨骼 Hitbox/Hurtbox；重物理通过可选 Box2D 桥接接入。
3. **跨平台音频池**：将 `Win32AudioEngine` 升级为 Win32/POSIX/WebAudio 多音轨混音器（BGM/SFX 分组 + Pitch Jitter）。
4. **保态热重载**：修改 `.amproj`/`.rs` 热推到运行实例，保留 `[SimState]` 不重启关卡。

---

## 9. AeroStudio 动画设计器与 `MotionLiveEdit` 契约（编辑器评审修正版）

### 9.1 面板大一统原则：**“统画布不统模型”**
避免将正交模型（XAML 相对 Storyboard vs 2D/3D 绝对 Sequencer，FSM vs BT/ShaderGraph DAG）硬塞入单一泄漏 Adapter：
- **底层共享无领域语义画布组件（100% 复用）**：
  - **`TimelineCanvas`**：统一时间标尺缩放/平移、DopeSheet 菱形关键帧框选多拖、F-Curve 贝塞尔/Spring 曲线采样与切线句柄、区间条（Hitbox/CameraCut）、Event 轨、复制粘贴与 `EditorTransactionBus` 事务合并；
  - **`NodeGraphCanvas`**：统一节点缩放/框选/Pin 连线/搜索菜单/运行期活跃节点与连线进度高亮。
- **上层保留轻薄领域控制器（按 Capability 组合）**：
  - `XamlStoryboardController`（管 `.xaml` 确定性子集双向同步 + **显式一键 Promote 升级为伴生 `.amproj`**，禁止静默分裂）；
  - `MotionAuthoringController`（管 `.amproj` 多层状态机、BlendTree、Spring、Listener、Hitbox/Socket/Event 标注与 `.riv`/SVG/PNG 导入）；
  - `SequencerController`（管 2D/3D 实体过场 `.aseq`）。
- **聚焦核心生产力，砍掉低 ROI 重复造轮子**：AeroStudio **不自研钢笔矢量绘图与蒙皮权重笔刷**（美术资产由 Figma / Rive / Spine 产出后一键导入），专注 **XAML 动效编排、状态机、时间轴、数据绑定与 2D 游戏 Hitbox/Socket/Event 标注**。

### 9.2 零侵入 `aerogui_motion_live_edit` 与进程外 3D 高频同步契约
1. **进程内 LiveEdit（HUD / 2D Motion，独立可选库，Release/WASM 零链接）**：
   - **内核零侵入**：`AeroGUI2` 仅保留通用只读 `MotionDocumentView` + 原子 **`SwapDocument(inst, newOwner)`** + **`EvaluateAt(inst, clipId, timeSec)`**；
   - **高频拖拽不建全表**：参数/关键帧/Spring/Transition 数值拖动走 **`aerogui_motion_live_edit` 侧的 CoW Overlay**，60fps 零分配直刷画布；增删节点/改状态机拓扑时在后台线程编译新 `MotionDocumentOwner` 并原子 `SwapDocument`（按 `nameHash64` 自动保留同名 Layer/State 活跃态）。
2. **进程外 3D 同步（`ExternalProcessRuntimeBridge` → `AeroEngine`）**：
   - **Named Pipe JSON-RPC** 仅负责低频拓扑/增删/打开工程指令；
   - **60fps Scrub 与 LiveState 回读**走 **Shared Memory 无锁双缓冲**（Coalescing 仅消费最新一帧游标，彻底消除 IPC 排队抖动），通过单调递增 `frameId` 与 **DXGI Fence / KeyedMutex** 严格对齐画面、游标与状态机高亮同帧显示。

---

## 10. 分阶段实施路线图（拆解防烂尾版）

| 里程碑 | 核心交付项 | 验收标准 |
| :--- | :--- | :--- |
| **M1：渲染前置 + 统一内核地基** | 1. 补齐 D3D11/D3D12/Vulkan/Metal/WebGPU Stencil PSO 与 `TriangleList`；<br>2. `DynamicMesh` 独立 Ring VB/IB + 修复 `AeroUber.hlsl` `primType==6` 色空；<br>3. 定稿 `MotionDocumentView`（全 `std::span` POD）与 `.amob` Core 编解码器（`AeroResKind::Motion`）；<br>4. 拆分 `RiveRenderer.cpp` 为 `RiveToMotionCompiler` + `VectorEmitter` + `UnifiedMotionRuntime`（多层 SM/Cross-Fade/1D Blend/Spring/三态 0% Idle）；<br>5. `VisualNode` 增 `uint32_t motionInstanceId`，提供 `<MotionView>` 并无损兼容 `<tk:RiveControl><tk:RiveInput/></tk:RiveControl>`。 | `Samples/Rive` 及全部现有测试在 7 大 RHI 上 100% 通过；`.riv` 直读与 `.amob` 零拷贝渲染像素一致；静止态 `CanSleepIdle() == true`。 |
| **M2a：XAML 同构融合 + AeroStudio HUD 动效工作区** | 1. `VisualWorldSink` 实现 `BaseValue`/`MotionOverride` 双槽 + `DynamicExprRef` + Post-Layout Slot `overrideLocalMatrix`；<br>2. 落地独立可选库 `aerogui_motion_live_edit`（CoW Overlay + `SwapDocument`）；<br>3. AeroStudio 抽离无语义 `TimelineCanvas` + `NodeGraphCanvas`，替换脚本假求值 `ApplyXamlStoryboardPreviewAtTime`，打通 VSM 真过渡预览与 `.xaml` → `.amproj` 一键 Promote。 | 在 AeroStudio 拖动贝塞尔/Spring 曲线与拨动 VSM/SM 输入时，画布由真实 C++ 引擎 60fps 渲染且无 Transform 互相覆盖；Release 构建零链接 LiveEdit 库。 |
| **M2b：RealScript 2D 游戏全流程闭环** | 1. 落地 `MotionStage`（代际句柄 `{index, gen}` + 帧末回收、2D 相机、视差、Y-Sort、Sim/Render 确定性分层）；<br>2. `MotionSchemaEmitter` 生成真实语法兼容的 `.motion.g.rs`（含 `schemaHash64` + `slotRemap[]`）；<br>3. 落地最小 `Aero.Game2D`（输入快照、空间哈希碰撞、跨平台多音轨）。 | 新增 `Samples/MotionGame2D` 双域合规横版动作 Demo（30/60/144fps 下攻击帧判定与回放完全一致，Bytecode 与 C++17 AOT 行为一致，热重载 `.amproj` 增删 Input 不串槽）。 |
| **M3：Extension 旗舰特性 + 2D 资产标注工作区** | 1. 启用 `.amob` Extension 块：2-Bone IK、FollowPath、带能量 Snap 的二次惯性物理、`DynamicMesh` FFD 蒙皮与 Slot 换装、2D Joystick、ViewModel/ECS 绑定、池化 Scratch RT `Overlay`/TrackMatte 与 SDF Feather；<br>2. AeroStudio 开放独立 Artboard 预览 + Hitbox/Socket/Event 标注 + `.riv`/SVG/PNG 无损导入器。 | 导入复杂 `.riv` / Spine 资产后可在 AeroStudio 标注打击盒与挂点，编译 `.amob` 直接驱动 2D 角色与 UI 混排。 |
| **M4（扩展）：进程外 3D 动效接入** | 1. 在 `ExternalProcessRuntimeBridge` 新增 Shared Memory 无锁双缓冲 Scrub/LiveState 通道 + DXGI Fence `frameId` 对齐；<br>2. 复用 `TimelineCanvas` / `NodeGraphCanvas` 接入 `AeroEngine` 3D 场景与骨骼。 | 3D 视口 60fps 拖动时间轴零撕裂、零差帧，复用全部既有时间轴与状态机交互 UI。 |
