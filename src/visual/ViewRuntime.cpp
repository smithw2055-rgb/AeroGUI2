#include "aero/visual/IView.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <utility>
#include <vector>

#include <realscript/aot_cpp/AotRuntime.h>
#include <realscript/bytecode/Bytecode.h>
#include <realscript/diagnostics/Diagnostic.h>
#include <realscript/semantic/Semantic.h>

#include "aero/asset/GradientBrush.hpp"
#include "aero/core/ArbcCodec.hpp"
#include "aero/core/StringUtils.hpp"
#include "aero/render/BakedShaders.hpp"
#include "aero/render/FontAtlas.hpp"
#include "aero/render/ImageAtlas.hpp"
#include "aero/runtime/ScriptBackendFacade.hpp"
#include "aero/visual/VisualHostBindings.hpp"
#include "aero/visual/VisualRenderAdapter.hpp"

namespace aero {

namespace detail { thread_local bool softwareHeadlessCaptureDamage = false; }

namespace {

struct HeadlessHudQuad {
    const AeroVertex* vertices = nullptr;
    const RenderBatchRecord* batch = nullptr;
};

bool CollectHeadlessHudQuads(const RenderFramePacket& pkt, std::vector<HeadlessHudQuad>& out) {
    out.clear();
    if (pkt.NeedsOffscreen() || pkt.hasAnyPerspective3D || pkt.hasAnyStencilOps ||
        pkt.vertices.size() > 16384u || pkt.dpiScale < 0.25f || pkt.dpiScale > 8.0f) {
        return false;
    }
    if (!pkt.mainPassItems.empty()) {
        if (pkt.mainPassItems.size() != pkt.mainBatches.size()) return false;
        for (std::size_t i = 0; i < pkt.mainPassItems.size(); ++i) {
            if (pkt.mainPassItems[i].kind != MainPassOpKind::DrawBatch || pkt.mainPassItems[i].index != i) return false;
        }
    }
    for (const auto& b : pkt.mainBatches) {
        if (b.pipeline != RenderPipelineKind::UberUi || b.isTriangleList || b.isIndexedDynamicMesh ||
            b.hasPerspective3D || b.stencilMode != StencilBatchMode::None ||
            (b.vertexCount % 4u) != 0u || b.firstVertex > pkt.vertices.size() ||
            b.vertexCount > pkt.vertices.size() - b.firstVertex) {
            return false;
        }
        for (std::size_t i = b.firstVertex; i < static_cast<std::size_t>(b.firstVertex) + b.vertexCount; i += 4u) {
            out.push_back({pkt.vertices.data() + i, &b});
        }
    }
    return true;
}

bool HeadlessHudQuadMatches(const HeadlessHudQuad& a, const HeadlessHudQuad& b) {
    return a.batch->imageSlotId == b.batch->imageSlotId && a.batch->auxImageSlotId == b.batch->auxImageSlotId &&
        a.batch->blendMode == b.batch->blendMode && a.batch->scissorActive == b.batch->scissorActive &&
        (!a.batch->scissorActive || a.batch->scissorRectPx == b.batch->scissorRectPx) &&
        std::memcmp(a.vertices, b.vertices, sizeof(AeroVertex) * 4u) == 0;
}

RectU32 IntersectHeadlessHudScissor(const RectU32& a, const RectU32& b) noexcept {
    const std::uint64_t l = std::max(a.x, b.x), t = std::max(a.y, b.y);
    const std::uint64_t r = std::min(static_cast<std::uint64_t>(a.x) + a.width,
                                     static_cast<std::uint64_t>(b.x) + b.width);
    const std::uint64_t p = std::min(static_cast<std::uint64_t>(a.y) + a.height,
                                     static_cast<std::uint64_t>(b.y) + b.height);
    if (r <= l || p <= t) return {};
    return {static_cast<std::uint32_t>(l), static_cast<std::uint32_t>(t),
            static_cast<std::uint32_t>(r - l), static_cast<std::uint32_t>(p - t)};
}

struct HeadlessHudAtlasChange {
    AtlasUploadTarget target;
    std::uint32_t slot;
    RectU32 region;
    std::uint32_t width;
    std::uint32_t height;
    bool whole;
};

bool HeadlessHudSamplesChange(const HeadlessHudQuad& q, const HeadlessHudAtlasChange& change) {
    if (change.target == AtlasUploadTarget::ImageSlot) {
        return q.batch->imageSlotId == change.slot || q.batch->auxImageSlotId == change.slot;
    }
    const auto prim = DecodeVertexPrimType(q.vertices[0].primType);
    // Only these two direct UberUi primitives sample the unified texture in the CPU renderer.
    // Gradients use a CPU registry rather than these texels, and have their own revision gate.
    if (prim != AeroPrimType::SdfTextGlyph && prim != AeroPrimType::MsdfVectorPath) return false;
    if (change.whole || change.width == 0u || change.height == 0u) return true;
    const auto uvSpan = [&](float f0, float f1, float f3, std::uint32_t texSize) {
        const float f2 = f1 + f3 - f0;
        const float lo = std::min({f0,f1,f2,f3}), hi = std::max({f0,f1,f2,f3});
        const float limit = static_cast<float>(texSize);
        return std::array<float, 2>{
            std::floor(std::clamp(lo, 0.0f, 1.0f) * limit) - 2.0f,
            std::ceil(std::clamp(hi, 0.0f, 1.0f) * limit) + 2.0f};
    };
    const auto u = uvSpan(q.vertices[0].u, q.vertices[1].u, q.vertices[3].u, change.width);
    const auto v = uvSpan(q.vertices[0].v, q.vertices[1].v, q.vertices[3].v, change.height);
    if (!std::isfinite(u[0]) || !std::isfinite(u[1]) || !std::isfinite(v[0]) || !std::isfinite(v[1])) return true;
    return u[0] < static_cast<float>(change.region.x + change.region.width) &&
        u[1] > static_cast<float>(change.region.x) &&
        v[0] < static_cast<float>(change.region.y + change.region.height) &&
        v[1] > static_cast<float>(change.region.y);
}

bool ComputeHeadlessHudDamage(
    const std::vector<HeadlessHudQuad>& before,
    const std::vector<HeadlessHudQuad>& after,
    const RenderFramePacket& pkt,
    const std::vector<HeadlessHudAtlasChange>& atlasChanges,
    std::vector<RectU32>& out) {
    out.clear();
    constexpr std::uint32_t tileSize = 32u;
    if (pkt.viewportWidth > 8192u || pkt.viewportHeight > 8192u) return false;
    const std::uint32_t cols = (pkt.viewportWidth + tileSize - 1u) / tileSize;
    const std::uint32_t rows = (pkt.viewportHeight + tileSize - 1u) / tileSize;
    std::vector<std::uint8_t> dirtyTiles(static_cast<std::size_t>(cols) * rows, 0u);
    // The original software rasterizer visits only the quad's axis-aligned
    // extent. Include both the previous and next extents for removal and motion.
    auto add = [&](const HeadlessHudQuad& q) {
        float lx = std::numeric_limits<float>::max(), ty = lx, rx = -lx, by = -lx;
        for (std::size_t i = 0; i < 4u; ++i) {
            const float x = q.vertices[i].x * pkt.dpiScale, y = q.vertices[i].y * pkt.dpiScale;
            if (!std::isfinite(x) || !std::isfinite(y)) return false;
            lx = std::min(lx, x); ty = std::min(ty, y); rx = std::max(rx, x); by = std::max(by, y);
        }
        const auto clip = [](float v, std::uint32_t limit) {
            return static_cast<std::uint32_t>(std::clamp(v, 0.0f, static_cast<float>(limit)));
        };
        const std::uint32_t x0 = clip(std::floor(lx) - 2.0f, pkt.viewportWidth);
        const std::uint32_t y0 = clip(std::floor(ty) - 2.0f, pkt.viewportHeight);
        const std::uint32_t x1 = clip(std::ceil(rx) + 2.0f, pkt.viewportWidth);
        const std::uint32_t y1 = clip(std::ceil(by) + 2.0f, pkt.viewportHeight);
        RectU32 bounds{x0, y0, x1 - x0, y1 - y0};
        if (q.batch->scissorActive) bounds = IntersectHeadlessHudScissor(bounds, q.batch->scissorRectPx);
        if (bounds.width != 0u && bounds.height != 0u) {
            const auto right = (bounds.x + bounds.width - 1u) / tileSize;
            const auto bottom = (bounds.y + bounds.height - 1u) / tileSize;
            for (auto y = bounds.y / tileSize; y <= bottom; ++y) {
                for (auto x = bounds.x / tileSize; x <= right; ++x) dirtyTiles[y * cols + x] = 1u;
            }
        }
        return true;
    };
    if (before.size() == after.size()) {
        for (std::size_t i = 0u; i < before.size(); ++i) {
            if (!HeadlessHudQuadMatches(before[i], after[i]) && (!add(before[i]) || !add(after[i]))) return false;
        }
    } else {
        std::size_t begin = 0u, oldEnd = before.size(), newEnd = after.size();
        while (begin < oldEnd && begin < newEnd && HeadlessHudQuadMatches(before[begin], after[begin])) ++begin;
        while (oldEnd > begin && newEnd > begin && HeadlessHudQuadMatches(before[oldEnd - 1u], after[newEnd - 1u])) {
            --oldEnd; --newEnd;
        }
        for (std::size_t i = begin; i < oldEnd; ++i) if (!add(before[i])) return false;
        for (std::size_t i = begin; i < newEnd; ++i) if (!add(after[i])) return false;
    }
    const auto addAtlasDependents = [&](const std::vector<HeadlessHudQuad>& quads) {
        for (const auto& q : quads) {
            for (const auto& change : atlasChanges) {
                if (HeadlessHudSamplesChange(q, change)) {
                    if (!add(q)) return false;
                    break;
                }
            }
        }
        return true;
    };
    if (!atlasChanges.empty() && (!addAtlasDependents(before) || !addAtlasDependents(after))) return false;

    std::size_t damageArea = 0u;
    const std::size_t viewportArea = static_cast<std::size_t>(pkt.viewportWidth) * pkt.viewportHeight;
    for (std::uint32_t y = 0; y < rows; ++y) {
        for (std::uint32_t x = 0; x < cols;) {
            if (!dirtyTiles[y * cols + x]) { ++x; continue; }
            const auto first = x++;
            while (x < cols && dirtyTiles[y * cols + x]) ++x;
            const RectU32 next{
                first * tileSize, y * tileSize,
                std::min(x * tileSize, pkt.viewportWidth) - first * tileSize,
                std::min(tileSize, pkt.viewportHeight - y * tileSize)};
            damageArea += static_cast<std::size_t>(next.width) * next.height;
            if (damageArea > viewportArea / 3u) return false;
            const auto above = std::find_if(out.begin(), out.end(), [&](const RectU32& prior) {
                return prior.x == next.x && prior.width == next.width && prior.y + prior.height == next.y;
            });
            if (above != out.end()) {
                above->height += next.height;
            } else {
                if (out.size() >= 16u) return false;
                out.push_back(next);
            }
        }
    }
    return true;
}

[[nodiscard]] std::uint64_t VisualNodeKey(VisualNodeId id) noexcept {
    return (static_cast<std::uint64_t>(id.generation) << 32u) | static_cast<std::uint64_t>(id.index);
}

[[nodiscard]] const void* AtlasUploadPixelData(const AtlasDeltaUpload& up) noexcept {
    if (up.sharedFullPixels && !up.sharedFullPixels->empty()) {
        return up.sharedFullPixels->data();
    }
    if (!up.inlinePixels.empty()) {
        return up.inlinePixels.data();
    }
    return nullptr;
}

[[nodiscard]] std::uint32_t PackUnormColorRgba(const Color& c) noexcept {
    auto clampU8 = [](float v) noexcept -> std::uint32_t {
        const float cl = std::clamp(std::isfinite(v) ? v : 0.0f, 0.0f, 1.0f);
        return static_cast<std::uint32_t>(std::lround(cl * 255.0f));
    };
    return (clampU8(c.a) << 24u) |
           (clampU8(c.b) << 16u) |
           (clampU8(c.g) << 8u) |
           clampU8(c.r);
}

[[nodiscard]] Color UnpackPremulColorRgba(std::uint32_t packed) noexcept {
    constexpr float kInv255 = 1.0f / 255.0f;
    const float r = static_cast<float>(packed & 0xFFu) * kInv255;
    const float g = static_cast<float>((packed >> 8u) & 0xFFu) * kInv255;
    const float b = static_cast<float>((packed >> 16u) & 0xFFu) * kInv255;
    const float a = static_cast<float>((packed >> 24u) & 0xFFu) * kInv255;
    return Color{r * a, g * a, b * a, a};
}

[[nodiscard]] std::array<AeroVertex, 4> MakeEffectQuadVertices(
    float x0,
    float y0,
    float x1,
    float y1,
    float u0,
    float vTop,
    float u1,
    float vBot,
    std::uint32_t packedRgba = 0xFFFFFFFFu) noexcept {
    return std::array<AeroVertex, 4>{
        AeroVertex{x0, y0, u0, vTop, packedRgba, 0u, 0u},
        AeroVertex{x1, y0, u1, vTop, packedRgba, 0u, 0u},
        AeroVertex{x1, y1, u1, vBot, packedRgba, 0u, 0u},
        AeroVertex{x0, y1, u0, vBot, packedRgba, 0u, 0u},
    };
}

[[nodiscard]] ScriptBackendView MakeBackendView(
    const ExecutionDomainContext& domains,
    const ProgramImage* image,
    const Interpreter* interp,
    const rs_aot::ProgramDescriptor* aotProg,
    rs_aot::ExecutionContext* aotCtx) noexcept {
    return ScriptBackendView{
        const_cast<ExecutionDomainContext*>(&domains),
        image,
        interp,
        aotProg,
        aotCtx};
}

[[nodiscard]] int SafeFloorToInt(float v, int minVal, int maxVal) noexcept {
    if (!std::isfinite(v)) return minVal;
    const float c = std::clamp(v, static_cast<float>(minVal), static_cast<float>(maxVal));
    return static_cast<int>(std::floor(c));
}

[[nodiscard]] int SafeCeilToInt(float v, int minVal, int maxVal) noexcept {
    if (!std::isfinite(v)) return maxVal;
    const float c = std::clamp(v, static_cast<float>(minVal), static_cast<float>(maxVal));
    return static_cast<int>(std::ceil(c));
}

struct PooledRenderTarget {
    RenderTargetHandle handle{};
    std::uint32_t width = 0u;
    std::uint32_t height = 0u;
    TextureFormat format = TextureFormat::RGBA8_UNORM;
    bool hasStencil = false;
};

} // namespace

class ViewRuntime final : public IView {
public:
    explicit ViewRuntime(const ViewConfig& config)
        : ownedDevice_(config.device)
        , device_(config.device ? config.device.get() : config.nonOwningDevice)
        , resourceStore_(config.resourceStore ? config.resourceStore : std::make_shared<UIResourceStore>())
        , domains_(config.simHeap, config.uiHeap, config.nativeHandles)
        , world_(&domains_.nativeHandles(), resourceStore_.get(), &domains_.uiHeap())
        , drawBuffer_()
        , animEngine_()
        , inputRouter_(&world_, nullptr, &platformHooks_)
        , renderTree_()
        , viewportWidth_(std::max<std::uint32_t>(1u, config.viewportWidth))
        , viewportHeight_(std::max<std::uint32_t>(1u, config.viewportHeight))
        , dpiScale_(std::clamp((std::isfinite(config.dpiScale) && config.dpiScale > 0.0f) ? config.dpiScale : 1.0f, 0.25f, 8.0f))
        , outputEncoding_(config.outputEncoding)
        , paperWhiteNits_(std::clamp(std::isfinite(config.paperWhiteNits) ? config.paperWhiteNits : 80.0f, 10.0f, 10000.0f))
        , clearColor_(config.clearColor)
        , clearMainTarget_(config.clearMainTarget)
        , standaloneSelfBackdropCapture_(config.standaloneSelfBackdropCapture)
        , entryClassName_(config.entryClassName)
        , entryFunctionName_(config.entryFunctionName) {
        bindings_ = std::make_shared<BindingRegistry>();
        renderTree_.SetResourceStore(resourceStore_.get());
        if (device_ && resourceStore_) {
            device_->SetResourceStore(resourceStore_.get());
        }
        for (const std::string& dir : config.assetSearchDirs) {
            if (!dir.empty()) {
                resourceStore_->AddAssetSearchDirectory(dir);
            }
        }
        WireInternalCallbacks();
    }

    ~ViewRuntime() override {
        ReleaseGpuResources();
        ResetLoadedProgramState();
    }

    bool LoadArbc(
        const void* data,
        std::size_t size,
        std::string_view entryClassOrFn,
        std::string_view preferredEntryClass) override {
        std::vector<rs_bc::Module> modules;
        std::string decodeErr;
        if (!DecodeArbcBundle(
                static_cast<const std::uint8_t*>(data),
                size,
                modules,
                /*allowSingleModuleFallback=*/true,
                &decodeErr)) {
            lastError_ = std::move(decodeErr);
            return false;
        }
        rs_rt::RuntimeError linkErr{};
        auto linked = ProgramImage::link(std::move(modules), linkErr, /*verifyModules=*/false);
        if (!linked.has_value()) {
            lastError_ = "ProgramImage::link failed: " + linkErr.message;
            return false;
        }
        return LoadProgramImage(
            std::make_shared<const ProgramImage>(std::move(*linked)),
            entryClassOrFn,
            preferredEntryClass);
    }

    bool LoadArbcFile(
        const std::filesystem::path& filePath,
        std::string_view entryClassOrFn,
        std::string_view preferredEntryClass) override {
        std::ifstream in(filePath, std::ios::binary | std::ios::ate);
        if (!in.is_open()) {
            lastError_ = "LoadArbcFile: cannot open file: " + filePath.string();
            return false;
        }
        const std::streamoff endPos = in.tellg();
        if (endPos <= 0) {
            lastError_ = "LoadArbcFile: empty file: " + filePath.string();
            return false;
        }
        in.seekg(0, std::ios::beg);
        std::vector<std::uint8_t> bytes(static_cast<std::size_t>(endPos));
        if (!in.read(reinterpret_cast<char*>(bytes.data()), endPos)) {
            lastError_ = "LoadArbcFile: read failed: " + filePath.string();
            return false;
        }
        return LoadArbc(bytes.data(), bytes.size(), entryClassOrFn, preferredEntryClass);
    }

    bool LoadProgramImage(
        std::shared_ptr<const ProgramImage> image,
        std::string_view entryClassOrFn,
        std::string_view preferredEntryClass) override {
        if (!image) {
            lastError_ = "LoadProgramImage: null ProgramImage";
            return false;
        }
        ResetLoadedProgramState();
        externalWorld_ = nullptr;
        externalDrawBuffer_ = nullptr;
        inputRouter_.SetWorld(&world_);

        programImage_ = std::move(image);
        preferredEntryClass_ = std::string(preferredEntryClass);
        domains_.registerProgramObservableMetadata(*programImage_);
        domains_.clearDesktopJitInvoker();
        interpreter_ = std::make_unique<Interpreter>(programImage_, domains_.uiHeapPtr());
        domains_.attachInterpreter(*interpreter_, DomainKind::UiPresentation);

        if (!RegisterVisualHostBindings(
                *bindings_,
                world_,
                drawBuffer_,
                animEngine_,
                inputRouter_,
                domains_,
                programImage_.get(),
                interpreter_.get(),
                nullptr,
                &platformHooks_)) {
            lastError_ = "RegisterVisualHostBindings failed (Bytecode mode)";
            return false;
        }

        interpreter_->setBindingRegistry(bindings_);
        if (onInstallStencilJit_) {
            onInstallStencilJit_(programImage_.get(), domains_);
        }
        if (domains_.hasSimStateTypes() || domains_.hasSimCommands()) {
            (void)EnsureSimInterpreter();
        }
        ResolveDispatchSymbols();

        std::string entryHint(entryClassOrFn);
        if (entryHint.empty()) {
            entryHint = !entryFunctionName_.empty() ? entryFunctionName_ : entryClassName_;
        }
        if (!InstantiateAndMountEntry(entryHint)) {
            return false;
        }

        forceRenderSync_ = true;
        Update(0.0);
        return true;
    }

    bool LoadAot(
        const realscript::aot::ProgramDescriptor* descriptor,
        std::string_view entryFunctionOrClass) override {
        if (!descriptor) {
            lastError_ = "LoadAot: null ProgramDescriptor";
            return false;
        }
        ResetLoadedProgramState();
        externalWorld_ = nullptr;
        externalDrawBuffer_ = nullptr;
        inputRouter_.SetWorld(&world_);

        aotDescriptor_ = descriptor;
        domains_.registerAotProgramAttributes(*aotDescriptor_);

        aotPrebuiltTypes_.clear();
        if (aotDescriptor_->types && aotDescriptor_->typeCount > 0u) {
            aotPrebuiltTypes_.reserve(aotDescriptor_->typeCount);
            for (std::uint32_t i = 0u; i < aotDescriptor_->typeCount; ++i) {
                aotPrebuiltTypes_.emplace(aotDescriptor_->types[i].id, &aotDescriptor_->types[i]);
            }
        }
        aotPrebuiltFunctions_.clear();
        if (aotDescriptor_->functions && aotDescriptor_->functionCount > 0u) {
            aotPrebuiltFunctions_.reserve(aotDescriptor_->functionCount);
            for (std::uint32_t i = 0u; i < aotDescriptor_->functionCount; ++i) {
                aotPrebuiltFunctions_.emplace(aotDescriptor_->functions[i].symbolId, &aotDescriptor_->functions[i]);
            }
        }

        rs_rt::ExecutionOptions aotOpts{};
        aotOpts.limits.instructionBudget = 128'000'000u;
        aotOpts.limits.gcWorkBudget = 0u;

        aotContext_ = std::make_unique<rs_aot::ExecutionContext>(
            *aotDescriptor_, domains_.uiHeapPtr(), bindings_, aotOpts,
            &aotPrebuiltTypes_, &aotPrebuiltFunctions_);
        simAotContext_ = std::make_unique<rs_aot::ExecutionContext>(
            *aotDescriptor_, domains_.simHeapPtr(), bindings_, aotOpts,
            &aotPrebuiltTypes_, &aotPrebuiltFunctions_);
        domains_.attachAotContext(*aotContext_, DomainKind::UiPresentation);
        domains_.attachAotContext(*simAotContext_, DomainKind::SimDeterministic);

        if (!RegisterVisualHostBindings(
                *bindings_,
                world_,
                drawBuffer_,
                animEngine_,
                inputRouter_,
                domains_,
                nullptr,
                nullptr,
                aotContext_.get(),
                &platformHooks_)) {
            lastError_ = "RegisterVisualHostBindings failed (AOT mode)";
            return false;
        }

        ResolveDispatchSymbols();

        std::string entryHint(entryFunctionOrClass);
        if (entryHint.empty()) {
            entryHint = !entryFunctionName_.empty() ? entryFunctionName_ : entryClassName_;
        }
        if (!InstantiateAndMountEntry(entryHint)) {
            return false;
        }

        forceRenderSync_ = true;
        Update(0.0);
        return true;
    }

    void AttachVisualWorld(
        VisualWorld* externalWorld,
        DrawingCommandBuffer* externalDrawBuffer) override {
        externalWorld_ = externalWorld;
        externalDrawBuffer_ = externalDrawBuffer;
        VisualWorld& w = ActiveWorld();
        if (resourceStore_ && w.ResourceStore() == nullptr) {
            w.SetResourceStore(resourceStore_.get());
        }
        inputRouter_.SetWorld(&w);
        forceRenderSync_ = true;
        renderTree_.Clear();
    }

    void Resize(std::uint32_t width, std::uint32_t height, float dpiScale) override {
        const std::uint32_t nextW = std::max<std::uint32_t>(1u, width);
        const std::uint32_t nextH = std::max<std::uint32_t>(1u, height);
        const float nextDpi = std::clamp(
            (std::isfinite(dpiScale) && dpiScale > 0.0f) ? dpiScale : dpiScale_,
            0.25f,
            8.0f);
        if (viewportWidth_ != nextW || viewportHeight_ != nextH || std::fabs(dpiScale_ - nextDpi) > 1e-4f) {
            viewportWidth_ = nextW;
            viewportHeight_ = nextH;
            dpiScale_ = nextDpi;
            forceRenderSync_ = true;
        }
    }

    void SetOutputColorEncoding(OutputColorEncoding encoding, float paperWhiteNits) override {
        const float nextNits = std::clamp(
            std::isfinite(paperWhiteNits) ? paperWhiteNits : 80.0f,
            10.0f,
            10000.0f);
        if (outputEncoding_ != encoding || std::fabs(paperWhiteNits_ - nextNits) > 1e-3f) {
            outputEncoding_ = encoding;
            paperWhiteNits_ = nextNits;
            forceRenderSync_ = true;
        }
    }

    void SetClearColor(const Color& color, bool clearMainTarget) noexcept override {
        clearColor_ = color;
        clearMainTarget_ = clearMainTarget;
    }

    void SetStandaloneSelfBackdropCapture(bool enabled) noexcept override {
        standaloneSelfBackdropCapture_ = enabled;
    }

    std::uint32_t Width() const noexcept override { return viewportWidth_; }
    std::uint32_t Height() const noexcept override { return viewportHeight_; }
    float DpiScale() const noexcept override { return dpiScale_; }
    OutputColorEncoding ColorEncoding() const noexcept override { return outputEncoding_; }
    float PaperWhiteNits() const noexcept override { return paperWhiteNits_; }

    void ForceSync() override {
        forceRenderSync_ = true;
    }

    void Update(double dtSeconds) override {
        if (inUpdate_) {
            return;
        }
        struct ScopeGuard {
            bool& f;
            explicit ScopeGuard(bool& v) noexcept : f(v) { f = true; }
            ~ScopeGuard() noexcept { f = false; }
        } guard(inUpdate_);

        const float dt = (dtSeconds > 0.0 && std::isfinite(dtSeconds))
            ? static_cast<float>(dtSeconds)
            : 0.0f;

        VisualWorld& w = ActiveWorld();
        DrawingCommandBuffer& db = ActiveDrawBuffer();
        const bool hasScript = (programImage_ != nullptr || aotDescriptor_ != nullptr);

        // 1. Optional Sim tick + [SimCommand] flush
        bool simUpdated = false;
        if (simTickCallback_) {
            domains_.setActiveDomain(DomainKind::SimDeterministic);
            simTickCallback_(dt);
            domains_.setActiveDomain(DomainKind::UiPresentation);
            simUpdated = true;
        }
        if (hasScript && simObject_.valid() && dt > 0.0f) {
            if (symbols_.simAdvanceTick != 0u) {
                const DomainKind prev = domains_.activeDomain();
                domains_.setActiveDomain(DomainKind::SimDeterministic);
                const UnifiedValue args[2]{UnifiedValue{simObject_}, UnifiedValue{FloatValue{dt}}};
                if (InvokeSymbol(symbols_.simAdvanceTick, rs_rt::ValueSpan{args, 2u}, nullptr, DomainKind::SimDeterministic)) {
                    pendingScriptSync_ = true;
                    simUpdated = true;
                }
                domains_.setActiveDomain(prev);
            } else if (InvokeScriptMethod(simObject_, "AdvanceTick", {UnifiedValue{FloatValue{dt}}}, nullptr, DomainKind::SimDeterministic)) {
                simUpdated = true;
            }
        }
        if (hasScript) {
            simUpdated |= FlushPendingSimCommands(true);
        }

        // 2. Queued input flush
        std::size_t flushedInput = 0u;
        if (inputRouter_.HasPendingEvents()) {
            flushedInput = inputRouter_.FlushQueuedEvents();
        }
        if (hasScript) {
            simUpdated |= FlushPendingSimCommands(true);
        }

        if (hasScript && simUpdated && rootObject_.valid()) {
            if (symbols_.rootSyncHudFromSim != 0u) {
                const DomainKind prev = domains_.activeDomain();
                domains_.setActiveDomain(DomainKind::UiPresentation);
                const UnifiedValue args[1]{UnifiedValue{rootObject_}};
                if (InvokeSymbol(symbols_.rootSyncHudFromSim, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation)) {
                    pendingScriptSync_ = true;
                }
                domains_.setActiveDomain(prev);
            } else {
                (void)InvokeScriptMethod(rootObject_, "SyncHudFromSim", {}, nullptr, DomainKind::UiPresentation);
            }
        }

        bool ranStepGame = false;
        if (hasScript && dt > 0.0f) {
            if (symbols_.stepGame != 0u && rootObject_.valid()) {
                const UnifiedValue args[2]{UnifiedValue{rootObject_}, UnifiedValue{FloatValue{dt}}};
                ranStepGame = InvokeSymbol(symbols_.stepGame, rs_rt::ValueSpan{args, 2u}, nullptr, DomainKind::UiPresentation);
            }
            if (symbols_.bindingStepFrameTicks != 0u) {
                const UnifiedValue args[1]{UnifiedValue{FloatValue{dt}}};
                (void)InvokeSymbol(symbols_.bindingStepFrameTicks, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
            }
        }

        // 3. Track B + BindingEngine + Animations + Visual Extensions
        const std::size_t trackBCount = w.FlushTrackB();
        for (const auto& ext : w.Extensions()) {
            if (!ext) {
                continue;
            }
            bool extReqSync = false;
            (void)ext->Step(w, dt > 0.0f ? dt : 0.0f, extReqSync);
            if (extReqSync) {
                pendingScriptSync_ = true;
            }
        }
        if (hasScript) {
            const bool observableChanged =
                !hasFlushedBindings_ || (domains_.globalObservableEpoch() != lastFlushedObservableEpoch_);
            if (observableChanged || pendingScriptSync_ || scriptWakeRequested_ || simUpdated ||
                flushedInput > 0u || ranStepGame || trackBCount > 0u || forceRenderSync_) {
                FlushBindings();
            }
            const std::size_t tasksStepped = domains_.stepAllUiTasks(interpreter_.get(), aotContext_.get());
            if (animEngine_.Tick(dt, w) || tasksStepped > 0u || animEngine_.LastTickNeededScriptSync() ||
                pendingScriptSync_ || scriptWakeRequested_) {
                FlushBindings();
            }
        } else {
            (void)animEngine_.Tick(dt, w);
        }

        // 4. Layout pass in logical DIPs
        const float logicalW = std::max(1.0f, static_cast<float>(viewportWidth_) / dpiScale_);
        const float logicalH = std::max(1.0f, static_cast<float>(viewportHeight_) / dpiScale_);
        const Size targetVp{logicalW, logicalH};
        const bool scriptVpChanged = (lastNotifiedViewport_ != targetVp);
        const bool vpChanged = scriptVpChanged || (w.LastLayoutViewport() != targetVp);
        const bool hadDirtyBefore = w.HasAnyDirty();
        if (forceRenderSync_ || vpChanged || w.HasLayoutOrTransformDirty()) {
            const std::int32_t prevEpoch = w.LayoutSizeEpoch();
            w.UpdateLayout(logicalW, logicalH);
            if (hasScript && scriptVpChanged && rootObject_.valid()) {
                lastNotifiedViewport_ = targetVp;
                (void)InvokeScriptMethod(
                    rootObject_,
                    "OnHostViewportResized",
                    {UnifiedValue{FloatValue{logicalW}}, UnifiedValue{FloatValue{logicalH}}},
                    nullptr,
                    DomainKind::UiPresentation);
            } else if (hasScript && rootObject_.valid()) {
                lastNotifiedViewport_ = targetVp;
            }
            if (hasScript && (w.LayoutSizeEpoch() != prevEpoch || vpChanged || pendingScriptSync_ || scriptWakeRequested_)) {
                FlushBindingsPostLayout();
            }
            if (w.FlushTrackB() > 0u || w.HasLayoutOrTransformDirty()) {
                w.UpdateLayout(logicalW, logicalH);
                if (hasScript) {
                    FlushBindingsPostLayout();
                }
                if (w.HasLayoutOrTransformDirty()) {
                    w.UpdateLayout(logicalW, logicalH);
                }
            }
        }

        const bool drawUpdated = hasScript ? DispatchPendingCanvasDraws() : false;
        const std::uint64_t curFontEvictionGen = (resourceStore_ != nullptr)
            ? ((resourceStore_->TryFonts() != nullptr)
                ? resourceStore_->TryFonts()->EvictionGeneration()
                : resourceStore_->Fonts().EvictionGeneration())
            : FontAtlas::Instance().EvictionGeneration();
        const bool fontAtlasEvicted = (renderTree_.SyncedFontEvictionGeneration() != curFontEvictionGen);
        const bool needTreeSync = forceRenderSync_ || drawUpdated || vpChanged || hadDirtyBefore ||
                                  fontAtlasEvicted || w.HasAnyDirty() ||
                                  (renderTree_.NodeCount() == 0u && w.Root().IsValid());
        if (needTreeSync || !std::atomic_load(&publishedPacket_)) {
            renderTree_.SetRootDpiScale(dpiScale_);
            renderTree_.SetResourceStore(resourceStore_.get());
            renderTree_.SetUseGpuVectorStencil(device_ == nullptr || device_->Caps().supportsGpuVectorStencil);
            VisualRenderAdapter adapter;
            if (forceRenderSync_) {
                renderTree_.Clear();
            }
            (void)adapter.SyncPagedRenderTree(w, &db, renderTree_, resourceStore_.get());
            (void)BuildRenderPacket();
            forceRenderSync_ = false;
        }
    }

    std::shared_ptr<const RenderFramePacket> BuildRenderPacket() override {
        renderTree_.SetRootDpiScale(dpiScale_);
        renderTree_.SetResourceStore(resourceStore_.get());

        RenderFramePacketBuildDesc desc{};
        desc.frameSequence = ++packetSequence_;
        desc.viewportWidth = viewportWidth_;
        desc.viewportHeight = viewportHeight_;
        desc.dpiScale = dpiScale_;
        desc.outputEncoding = outputEncoding_;
        desc.paperWhiteNits = paperWhiteNits_;
        desc.clearColor = clearColor_;

        std::shared_ptr<const RenderFramePacket> pkt;
        {
            std::lock_guard<std::mutex> lock(packetBuildMutex_);
            std::shared_ptr<RenderFramePacket> mutablePkt;
            for (auto& slotPkt : packetPool_) {
                if (!slotPkt) {
                    slotPkt = std::make_shared<RenderFramePacket>();
                    mutablePkt = slotPkt;
                    break;
                }
                if (slotPkt.use_count() == 1) {
                    mutablePkt = slotPkt;
                    break;
                }
            }
            if (!mutablePkt) {
                mutablePkt = std::make_shared<RenderFramePacket>();
            }
            RenderFramePacketBuilder::BuildInto(*mutablePkt, renderTree_, desc, &atlasTracker_);
            for (const AtlasDeltaUpload& up : mutablePkt->atlasUploads) {
                if (up.target == AtlasUploadTarget::UnifiedUiAtlas && up.isFullReplace) {
                    pendingAtlasUploads_.erase(
                        std::remove_if(
                            pendingAtlasUploads_.begin(),
                            pendingAtlasUploads_.end(),
                            [](const AtlasDeltaUpload& prev) {
                                return prev.target == AtlasUploadTarget::UnifiedUiAtlas;
                            }),
                        pendingAtlasUploads_.end());
                }
                pendingAtlasUploads_.push_back(up);
            }
            for (std::uint32_t rel : mutablePkt->releasedImageSlots) {
                pendingReleasedSlots_.push_back(rel);
            }
            pkt = std::move(mutablePkt);
        }
        std::atomic_store(&publishedPacket_, pkt);
        return pkt;
    }

    std::shared_ptr<const RenderFramePacket> LatestPacket() const noexcept override {
        return std::atomic_load(&publishedPacket_);
    }

    bool NeedsOffscreen() const noexcept override {
        const auto pkt = std::atomic_load(&publishedPacket_);
        return pkt && pkt->NeedsOffscreen();
    }

    void RenderOffscreen(
        const NativeCommandContext& cmdCtx,
        TextureHandle optSceneColor) override {
        if (!device_) {
            return;
        }
        std::shared_ptr<const RenderFramePacket> pkt = std::atomic_load(&publishedPacket_);
        if (!pkt) {
            pkt = BuildRenderPacket();
        }
        if (!pkt) {
            return;
        }

        std::lock_guard<std::mutex> gpuLock(gpuMutex_);
        if (!device_) {
            return;
        }
        passResolvedTextures_.assign(pkt->offscreenPasses.size(), TextureHandle::Invalid());

        if (pkt->offscreenPasses.empty()) {
            return;
        }

        SyncGpuAtlasAndTexturesLocked();
        UploadPacketGeometryLocked(*pkt);

        const std::uint32_t vpW = std::max<std::uint32_t>(1u, pkt->viewportWidth);
        const std::uint32_t vpH = std::max<std::uint32_t>(1u, pkt->viewportHeight);
        const float effDpiScale = std::clamp(
            (std::isfinite(pkt->dpiScale) && pkt->dpiScale > 0.0f) ? pkt->dpiScale : 1.0f,
            0.25f,
            8.0f);
        const bool originTopLeft = device_->Caps().textureOriginTopLeft;
        const TextureHandle whiteFallback = EnsureFallbackWhiteTexLocked();

        std::uint32_t capturedPrefixUpToBatch = 0u;
        std::size_t capturedMainItemCursor = 0u;
        bool standaloneSceneCaptured = false;
        std::vector<bool> passEvaluated(pkt->offscreenPasses.size(), false);

        auto evalPass = [&](auto& self, std::size_t passIdx) -> void {
            if (passIdx >= pkt->offscreenPasses.size() || passEvaluated[passIdx]) {
                return;
            }
            passEvaluated[passIdx] = true;
            const OffscreenPassNode& pass = pkt->offscreenPasses[passIdx];
            if (pass.effectKind == UIEffectKind::BackdropBlur) {
                const int bx0 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                    ? SafeFloorToInt(pass.maskDestRect.x, 0, static_cast<int>(vpW))
                    : static_cast<int>(std::min(pass.boundsPx.x, vpW));
                const int by0 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                    ? SafeFloorToInt(pass.maskDestRect.y, 0, static_cast<int>(vpH))
                    : static_cast<int>(std::min(pass.boundsPx.y, vpH));
                const int bx1 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                    ? SafeCeilToInt(pass.maskDestRect.x + pass.maskDestRect.width, bx0, static_cast<int>(vpW))
                    : static_cast<int>(std::min(pass.boundsPx.x + pass.boundsPx.width, vpW));
                const int by1 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                    ? SafeCeilToInt(pass.maskDestRect.y + pass.maskDestRect.height, by0, static_cast<int>(vpH))
                    : static_cast<int>(std::min(pass.boundsPx.y + pass.boundsPx.height, vpH));
                if (bx1 <= bx0 || by1 <= by0) {
                    return;
                }
                const std::uint32_t bw = static_cast<std::uint32_t>(bx1 - bx0);
                const std::uint32_t bh = static_cast<std::uint32_t>(by1 - by0);

                PooledRenderTarget& outRt = EnsurePassResultRtLocked(passIdx, vpW, vpH);
                if (!outRt.handle.IsValid()) {
                    return;
                }

                TextureHandle srcSceneTex = optSceneColor;
                if (!srcSceneTex.IsValid() && standaloneSelfBackdropCapture_) {
                    // Render preceding mainPassItems (batches + earlier offscreen/backdrop composites) into pooled standaloneSceneRt_
                    if (EnsurePooledRtLocked(standaloneSceneRt_, vpW, vpH, device_->Caps().supportsGpuVectorStencil)) {
                        if (!pkt->mainPassItems.empty()) {
                            std::size_t targetMainItemIdx = pkt->mainPassItems.size();
                            for (std::size_t mi = capturedMainItemCursor; mi < pkt->mainPassItems.size(); ++mi) {
                                const MainPassDrawItem& item = pkt->mainPassItems[mi];
                                if (item.kind == MainPassOpKind::CompositeBackdropBlur &&
                                    item.index == static_cast<std::uint32_t>(passIdx)) {
                                    targetMainItemIdx = mi;
                                    break;
                                }
                            }
                            if (!standaloneSceneCaptured || capturedMainItemCursor < targetMainItemIdx) {
                                for (std::size_t mi = capturedMainItemCursor; mi < targetMainItemIdx; ++mi) {
                                    const MainPassDrawItem& item = pkt->mainPassItems[mi];
                                    if (item.kind == MainPassOpKind::CompositeOffscreenPass ||
                                        item.kind == MainPassOpKind::CompositeBackdropBlur) {
                                        self(self, item.index);
                                    }
                                }
                                ClearDesc clearDesc{};
                                clearDesc.clearColor = !standaloneSceneCaptured;
                                clearDesc.color = clearColor_;
                                device_->BeginOffscreenPass(cmdCtx, standaloneSceneRt_.handle, clearDesc);
                                for (std::size_t mi = capturedMainItemCursor; mi < targetMainItemIdx; ++mi) {
                                    const MainPassDrawItem& item = pkt->mainPassItems[mi];
                                    if (item.kind == MainPassOpKind::DrawBatch) {
                                        if (item.index < pkt->mainBatches.size()) {
                                            IssuePacketBatchLocked(cmdCtx, *pkt, pkt->mainBatches[item.index], vpW, vpH);
                                        }
                                    } else if (item.kind == MainPassOpKind::CompositeOffscreenPass) {
                                        DrawCompositePassLocked(cmdCtx, *pkt, item.index, false, vpW, vpH, originTopLeft, whiteFallback);
                                    } else if (item.kind == MainPassOpKind::CompositeBackdropBlur) {
                                        DrawCompositePassLocked(cmdCtx, *pkt, item.index, true, vpW, vpH, originTopLeft, whiteFallback);
                                    }
                                }
                                device_->EndOffscreenPass(cmdCtx, standaloneSceneRt_.handle);
                                capturedMainItemCursor = targetMainItemIdx;
                                standaloneSceneCaptured = true;
                            }
                        } else if (!standaloneSceneCaptured || capturedPrefixUpToBatch < pass.mainBatchInsertionIndex) {
                            ClearDesc clearDesc{};
                            clearDesc.clearColor = !standaloneSceneCaptured;
                            clearDesc.color = clearColor_;
                            device_->BeginOffscreenPass(cmdCtx, standaloneSceneRt_.handle, clearDesc);
                            for (std::uint32_t b = capturedPrefixUpToBatch;
                                 b < pass.mainBatchInsertionIndex && b < pkt->mainBatches.size();
                                 ++b) {
                                IssuePacketBatchLocked(cmdCtx, *pkt, pkt->mainBatches[b], vpW, vpH);
                            }
                            device_->EndOffscreenPass(cmdCtx, standaloneSceneRt_.handle);
                            capturedPrefixUpToBatch = pass.mainBatchInsertionIndex;
                            standaloneSceneCaptured = true;
                        }
                        srcSceneTex = device_->GetRenderTargetTexture(standaloneSceneRt_.handle);
                    }
                }

                if (!srcSceneTex.IsValid()) {
                    // Engine mode with optSceneColor == nullptr: zero-stall frosted-tint fallback
                    Color tint = pass.effectColor;
                    if (tint.a <= 0.004f) {
                        tint = Color{0.12f, 0.16f, 0.22f, 0.55f};
                    }
                    tint = Color{tint.r * tint.a, tint.g * tint.a, tint.b * tint.a, tint.a};
                    ClearDesc tintClr{tint, true};
                    device_->BeginOffscreenPass(cmdCtx, outRt.handle, tintClr);
                    device_->EndOffscreenPass(cmdCtx, outRt.handle);
                    passResolvedTextures_[passIdx] = device_->GetRenderTargetTexture(outRt.handle);
                    return;
                }

                // Pure GPU 1/2 -> 1/4 -> 1/8 Kawase/Gaussian blur pyramid
                if (!EnsurePooledRtLocked(backdropCropRt_, bw, bh)) {
                    return;
                }
                const RectU32 cropRect{
                    static_cast<std::uint32_t>(bx0),
                    static_cast<std::uint32_t>(by0),
                    bw,
                    bh};
                device_->CopyBackdropRegion(cmdCtx, srcSceneTex, cropRect, backdropCropRt_.handle);
                TextureHandle curTex = device_->GetRenderTargetTexture(backdropCropRt_.handle);
                std::uint32_t curW = bw;
                std::uint32_t curH = bh;

                const std::uint32_t hw = std::max<std::uint32_t>(1u, (bw + 1u) / 2u);
                const std::uint32_t qw = std::max<std::uint32_t>(1u, (hw + 1u) / 2u);
                const std::uint32_t ew = std::max<std::uint32_t>(1u, (qw + 1u) / 2u);
                const std::uint32_t hh = std::max<std::uint32_t>(1u, (bh + 1u) / 2u);
                const std::uint32_t qh = std::max<std::uint32_t>(1u, (hh + 1u) / 2u);
                const std::uint32_t eh = std::max<std::uint32_t>(1u, (qh + 1u) / 2u);

                auto runPyramidStep = [&](PooledRenderTarget& dst, std::uint32_t dw, std::uint32_t dh, std::uint8_t mode, float px, float py, float tx, float ty) {
                    if (!EnsurePooledRtLocked(dst, dw, dh)) return false;
                    EffectUniformParams ep{};
                    ep.passMode = mode;
                    ep.texelSizeX = tx;
                    ep.texelSizeY = ty;
                    ep.paramX = px;
                    ep.paramY = py;
                    ep.uvMinX = 0.0f;
                    ep.uvMinY = 0.0f;
                    ep.uvMaxX = 1.0f;
                    ep.uvMaxY = 1.0f;
                    device_->BeginOffscreenPass(cmdCtx, dst.handle, ClearDesc{Color{0, 0, 0, 0}, true});
                    DrawEffectQuadLocked(
                        cmdCtx,
                        0.0f,
                        0.0f,
                        static_cast<float>(dw),
                        static_cast<float>(dh),
                        0.0f,
                        originTopLeft ? 0.0f : 1.0f,
                        1.0f,
                        originTopLeft ? 1.0f : 0.0f,
                        dw,
                        dh,
                        curTex,
                        whiteFallback,
                        BlendingMode::Normal,
                        ep);
                    device_->EndOffscreenPass(cmdCtx, dst.handle);
                    curTex = device_->GetRenderTargetTexture(dst.handle);
                    curW = dw;
                    curH = dh;
                    return true;
                };

                // Adaptive GPU Kawase/Gaussian blur pyramid: scales smoothly from tiny radii to heavy acrylic blur
                const float bdWs = (std::isfinite(pass.worldScale) && pass.worldScale > 0.0f) ? pass.worldScale : 1.0f;
                const float effRadiusPx = std::clamp(pass.radiusPx * bdWs * effDpiScale, 0.5f, 256.0f);
                if (effRadiusPx <= 12.0f) {
                    (void)runPyramidStep(halfBlurRts_[0], hw, hh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    const float rHalf = std::clamp(effRadiusPx * 0.5f, 0.5f, 16.0f);
                    (void)runPyramidStep(halfBlurRts_[1], hw, hh, 1u, rHalf, 1.0f, 1.0f / static_cast<float>(hw), 0.0f);
                    (void)runPyramidStep(halfBlurRts_[0], hw, hh, 1u, rHalf, 1.0f, 0.0f, 1.0f / static_cast<float>(hh));
                } else if (effRadiusPx <= 28.0f) {
                    (void)runPyramidStep(halfBlurRts_[0], hw, hh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    (void)runPyramidStep(quarterBlurRts_[0], qw, qh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    const float rQuarter = std::clamp(effRadiusPx * 0.25f, 0.5f, 24.0f);
                    (void)runPyramidStep(quarterBlurRts_[1], qw, qh, 1u, rQuarter, 1.0f, 1.0f / static_cast<float>(qw), 0.0f);
                    (void)runPyramidStep(quarterBlurRts_[0], qw, qh, 1u, rQuarter, 1.0f, 0.0f, 1.0f / static_cast<float>(qh));
                    (void)runPyramidStep(halfBlurRts_[1], hw, hh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                } else {
                    (void)runPyramidStep(halfBlurRts_[0], hw, hh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    (void)runPyramidStep(quarterBlurRts_[0], qw, qh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    (void)runPyramidStep(eighthBlurRts_[0], ew, eh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    const float rEighth = std::clamp(effRadiusPx * 0.125f, 1.0f, 32.0f);
                    (void)runPyramidStep(eighthBlurRts_[1], ew, eh, 1u, rEighth, 1.0f, 1.0f / static_cast<float>(ew), 0.0f);
                    (void)runPyramidStep(eighthBlurRts_[0], ew, eh, 1u, rEighth, 1.0f, 0.0f, 1.0f / static_cast<float>(eh));
                    (void)runPyramidStep(quarterBlurRts_[1], qw, qh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                    (void)runPyramidStep(halfBlurRts_[1], hw, hh, 10u, 1.0f, 1.0f, 0.5f / static_cast<float>(curW), 0.5f / static_cast<float>(curH));
                }

                // Composite blurred crop (+ optional tint) into outRt at [bx0..bx1, by0..by1] in (vpW, vpH) space
                device_->BeginOffscreenPass(cmdCtx, outRt.handle, ClearDesc{Color{0, 0, 0, 0}, true});
                EffectUniformParams finEp{};
                finEp.passMode = (pass.effectColor.a > 0.004f) ? 4u : 0u;
                finEp.paramX = (finEp.passMode == 4u) ? std::clamp(pass.effectColor.a, 0.0f, 1.0f) : 1.0f;
                finEp.paramY = 1.0f;
                finEp.uvMinX = 0.0f;
                finEp.uvMinY = 0.0f;
                finEp.uvMaxX = 1.0f;
                finEp.uvMaxY = 1.0f;
                const std::uint32_t tintOpaque = PackUnormColorRgba(Color{pass.effectColor.r, pass.effectColor.g, pass.effectColor.b, 1.0f});
                DrawEffectQuadLocked(
                    cmdCtx,
                    static_cast<float>(bx0),
                    static_cast<float>(by0),
                    static_cast<float>(bx1),
                    static_cast<float>(by1),
                    0.0f,
                    originTopLeft ? 0.0f : 1.0f,
                    1.0f,
                    originTopLeft ? 1.0f : 0.0f,
                    vpW,
                    vpH,
                    curTex,
                    whiteFallback,
                    BlendingMode::Normal,
                    finEp,
                    (finEp.passMode == 4u) ? tintOpaque : 0xFFFFFFFFu);
                device_->EndOffscreenPass(cmdCtx, outRt.handle);
                passResolvedTextures_[passIdx] = device_->GetRenderTargetTexture(outRt.handle);
                return;
            }

            // Subtree Effect Passes: Blur, DropShadow, OpacityMask, Pixelate, Tint, ChromaticAberration, Saturation
            if (pass.offscreenBatchCount == 0u && pass.passItems.empty()) {
                return;
            }
            // Resolve any nested child passes first into their own passResultRts_ so scratch RTs never alias.
            for (const MainPassDrawItem& item : pass.passItems) {
                if (item.kind == MainPassOpKind::CompositeOffscreenPass ||
                    item.kind == MainPassOpKind::CompositeBackdropBlur) {
                    self(self, item.index);
                }
            }

            const RectU32& pb = (pass.paddedBoundsPx.width > 0u && pass.paddedBoundsPx.height > 0u)
                ? pass.paddedBoundsPx
                : pass.boundsPx;
            const int cx0 = static_cast<int>(std::min(pb.x, vpW));
            const int cy0 = static_cast<int>(std::min(pb.y, vpH));
            const int cx1 = static_cast<int>(std::min(pb.x + pb.width, vpW));
            const int cy1 = static_cast<int>(std::min(pb.y + pb.height, vpH));
            if (cx1 <= cx0 || cy1 <= cy0) {
                return;
            }

            if (!EnsurePooledRtLocked(effectOrigRt_, vpW, vpH, device_->Caps().supportsGpuVectorStencil) ||
                !EnsurePooledRtLocked(effectPingRt_, vpW, vpH) ||
                !EnsurePooledRtLocked(effectPongRt_, vpW, vpH)) {
                return;
            }
            PooledRenderTarget& outRt = EnsurePassResultRtLocked(passIdx, vpW, vpH);
            if (!outRt.handle.IsValid()) {
                return;
            }

            device_->BeginOffscreenPass(cmdCtx, effectOrigRt_.handle, ClearDesc{Color{0, 0, 0, 0}, true, pkt->hasAnyStencilOps});
            if (!pass.passItems.empty()) {
                for (const MainPassDrawItem& item : pass.passItems) {
                    if (item.kind == MainPassOpKind::DrawBatch) {
                        if (item.index < pkt->offscreenBatches.size()) {
                            IssuePacketBatchLocked(cmdCtx, *pkt, pkt->offscreenBatches[item.index], vpW, vpH);
                        }
                    } else if (item.kind == MainPassOpKind::CompositeOffscreenPass) {
                        DrawCompositePassLocked(cmdCtx, *pkt, item.index, false, vpW, vpH, originTopLeft, whiteFallback);
                    } else if (item.kind == MainPassOpKind::CompositeBackdropBlur) {
                        DrawCompositePassLocked(cmdCtx, *pkt, item.index, true, vpW, vpH, originTopLeft, whiteFallback);
                    }
                }
            } else {
                const std::uint32_t batchEnd = std::min<std::uint32_t>(
                    pass.firstOffscreenBatchIndex + pass.offscreenBatchCount,
                    static_cast<std::uint32_t>(pkt->offscreenBatches.size()));
                for (std::uint32_t b = pass.firstOffscreenBatchIndex; b < batchEnd; ++b) {
                    IssuePacketBatchLocked(cmdCtx, *pkt, pkt->offscreenBatches[b], vpW, vpH);
                }
            }
            device_->EndOffscreenPass(cmdCtx, effectOrigRt_.handle);

            const TextureHandle origTex = device_->GetRenderTargetTexture(effectOrigRt_.handle);
            const TextureHandle pingTex = device_->GetRenderTargetTexture(effectPingRt_.handle);
            const TextureHandle pongTex = device_->GetRenderTargetTexture(effectPongRt_.handle);

            const float fx0 = static_cast<float>(cx0);
            const float fy0 = static_cast<float>(cy0);
            const float fx1 = static_cast<float>(cx1);
            const float fy1 = static_cast<float>(cy1);
            const float fVpW = static_cast<float>(vpW);
            const float fVpH = static_cast<float>(vpH);
            const float u0 = fx0 / fVpW;
            const float u1 = fx1 / fVpW;
            const float vTop = originTopLeft ? (fy0 / fVpH) : (1.0f - fy0 / fVpH);
            const float vBot = originTopLeft ? (fy1 / fVpH) : (1.0f - fy1 / fVpH);
            const float uvMinX = (fx0 + 0.5f) / fVpW;
            const float uvMaxX = std::max(uvMinX, (fx1 - 0.5f) / fVpW);
            const float uvMinY = originTopLeft ? ((fy0 + 0.5f) / fVpH) : (1.0f - (fy1 - 0.5f) / fVpH);
            const float uvMaxY = originTopLeft ? std::max(uvMinY, (fy1 - 0.5f) / fVpH) : std::max(uvMinY, 1.0f - (fy0 + 0.5f) / fVpH);

            auto runEffectStage = [&](RenderTargetHandle dstRt, TextureHandle srcT, TextureHandle auxT, const EffectUniformParams& ep, std::uint32_t colorRgba = 0xFFFFFFFFu) {
                device_->BeginOffscreenPass(cmdCtx, dstRt, ClearDesc{Color{0, 0, 0, 0}, true});
                DrawEffectQuadLocked(cmdCtx, fx0, fy0, fx1, fy1, u0, vTop, u1, vBot, vpW, vpH, srcT, auxT, BlendingMode::Normal, ep, colorRgba);
                device_->EndOffscreenPass(cmdCtx, dstRt);
            };

            const float passWs = (std::isfinite(pass.worldScale) && pass.worldScale > 0.0f) ? pass.worldScale : 1.0f;
            const float physScale = passWs * effDpiScale;

            auto runAdaptiveSeparableBlur = [&](RenderTargetHandle dstRt, float rPx, float outAlphaScale) {
                const std::uint32_t outCol = PackUnormColorRgba(Color{1.0f, 1.0f, 1.0f, std::clamp(outAlphaScale, 0.0f, 1.0f)});
                const std::uint32_t bw = static_cast<std::uint32_t>(cx1 - cx0);
                const std::uint32_t bh = static_cast<std::uint32_t>(cy1 - cy0);
                if (rPx <= 12.0f || bw < 8u || bh < 8u) {
                    EffectUniformParams hp{};
                    hp.passMode = 1u;
                    hp.texelSizeX = 1.0f / fVpW;
                    hp.texelSizeY = 0.0f;
                    hp.paramX = rPx;
                    hp.paramY = 1.0f;
                    hp.uvMinX = uvMinX;
                    hp.uvMinY = uvMinY;
                    hp.uvMaxX = uvMaxX;
                    hp.uvMaxY = uvMaxY;
                    runEffectStage(effectPingRt_.handle, origTex, whiteFallback, hp);

                    EffectUniformParams vp = hp;
                    vp.texelSizeX = 0.0f;
                    vp.texelSizeY = 1.0f / fVpH;
                    runEffectStage(dstRt, pingTex, whiteFallback, vp, outCol);
                    return;
                }

                const std::uint32_t hw = std::max<std::uint32_t>(1u, (bw + 1u) / 2u);
                const std::uint32_t hh = std::max<std::uint32_t>(1u, (bh + 1u) / 2u);
                const std::uint32_t qw = std::max<std::uint32_t>(1u, (hw + 1u) / 2u);
                const std::uint32_t qh = std::max<std::uint32_t>(1u, (hh + 1u) / 2u);
                const std::uint32_t ew = std::max<std::uint32_t>(1u, (qw + 1u) / 2u);
                const std::uint32_t eh = std::max<std::uint32_t>(1u, (qh + 1u) / 2u);

                // Use fixed viewport-proportional pooled RTs so multiple BlurEffect passes with
                // different/animated bounds NEVER recreate FBOs or trigger glCheckFramebufferStatus stalls!
                const std::uint32_t poolHw = std::max<std::uint32_t>(hw, (vpW + 1u) / 2u);
                const std::uint32_t poolHh = std::max<std::uint32_t>(hh, (vpH + 1u) / 2u);
                const std::uint32_t poolQw = std::max<std::uint32_t>(qw, (poolHw + 1u) / 2u);
                const std::uint32_t poolQh = std::max<std::uint32_t>(qh, (poolHh + 1u) / 2u);
                const std::uint32_t poolEw = std::max<std::uint32_t>(ew, (poolQw + 1u) / 2u);
                const std::uint32_t poolEh = std::max<std::uint32_t>(eh, (poolQh + 1u) / 2u);

                // First downsample [cx0..cx1, cy0..cy1] of origTex into [0..hw, 0..hh] of halfBlurRts_[0]
                if (!EnsurePooledRtLocked(halfBlurRts_[0], poolHw, poolHh)) {
                    return;
                }
                {
                    EffectUniformParams ds0{};
                    ds0.passMode = 10u;
                    ds0.texelSizeX = 0.5f / fVpW;
                    ds0.texelSizeY = 0.5f / fVpH;
                    ds0.paramX = 0.0f; // SampleEffectInBounds so transparent outer padding does not smear
                    ds0.paramY = 1.0f;
                    ds0.uvMinX = fx0 / fVpW;
                    ds0.uvMaxX = fx1 / fVpW;
                    ds0.uvMinY = std::min(vTop, vBot);
                    ds0.uvMaxY = std::max(vTop, vBot);
                    device_->BeginOffscreenPass(cmdCtx, halfBlurRts_[0].handle, ClearDesc{Color{0, 0, 0, 0}, true});
                    DrawEffectQuadLocked(
                        cmdCtx, 0.0f, 0.0f, static_cast<float>(hw), static_cast<float>(hh),
                        u0, vTop, u1, vBot, poolHw, poolHh, origTex, whiteFallback, BlendingMode::Normal, ds0);
                    device_->EndOffscreenPass(cmdCtx, halfBlurRts_[0].handle);
                }

                TextureHandle curTex = device_->GetRenderTargetTexture(halfBlurRts_[0].handle);
                std::uint32_t curW = hw;
                std::uint32_t curH = hh;
                std::uint32_t curRtW = poolHw;
                std::uint32_t curRtH = poolHh;

                auto runPyrStep = [&](
                    PooledRenderTarget& dst,
                    std::uint32_t dstRtW,
                    std::uint32_t dstRtH,
                    std::uint32_t dw,
                    std::uint32_t dh,
                    std::uint8_t mode,
                    float px,
                    float tx,
                    float ty) {
                    if (!EnsurePooledRtLocked(dst, dstRtW, dstRtH)) return false;
                    const float fCurRtW = static_cast<float>(curRtW);
                    const float fCurRtH = static_cast<float>(curRtH);
                    const float srcU1 = static_cast<float>(curW) / fCurRtW;
                    const float srcVTop = originTopLeft ? 0.0f : 1.0f;
                    const float srcVBot = originTopLeft
                        ? (static_cast<float>(curH) / fCurRtH)
                        : (1.0f - static_cast<float>(curH) / fCurRtH);
                    EffectUniformParams ep{};
                    ep.passMode = mode;
                    ep.texelSizeX = tx;
                    ep.texelSizeY = ty;
                    ep.paramX = px;
                    ep.paramY = 1.0f;
                    ep.uvMinX = 0.5f / fCurRtW;
                    ep.uvMaxX = std::max(ep.uvMinX, (static_cast<float>(curW) - 0.5f) / fCurRtW);
                    ep.uvMinY = originTopLeft
                        ? (0.5f / fCurRtH)
                        : (1.0f - (static_cast<float>(curH) - 0.5f) / fCurRtH);
                    ep.uvMaxY = originTopLeft
                        ? std::max(ep.uvMinY, (static_cast<float>(curH) - 0.5f) / fCurRtH)
                        : std::max(ep.uvMinY, 1.0f - 0.5f / fCurRtH);
                    device_->BeginOffscreenPass(cmdCtx, dst.handle, ClearDesc{Color{0, 0, 0, 0}, true});
                    DrawEffectQuadLocked(
                        cmdCtx, 0.0f, 0.0f, static_cast<float>(dw), static_cast<float>(dh),
                        0.0f, srcVTop, srcU1, srcVBot,
                        dstRtW, dstRtH, curTex, whiteFallback, BlendingMode::Normal, ep);
                    device_->EndOffscreenPass(cmdCtx, dst.handle);
                    curTex = device_->GetRenderTargetTexture(dst.handle);
                    curW = dw;
                    curH = dh;
                    curRtW = dstRtW;
                    curRtH = dstRtH;
                    return true;
                };

                if (rPx <= 24.0f || qw < 4u || qh < 4u) {
                    const float rHalf = std::clamp(rPx * 0.5f, 0.5f, 12.0f);
                    (void)runPyrStep(halfBlurRts_[1], poolHw, poolHh, hw, hh, 1u, rHalf, 1.0f / static_cast<float>(curRtW), 0.0f);
                    (void)runPyrStep(halfBlurRts_[0], poolHw, poolHh, hw, hh, 1u, rHalf, 0.0f, 1.0f / static_cast<float>(curRtH));
                } else if (rPx <= 48.0f || ew < 4u || eh < 4u) {
                    (void)runPyrStep(quarterBlurRts_[0], poolQw, poolQh, qw, qh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                    const float rQuarter = std::clamp(rPx * 0.25f, 0.5f, 12.0f);
                    (void)runPyrStep(quarterBlurRts_[1], poolQw, poolQh, qw, qh, 1u, rQuarter, 1.0f / static_cast<float>(curRtW), 0.0f);
                    (void)runPyrStep(quarterBlurRts_[0], poolQw, poolQh, qw, qh, 1u, rQuarter, 0.0f, 1.0f / static_cast<float>(curRtH));
                    (void)runPyrStep(halfBlurRts_[1], poolHw, poolHh, hw, hh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                } else {
                    (void)runPyrStep(quarterBlurRts_[0], poolQw, poolQh, qw, qh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                    (void)runPyrStep(eighthBlurRts_[0], poolEw, poolEh, ew, eh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                    const float rEighth = std::clamp(rPx * 0.125f, 1.0f, 32.0f);
                    (void)runPyrStep(eighthBlurRts_[1], poolEw, poolEh, ew, eh, 1u, rEighth, 1.0f / static_cast<float>(curRtW), 0.0f);
                    (void)runPyrStep(eighthBlurRts_[0], poolEw, poolEh, ew, eh, 1u, rEighth, 0.0f, 1.0f / static_cast<float>(curRtH));
                    (void)runPyrStep(quarterBlurRts_[1], poolQw, poolQh, qw, qh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                    (void)runPyrStep(halfBlurRts_[1], poolHw, poolHh, hw, hh, 10u, 1.0f, 0.5f / static_cast<float>(curRtW), 0.5f / static_cast<float>(curRtH));
                }

                // Upsample blurred crop back into dstRt at [fx0..fx1, fy0..fy1] in (vpW, vpH) space
                const float fFinRtW = static_cast<float>(curRtW);
                const float fFinRtH = static_cast<float>(curRtH);
                const float finU1 = static_cast<float>(curW) / fFinRtW;
                const float finVTop = originTopLeft ? 0.0f : 1.0f;
                const float finVBot = originTopLeft
                    ? (static_cast<float>(curH) / fFinRtH)
                    : (1.0f - static_cast<float>(curH) / fFinRtH);
                EffectUniformParams finEp{};
                finEp.passMode = 0u;
                finEp.paramX = 1.0f;
                finEp.paramY = 1.0f;
                finEp.uvMinX = 0.0f;
                finEp.uvMinY = 0.0f;
                finEp.uvMaxX = 1.0f;
                finEp.uvMaxY = 1.0f;
                device_->BeginOffscreenPass(cmdCtx, dstRt, ClearDesc{Color{0, 0, 0, 0}, true});
                DrawEffectQuadLocked(
                    cmdCtx, fx0, fy0, fx1, fy1,
                    0.0f, finVTop, finU1, finVBot,
                    vpW, vpH, curTex, whiteFallback, BlendingMode::Normal, finEp, outCol);
                device_->EndOffscreenPass(cmdCtx, dstRt);
            };

            if (pass.effectKind == UIEffectKind::Blur) {
                const float rPx = std::clamp(pass.radiusPx * physScale, 0.5f, 256.0f);
                runAdaptiveSeparableBlur(outRt.handle, rPx, pass.effectOpacity);
            } else if (pass.effectKind == UIEffectKind::DropShadow) {
                const float rPx = std::clamp(pass.radiusPx * physScale, 0.5f, 256.0f);
                runAdaptiveSeparableBlur(effectPongRt_.handle, rPx, 1.0f);

                const float rad = pass.angleDeg * (3.14159265f / 180.0f);
                const float shOffX = std::cos(rad) * pass.amountX * physScale;
                const float shOffY = std::sin(rad) * pass.amountX * physScale;
                EffectUniformParams cp{};
                cp.passMode = 11u;
                cp.paramX = 1.0f;
                cp.paramY = pass.effectOpacity;
                cp.uvMinX = uvMinX;
                cp.uvMinY = uvMinY;
                cp.uvMaxX = uvMaxX;
                cp.uvMaxY = uvMaxY;
                cp.maskGradPts = {shOffX, shOffY, 1.0f / fVpW, 1.0f / fVpH};
                cp.maskStopOffsets = {u0, std::min(vTop, vBot), u1, std::max(vTop, vBot)};
                runEffectStage(outRt.handle, pongTex, origTex, cp, PackUnormColorRgba(pass.effectColor));
            } else if (pass.effectKind == UIEffectKind::OpacityMask) {
                EffectUniformParams mp{};
                mp.passMode = 7u;
                mp.paramX = std::clamp(pass.effectOpacity * pass.opacityMaskOpacity, 0.0f, 1.0f);
                mp.paramY = 1.0f;
                mp.uvMinX = uvMinX;
                mp.uvMinY = uvMinY;
                mp.uvMaxX = uvMaxX;
                mp.uvMaxY = uvMaxY;
                if (pass.opacityMaskGradId > 0u && resourceStore_) {
                    if (const GradientBrushDesc* gb = resourceStore_->GradientBrushes().Find(pass.opacityMaskGradId)) {
                        const Matrix2D& inv = pass.opacityMaskInvWorld2D;
                        const float invScale = 1.0f / std::max(0.25f, pkt->dpiScale);
                        mp.maskMatRow0 = {inv.m00 * invScale, inv.m01 * invScale, inv.tx, pass.opacityMaskLocalRect.x};
                        mp.maskMatRow1 = {inv.m10 * invScale, inv.m11 * invScale, inv.ty, pass.opacityMaskLocalRect.y};
                        const bool isRad = (gb->kind == GradientBrushKind::Radial);
                        const float absFlag = (gb->mappingMode == BrushMappingMode::Absolute) ? 1.0f : 0.0f;
                        mp.maskSizeGrad = {
                            std::max(1e-4f, pass.opacityMaskLocalRect.width),
                            std::max(1e-4f, pass.opacityMaskLocalRect.height),
                            (isRad ? 2.0f : 0.0f) + absFlag,
                            static_cast<float>(gb->spreadMethod)};
                        if (isRad) {
                            mp.maskGradPts = {gb->center.x, gb->center.y, std::max(1e-4f, gb->radiusX), std::max(1e-4f, gb->radiusY)};
                        } else {
                            mp.maskGradPts = {gb->startPoint.x, gb->startPoint.y, gb->endPoint.x, gb->endPoint.y};
                        }
                        const int sc = static_cast<int>(std::min<std::size_t>(gb->stops.size(), 4u));
                        mp.maskStopCount = sc;
                        for (int si = 0; si < sc; ++si) {
                            const float off = (si < 4 && std::isfinite(pass.opacityMaskStopOffsets[si]))
                                ? pass.opacityMaskStopOffsets[si]
                                : gb->stops[static_cast<std::size_t>(si)].offset;
                            mp.maskStopOffsets[static_cast<std::size_t>(si)] = std::clamp(off, 0.0f, 1.0f);
                            mp.maskStopAlphas[static_cast<std::size_t>(si)] = std::clamp(gb->stops[static_cast<std::size_t>(si)].color.a, 0.0f, 1.0f);
                        }
                    }
                }
                runEffectStage(outRt.handle, origTex, whiteFallback, mp);
            } else {
                EffectUniformParams gp{};
                switch (pass.effectKind) {
                    case UIEffectKind::Pixelate: gp.passMode = 3u; gp.paramX = std::max(1.5f, pass.amountX * physScale); break;
                    case UIEffectKind::Tint: gp.passMode = 4u; gp.paramX = std::clamp(pass.amountX, 0.0f, 1.0f); break;
                    case UIEffectKind::ChromaticAberration: gp.passMode = 5u; gp.paramX = pass.amountX * physScale; break;
                    case UIEffectKind::Saturation: gp.passMode = 6u; gp.paramX = std::max(0.0f, pass.saturation); break;
                    default: gp.passMode = 0u; gp.paramX = pass.effectOpacity; break;
                }
                gp.texelSizeX = 1.0f / fVpW;
                gp.texelSizeY = 1.0f / fVpH;
                gp.paramY = pass.effectOpacity;
                gp.uvMinX = uvMinX;
                gp.uvMinY = uvMinY;
                gp.uvMaxX = uvMaxX;
                gp.uvMaxY = uvMaxY;
                const std::uint32_t col = (pass.effectKind == UIEffectKind::Tint)
                    ? PackUnormColorRgba(pass.effectColor)
                    : 0xFFFFFFFFu;
                runEffectStage(outRt.handle, origTex, whiteFallback, gp, col);
            }
            passResolvedTextures_[passIdx] = device_->GetRenderTargetTexture(outRt.handle);
        };

        for (std::size_t passIdx = 0u; passIdx < pkt->offscreenPasses.size(); ++passIdx) {
            evalPass(evalPass, passIdx);
        }
    }

    void RenderMainPass(
        const NativeCommandContext& cmdCtx,
        RenderTargetHandle targetRt) override {
        if (!device_) {
            return;
        }
        std::shared_ptr<const RenderFramePacket> pkt = std::atomic_load(&publishedPacket_);
        if (!pkt) {
            pkt = BuildRenderPacket();
        }
        if (!pkt) {
            return;
        }

        std::lock_guard<std::mutex> gpuLock(gpuMutex_);
        if (!device_) {
            return;
        }
        std::vector<HeadlessHudAtlasChange> atlasChanges;
        SyncGpuAtlasAndTexturesLocked(detail::softwareHeadlessCaptureDamage ? &atlasChanges : nullptr);
        const auto traceDamage = [](const char* mode, const RectU32& rect) {
            if (detail::softwareHeadlessCaptureDamage && std::getenv("AERO_TRACE_HUD_DAMAGE")) {
                std::fprintf(stderr, "[AeroHudDamage] %s %u,%u %ux%u\n",
                    mode, rect.x, rect.y, rect.width, rect.height);
            }
        };
        const bool plainCapture = detail::softwareHeadlessCaptureDamage && cmdCtx.backend == BackendKind::Software &&
            targetRt.IsValid() && clearMainTarget_ && clearColor_.r == 0.0f && clearColor_.g == 0.0f &&
            clearColor_.b == 0.0f && clearColor_.a == 0.0f;
        const bool supportedPacket = plainCapture && CollectHeadlessHudQuads(*pkt, headlessHudCurrentQuads_);
        const bool eligible = supportedPacket && !HasHeadlessHudExternalTextures(*pkt);
        const auto gradientRev = resourceStore_ ? resourceStore_->GradientBrushes().Revision() :
            GradientBrushRegistry::Instance().Revision();
        if (detail::softwareHeadlessCaptureDamage && std::getenv("AERO_TRACE_HUD_DAMAGE")) {
            std::fprintf(stderr,
                "[AeroHudDamage] flags plain=%d pkt=%d eligible=%d textures=%d old=%d off=%zu stencil=%d perspective=%d v=%zu batches=%zu ops=%zu tree=%u dpi=%.2f\n",
                plainCapture, supportedPacket, eligible, !atlasChanges.empty(), !!headlessHudPreviousPacket_,
                pkt->offscreenPasses.size(), pkt->hasAnyStencilOps, pkt->hasAnyPerspective3D, pkt->vertices.size(),
                pkt->mainBatches.size(), pkt->mainPassItems.size(), pkt->sourceTreeId, static_cast<double>(pkt->dpiScale));
        }
        std::vector<RectU32> damage;
        const auto& previous = headlessHudPreviousPacket_;
        const bool sameTarget = eligible && previous && headlessHudTarget_ == targetRt &&
            headlessHudDevice_ == device_ && headlessHudGradientRevision_ == gradientRev &&
            headlessHudResourceStore_ == resourceStore_.get() &&
            previous->viewportWidth == pkt->viewportWidth && previous->viewportHeight == pkt->viewportHeight &&
            previous->dpiScale == pkt->dpiScale && previous->outputEncoding == pkt->outputEncoding &&
            previous->paperWhiteNits == pkt->paperWhiteNits;
        const bool computed = sameTarget &&
            ComputeHeadlessHudDamage(headlessHudPreviousQuads_, headlessHudCurrentQuads_, *pkt, atlasChanges, damage);
        if (eligible) {
            headlessHudPreviousPacket_ = pkt;
            headlessHudPreviousQuads_.swap(headlessHudCurrentQuads_);
            headlessHudTarget_ = targetRt;
            headlessHudDevice_ = device_;
            headlessHudGradientRevision_ = gradientRev;
            headlessHudResourceStore_ = resourceStore_.get();
        } else {
            headlessHudPreviousPacket_.reset();
            headlessHudPreviousQuads_.clear();
        }
        if (computed && damage.empty()) {
            traceDamage("unchanged", {});
            return;
        }

        const TextureHandle target = computed ? device_->GetRenderTargetTexture(targetRt) : TextureHandle{};
        const bool useDamage = target.IsValid();
        UploadPacketGeometryLocked(*pkt);
        if (useDamage) {
            // Keep the actual production renderer and clipping rules. Repaint each
            // disjoint region in original draw order against a transparent clear.
            traceDamage("partial", damage.front());
            for (const auto& region : damage) {
                headlessHudClear_.assign(static_cast<std::size_t>(region.width) * region.height * 4u, 0u);
                device_->UpdateTextureRegion(target, region, headlessHudClear_.data(), region.width * 4u);
                device_->BeginOffscreenPass(cmdCtx, targetRt, ClearDesc{clearColor_, false, false});
                for (const auto& batch : pkt->mainBatches) {
                    IssuePacketBatchLocked(cmdCtx, *pkt, batch, pkt->viewportWidth, pkt->viewportHeight, &region);
                }
                device_->EndOffscreenPass(cmdCtx, targetRt);
            }
            return;
        }
        traceDamage("full", {});

        const std::uint32_t vpW = std::max<std::uint32_t>(1u, pkt->viewportWidth);
        const std::uint32_t vpH = std::max<std::uint32_t>(1u, pkt->viewportHeight);
        const bool originTopLeft = device_->Caps().textureOriginTopLeft;
        const TextureHandle whiteFallback = EnsureFallbackWhiteTexLocked();

        if (targetRt.IsValid()) {
            ClearDesc clr{};
            clr.clearColor = clearMainTarget_;
            clr.clearStencil = pkt->hasAnyStencilOps;
            clr.color = clearColor_;
            device_->BeginOffscreenPass(cmdCtx, targetRt, clr);
        }

        if (!pkt->mainPassItems.empty()) {
            for (const MainPassDrawItem& item : pkt->mainPassItems) {
                if (item.kind == MainPassOpKind::DrawBatch) {
                    if (item.index < pkt->mainBatches.size()) {
                        IssuePacketBatchLocked(cmdCtx, *pkt, pkt->mainBatches[item.index], vpW, vpH);
                    }
                } else if (item.kind == MainPassOpKind::CompositeOffscreenPass) {
                    DrawCompositePassLocked(cmdCtx, *pkt, item.index, false, vpW, vpH, originTopLeft, whiteFallback);
                } else if (item.kind == MainPassOpKind::CompositeBackdropBlur) {
                    DrawCompositePassLocked(cmdCtx, *pkt, item.index, true, vpW, vpH, originTopLeft, whiteFallback);
                }
            }
        } else {
            for (const RenderBatchRecord& batch : pkt->mainBatches) {
                IssuePacketBatchLocked(cmdCtx, *pkt, batch, vpW, vpH);
            }
        }

        if (targetRt.IsValid()) {
            device_->EndOffscreenPass(cmdCtx, targetRt);
        }
    }

    InputDispatchResult InjectPointerMove(
        float x,
        float y,
        std::uint8_t modifiers,
        std::uint32_t pointerId) override {
        const float logicalX = x / dpiScale_;
        const float logicalY = y / dpiScale_;
        return inputRouter_.DispatchPointerMove(Point{logicalX, logicalY}, modifiers, pointerId);
    }

    InputDispatchResult InjectPointerButton(
        float x,
        float y,
        PointerButton button,
        bool isDown,
        std::uint8_t modifiers,
        std::uint32_t pointerId) override {
        const float logicalX = x / dpiScale_;
        const float logicalY = y / dpiScale_;
        return isDown
            ? inputRouter_.DispatchPointerDown(Point{logicalX, logicalY}, button, modifiers, pointerId)
            : inputRouter_.DispatchPointerUp(Point{logicalX, logicalY}, button, modifiers, pointerId);
    }

    InputDispatchResult InjectMouseWheel(
        float x,
        float y,
        float deltaX,
        float deltaY,
        std::uint8_t modifiers) override {
        const float logicalX = x / dpiScale_;
        const float logicalY = y / dpiScale_;
        return inputRouter_.DispatchMouseWheel(Point{logicalX, logicalY}, deltaX, deltaY, modifiers);
    }

    InputDispatchResult InjectKey(KeyCode key, bool isDown, std::uint8_t modifiers) override {
        return inputRouter_.DispatchKey(key, isDown, modifiers);
    }

    InputDispatchResult InjectTextInput(std::string_view utf8Text) override {
        return inputRouter_.DispatchTextInput(utf8Text);
    }

    InputDispatchResult InjectGamepadButton(
        GamepadButton button,
        bool isDown,
        std::uint32_t gamepadIndex) override {
        return inputRouter_.DispatchGamepadButton(button, isDown, gamepadIndex);
    }

    InputDispatchResult InjectGamepadAxes(
        float leftX,
        float leftY,
        float rightX,
        float rightY,
        float dtSeconds,
        std::uint32_t gamepadIndex) override {
        return inputRouter_.DispatchGamepadAxes(leftX, leftY, rightX, rightY, dtSeconds, gamepadIndex);
    }

    InputDispatchResult InjectWorldRayUv(
        float u,
        float v,
        PointerButton button,
        bool isDown,
        std::uint8_t modifiers,
        std::uint32_t pointerId,
        bool isButtonTransition) override {
        const std::uint8_t bit = static_cast<std::uint8_t>(1u << static_cast<unsigned>(button));
        if (!std::isfinite(u) || !std::isfinite(v) ||
            u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) {
            if (!isDown) {
                if (RayPointerState* state = FindRayPointerState(pointerId)) {
                    const bool wasDown = (state->buttonMask & bit) != 0u;
                    if (wasDown || isButtonTransition) {
                        state->buttonMask &= static_cast<std::uint8_t>(~bit);
                        (void)inputRouter_.DispatchPointerUp(
                            state->lastLogicalPos, button, modifiers, pointerId);
                    }
                    if (state->buttonMask == 0u) {
                        if (const VisualNodeId cap = inputRouter_.CapturedNode(pointerId); cap.IsValid()) {
                            inputRouter_.ReleasePointerCaptureFor(pointerId, cap);
                        }
                        if (inputRouter_.HoveredNode(pointerId).IsValid()) {
                            (void)inputRouter_.DispatchPointerMove(
                                Point{-1.0f, -1.0f}, modifiers, pointerId);
                        }
                        state->active = false;
                        state->pointerId = 0u;
                        state->lastLogicalPos = Point{};
                    }
                }
            }
            return InputDispatchResult{false, CursorKind::Arrow};
        }
        const float logicalW = static_cast<float>(std::max<std::uint32_t>(1u, viewportWidth_)) / dpiScale_;
        const float logicalH = static_cast<float>(std::max<std::uint32_t>(1u, viewportHeight_)) / dpiScale_;
        const Point logicalPt{u * logicalW, v * logicalH};

        RayPointerState* state = FindOrAllocRayPointerState(pointerId);
        if (!state) {
            return InputDispatchResult{false, CursorKind::Arrow};
        }
        state->lastLogicalPos = logicalPt;
        const bool wasDown = (state->buttonMask & bit) != 0u;

        InputDispatchResult res = inputRouter_.DispatchPointerMove(logicalPt, modifiers, pointerId);
        if (isDown) {
            if (!wasDown || isButtonTransition) {
                state->buttonMask |= bit;
                res = inputRouter_.DispatchPointerDown(logicalPt, button, modifiers, pointerId);
            }
        } else {
            if (wasDown || isButtonTransition) {
                state->buttonMask &= static_cast<std::uint8_t>(~bit);
                res = inputRouter_.DispatchPointerUp(logicalPt, button, modifiers, pointerId);
            }
            if (state->buttonMask == 0u) {
                state->active = false;
                state->pointerId = 0u;
                state->lastLogicalPos = Point{};
            }
        }
        return res;
    }

    bool WantsMouseCapture() const noexcept override {
        return inputRouter_.WantsMouseCapture();
    }

    bool HasTextInputFocus() const noexcept override {
        return inputRouter_.HasTextInputFocus();
    }

    bool SetFocus(VisualNodeId nodeId) override {
        return inputRouter_.SetFocus(nodeId);
    }

    bool MoveFocus(FocusDirection direction) override {
        return inputRouter_.MoveFocus(direction);
    }

    VisualWorld& World() noexcept override { return ActiveWorld(); }
    const VisualWorld& World() const noexcept override { return ActiveWorld(); }
    DrawingCommandBuffer& DrawBuffer() noexcept override { return ActiveDrawBuffer(); }
    VisualAnimationEngine& AnimationEngine() noexcept override { return animEngine_; }
    VisualInputRouter& InputRouter() noexcept override { return inputRouter_; }
    const VisualInputRouter& InputRouter() const noexcept override { return inputRouter_; }
    PagedRenderTree& RenderTree() noexcept override { return renderTree_; }
    const PagedRenderTree& RenderTree() const noexcept override { return renderTree_; }
    UIResourceStore* ResourceStore() const noexcept override { return resourceStore_.get(); }
    IRenderDevice* Device() const noexcept override { return device_; }
    ExecutionDomainContext& Domains() noexcept override { return domains_; }
    std::string_view LastError() const noexcept override { return lastError_; }

    void SetPlatformHooks(const UIHostPlatformHooks& hooks) override {
        platformHooks_ = hooks;
    }

    void SetRenderDevice(std::shared_ptr<IRenderDevice> device, IRenderDevice* nonOwning) override {
        IRenderDevice* nextDev = device ? device.get() : nonOwning;
        bool rebuildPacket = false;
        {
            std::lock_guard<std::mutex> gpuLock(gpuMutex_);
            if (nextDev == device_) {
                ownedDevice_ = std::move(device);
                return;
            }
            ReleaseGpuResources();
            ownedDevice_ = std::move(device);
            device_ = nextDev;
            {
                std::lock_guard<std::mutex> pktLock(packetBuildMutex_);
                atlasTracker_.Reset();
                pendingAtlasUploads_.clear();
                pendingReleasedSlots_.clear();
            }
            std::atomic_store(&publishedPacket_, std::shared_ptr<const RenderFramePacket>{});
            forceRenderSync_ = true;
            if (device_ && resourceStore_) {
                device_->SetResourceStore(resourceStore_.get());
            }
            rebuildPacket = (device_ != nullptr && renderTree_.NodeCount() > 0u);
        }
        if (rebuildPacket) {
            (void)BuildRenderPacket();
        }
    }

    void AddAssetSearchDirectory(std::string_view directory) override {
        if (resourceStore_ && !directory.empty()) {
            resourceStore_->AddAssetSearchDirectory(directory);
        }
    }

    void SetSimTickCallback(std::function<void(float)> callback) override {
        simTickCallback_ = std::move(callback);
    }

    bool BindSimFloatColumn(
        VisualNodeId nodeId,
        VisualAnimProp targetProp,
        const float* columnData,
        std::size_t rowIndex,
        std::size_t columnCount) override {
        return ActiveWorld().BindEcsColumn(
            nodeId,
            static_cast<std::uint32_t>(targetProp),
            columnData,
            rowIndex,
            columnCount);
    }

    bool InvokeScriptMethod(
        ObjectRef targetObj,
        std::string_view methodName,
        const std::vector<UnifiedValue>& args,
        UnifiedValue* outResult,
        DomainKind domain) const override {
        if (!targetObj.valid()) {
            return false;
        }
        const SymbolId typeId = (domain == DomainKind::SimDeterministic)
            ? domains_.simHeap().objectTypeIdFast(targetObj)
            : domains_.uiHeap().objectTypeIdFast(targetObj);
        if (typeId == 0u) {
            return false;
        }
        const ScriptBackendView backend = MakeBackendView(
            domains_, programImage_.get(), interpreter_.get(), aotDescriptor_, aotContext_.get());
        const SymbolId methodSym = FindBackendClassMethod(backend, typeId, methodName, args.size());
        if (methodSym == 0u) {
            return false;
        }
        std::vector<UnifiedValue> callArgs;
        callArgs.reserve(args.size() + 1u);
        callArgs.emplace_back(targetObj);
        for (const auto& a : args) {
            callArgs.push_back(a);
        }
        return InvokeSymbol(methodSym, rs_rt::ValueSpan{callArgs.data(), callArgs.size()}, outResult, domain);
    }

    ObjectRef RootObject() const noexcept override { return rootObject_; }
    ObjectRef SimObject() const noexcept override { return simObject_; }
    const ProgramImage* LoadedProgramImage() const noexcept override { return programImage_.get(); }
    const Interpreter* LoadedInterpreter() const noexcept override { return interpreter_.get(); }
    const realscript::aot::ProgramDescriptor* LoadedAotDescriptor() const noexcept override { return aotDescriptor_; }
    realscript::aot::ExecutionContext* LoadedAotContext() const noexcept override { return aotContext_.get(); }

    void SetStencilJitHooks(
        std::function<void(const ProgramImage*, ExecutionDomainContext&)> onInstall,
        std::function<void()> onReset) override {
        onInstallStencilJit_ = std::move(onInstall);
        onResetStencilJit_ = std::move(onReset);
    }

private:
    struct CachedDispatchSymbols {
        SymbolId dispatchPointer = 0u;
        SymbolId dispatchKey = 0u;
        SymbolId dispatchText = 0u;
        SymbolId dispatchFocus = 0u;
        SymbolId dispatchCustomMeasure = 0u;
        SymbolId dispatchDraw = 0u;
        SymbolId bindingFlush = 0u;
        SymbolId bindingFlushPostLayout = 0u;
        SymbolId bindingStepFrameTicks = 0u;
        SymbolId windowShow = 0u;
        SymbolId applyTemplate = 0u;
        SymbolId controlApplyTemplate = 0u;
        SymbolId applyTemplateSubtree = 0u;
        SymbolId ensureLoadedSubtree = 0u;
        SymbolId popupSetOverlayHost = 0u;
        SymbolId registerCompiledXamlCatalog = 0u;
        SymbolId stepGame = 0u;
        SymbolId rootSyncHudFromSim = 0u;
        SymbolId simAdvanceTick = 0u;
    };

    [[nodiscard]] VisualWorld& ActiveWorld() noexcept {
        return externalWorld_ ? *externalWorld_ : world_;
    }
    [[nodiscard]] const VisualWorld& ActiveWorld() const noexcept {
        return externalWorld_ ? *externalWorld_ : world_;
    }
    [[nodiscard]] DrawingCommandBuffer& ActiveDrawBuffer() noexcept {
        return externalDrawBuffer_ ? *externalDrawBuffer_ : drawBuffer_;
    }

    void WireInternalCallbacks() {
        platformHooks_.requestRenderWake = [this]() {
            scriptWakeRequested_ = true;
            forceRenderSync_ = true;
        };
        inputRouter_.SetScriptEventDispatcher(
            [this](VisualNodeId nodeId, VisualCallbackFlags flag, const NativeInputEvent& ev) -> bool {
                return HandleScriptInputEvent(nodeId, flag, ev);
            });
        world_.SetCustomLayoutCallbacks(
            [this](VisualWorld& w, VisualNodeId nid, Size avail) -> Size {
                return HandleCustomMeasure(w, nid, avail);
            },
            [this](VisualWorld&, VisualNodeId, Rect) {});
    }

    void ResetLoadedProgramState() noexcept {
        inUpdate_ = false;
        pendingScriptSync_ = true;
        hasFlushedBindings_ = false;
        scriptWakeRequested_ = false;
        lastFlushedObservableEpoch_ = 0u;
        simObjectPin_.reset();
        simObject_ = ObjectRef{};
        rootObjectPin_.reset();
        rootObject_ = ObjectRef{};
        symbols_ = CachedDispatchSymbols{};
        lastCanvasDrawSizes_.clear();
        lastNotifiedViewport_ = Size{-1.0f, -1.0f};

        animEngine_.Clear();
        drawBuffer_.ClearAll();
        renderTree_.Clear();
        world_.Clear();

        domains_.clearDesktopJitInvoker();
        if (onResetStencilJit_) {
            onResetStencilJit_();
        }
        if (simInterpreter_) {
            domains_.detachInterpreter(*simInterpreter_);
            simInterpreter_.reset();
        }
        if (interpreter_) {
            domains_.detachInterpreter(*interpreter_);
            interpreter_.reset();
        }
        if (simAotContext_) {
            domains_.detachAotContext(*simAotContext_);
            simAotContext_.reset();
        }
        if (aotContext_) {
            domains_.detachAotContext(*aotContext_);
            aotContext_.reset();
        }
        programImage_.reset();
        aotDescriptor_ = nullptr;
        aotPrebuiltTypes_.clear();
        aotPrebuiltFunctions_.clear();
        preferredEntryClass_.clear();
        bindings_ = std::make_shared<BindingRegistry>();
    }

    void ReleaseGpuResources() noexcept {
        uploadedDevice_ = nullptr;
        uploadedBeginFrameGen_ = 0u;
        uploadedPacketSequence_ = 0u;
        if (!device_) {
            return;
        }
        if (uiAtlasTex_.IsValid()) {
            device_->DestroyTexture(uiAtlasTex_);
            uiAtlasTex_ = TextureHandle::Invalid();
        }
        if (fallbackWhiteTex_.IsValid()) {
            device_->DestroyTexture(fallbackWhiteTex_);
            fallbackWhiteTex_ = TextureHandle::Invalid();
        }
        for (auto& kv : imageSlotTextures_) {
            if (kv.second.IsValid()) {
                device_->DestroyTexture(kv.second);
            }
        }
        imageSlotTextures_.clear();
        imageSlotTexDescs_.clear();
        for (auto& kv : mtsdfMaskTextures_) {
            if (kv.second.IsValid()) {
                device_->DestroyTexture(kv.second);
            }
        }
        mtsdfMaskTextures_.clear();
        for (auto& kv : customShaders_) {
            if (kv.second.IsValid()) {
                device_->UnregisterCustomShader(kv.second);
            }
        }
        customShaders_.clear();
        auto destroyPoolRt = [&](PooledRenderTarget& prt) {
            if (prt.handle.IsValid()) {
                device_->DestroyRenderTarget(prt.handle);
                prt = PooledRenderTarget{};
            }
        };
        destroyPoolRt(effectOrigRt_);
        destroyPoolRt(effectPingRt_);
        destroyPoolRt(effectPongRt_);
        destroyPoolRt(backdropCropRt_);
        destroyPoolRt(standaloneSceneRt_);
        destroyPoolRt(halfBlurRts_[0]);
        destroyPoolRt(halfBlurRts_[1]);
        destroyPoolRt(quarterBlurRts_[0]);
        destroyPoolRt(quarterBlurRts_[1]);
        destroyPoolRt(eighthBlurRts_[0]);
        destroyPoolRt(eighthBlurRts_[1]);
        for (PooledRenderTarget& rt : passResultRts_) {
            destroyPoolRt(rt);
        }
        passResultRts_.clear();
        passResolvedTextures_.clear();
    }

    [[nodiscard]] Interpreter* EnsureSimInterpreter() const {
        if (simInterpreter_) {
            return simInterpreter_.get();
        }
        if (!programImage_) {
            return nullptr;
        }
        simInterpreter_ = std::make_unique<Interpreter>(programImage_, domains_.simHeapPtr());
        simInterpreter_->setBindingRegistry(bindings_);
        domains_.attachInterpreter(*simInterpreter_, DomainKind::SimDeterministic);
        return simInterpreter_.get();
    }

    bool InvokeSymbol(
        SymbolId fnId,
        rs_rt::ValueSpan args,
        UnifiedValue* outResult,
        DomainKind domain) const {
        if (fnId == 0u) {
            return false;
        }
        if (programImage_) {
            Interpreter* targetInterp = (domain == DomainKind::SimDeterministic)
                ? EnsureSimInterpreter()
                : interpreter_.get();
            if (!targetInterp) {
                return false;
            }
            rs_rt::ExecutionOptions execOpts{};
            execOpts.limits.instructionBudget = 128'000'000u;
            execOpts.limits.gcWorkBudget = 0u;
            const auto exec = domains_.invokeMethod(domain, targetInterp, fnId, args.data(), args.size(), execOpts);
            if (!exec.succeeded) {
                return false;
            }
            if (outResult) {
                *outResult = exec.value;
            }
            return true;
        }
        if (aotDescriptor_) {
            rs_aot::ExecutionContext* targetCtx =
                (domain == DomainKind::SimDeterministic && simAotContext_)
                    ? simAotContext_.get()
                    : aotContext_.get();
            if (!targetCtx) {
                return false;
            }
            UnifiedValue res{};
            if (!targetCtx->invoke(fnId, args.data(), args.size(), res)) {
                return false;
            }
            if (outResult) {
                *outResult = res;
            }
            return true;
        }
        return false;
    }

    void ResolveDispatchSymbols() {
        symbols_ = CachedDispatchSymbols{};
        const ScriptBackendView backend = MakeBackendView(
            domains_, programImage_.get(), interpreter_.get(), aotDescriptor_, aotContext_.get());
        const auto find = [&](std::string_view suffix) -> SymbolId {
            return FindBackendFunctionSymbol(backend, suffix);
        };
        symbols_.dispatchPointer = find("InputDispatcher::__AeroDispatchPointer");
        symbols_.dispatchKey = find("InputDispatcher::__AeroDispatchKey");
        symbols_.dispatchText = find("InputDispatcher::__AeroDispatchText");
        symbols_.dispatchFocus = find("InputDispatcher::__AeroDispatchFocus");
        symbols_.dispatchCustomMeasure = find("InputDispatcher::__AeroDispatchCustomMeasure");
        symbols_.dispatchDraw = find("InputDispatcher::__AeroDispatchDraw");
        symbols_.bindingFlush = find("BindingEngine::Flush");
        symbols_.bindingFlushPostLayout = find("BindingEngine::FlushPostLayout");
        symbols_.bindingStepFrameTicks = find("BindingEngine::StepFrameTicks");
        symbols_.windowShow = find("Window::Show");
        symbols_.applyTemplate = find("FrameworkElement::ApplyTemplate");
        symbols_.controlApplyTemplate = find("Control::ApplyTemplate");
        symbols_.applyTemplateSubtree = find("UIElement::ApplyTemplateSubtree");
        symbols_.ensureLoadedSubtree = find("UIElement::EnsureLoadedSubtree");
        symbols_.popupSetOverlayHost = find("PopupService::SetOverlayHost");
        symbols_.registerCompiledXamlCatalog = find("__AeroCompiledXamlCatalogInit::RegisterAll");
    }

    bool InstantiateAndMountEntry(std::string_view entryHint) {
        domains_.setActiveDomain(DomainKind::UiPresentation);
        if (programImage_) {
            for (const auto& mod : programImage_->modules()) {
                if (mod.name.rfind("__AeroAssemblyInit_", 0u) == 0u) {
                    const SymbolId initSym = FindBytecodeFunctionSymbol(
                        *programImage_, mod.name + "::RegisterAll");
                    if (initSym != 0u) {
                        (void)InvokeSymbol(initSym, rs_rt::ValueSpan{}, nullptr, DomainKind::UiPresentation);
                    }
                }
            }
        }
        if (symbols_.registerCompiledXamlCatalog != 0u) {
            (void)InvokeSymbol(symbols_.registerCompiledXamlCatalog, rs_rt::ValueSpan{}, nullptr, DomainKind::UiPresentation);
        }

        auto tryInvokeFn = [&](SymbolId fnId, ObjectRef& outObj) -> bool {
            if (fnId == 0u) return false;
            UnifiedValue res{};
            if (!InvokeSymbol(fnId, rs_rt::ValueSpan{}, &res, DomainKind::UiPresentation)) return false;
            if (const auto* r = std::get_if<ObjectRef>(&res); r && r->valid()) {
                outObj = *r;
                return true;
            }
            return false;
        };

        auto instantiateBytecodeType = [&](const rs_sem::TypeSymbol& rawTs) -> bool {
            const rs_sem::TypeSymbol* resolved = programImage_->resolveType(rawTs.id);
            const rs_sem::TypeSymbol& ts = resolved ? *resolved : rawTs;
            ObjectRef allocObj{};
            if (!AllocateBytecodeObjectWithDefaults(*programImage_, domains_.uiHeap(), ts, allocObj, &lastError_)) {
                return false;
            }
            PersistentRoot pin = domains_.uiHeap().retain(allocObj);
            if (const SymbolId ctorId = FindBytecodeDefaultConstructor(*programImage_, ts); ctorId != 0u) {
                rs_rt::ExecutionOptions opts{};
                opts.limits.instructionBudget = 128'000'000u;
                const auto exec = domains_.invokeMethod(DomainKind::UiPresentation, interpreter_.get(), ctorId, {UnifiedValue{allocObj}}, opts);
                if (!exec.succeeded) {
                    lastError_ = "Entry constructor failed: " + exec.error.message;
                    return false;
                }
            } else {
                ObjectRef built{};
                const SymbolId clsBuild = FindBytecodeFunctionSymbol(
                    *programImage_,
                    (ts.moduleName.empty() ? ts.name : (ts.moduleName + "." + ts.name)) + "::Build");
                if (tryInvokeFn(clsBuild, built)) {
                    return MountScriptRootObject(built);
                }
            }
            return MountScriptRootObject(allocObj);
        };

        auto instantiateAotType = [&](const rs_aot::TypeDescriptor& td) -> bool {
            UnifiedValue allocVal{};
            if (!aotContext_->newObject(td.id, allocVal)) {
                lastError_ = "AOT newObject failed: " + aotContext_->error().message;
                return false;
            }
            if (const auto* r = std::get_if<ObjectRef>(&allocVal); r && r->valid()) {
                PersistentRoot pin = domains_.uiHeap().retain(*r);
                if (const SymbolId ctorId = FindAotClassMethod(*aotDescriptor_, td.id, ".ctor", 1u); ctorId != 0u) {
                    UnifiedValue unused{};
                    if (!aotContext_->invoke(ctorId, &allocVal, 1u, unused)) {
                        lastError_ = "AOT entry constructor failed: " + aotContext_->error().message;
                        return false;
                    }
                }
                return MountScriptRootObject(*r);
            }
            return false;
        };

        ObjectRef entryObj{};
        if (!entryHint.empty()) {
            const SymbolId fnId = programImage_
                ? FindBytecodeFunctionSymbol(*programImage_, entryHint)
                : (aotDescriptor_ ? FindAotFunctionSymbol(*aotDescriptor_, entryHint) : 0u);
            if (tryInvokeFn(fnId, entryObj)) {
                return MountScriptRootObject(entryObj);
            }
        }

        if (!entryHint.empty() && programImage_) {
            const SymbolId buildFn = FindBytecodeFunctionSymbol(*programImage_, std::string(entryHint) + "::Build");
            if (tryInvokeFn(buildFn, entryObj)) {
                return MountScriptRootObject(entryObj);
            }
            for (int pass = 0; pass < 2; ++pass) {
                for (const auto& mod : programImage_->modules()) {
                    for (const auto& ts : mod.types) {
                        if (ts.kind != rs_sem::TypeKind::Class || ts.abstractType || ts.staticType) continue;
                        if (pass == 0 && (IsStdlibModuleName(mod.name) || IsStdlibModuleName(ts.moduleName))) continue;
                        if (NameMatchesTypeSpec(ts.moduleName, ts.name, entryHint)) {
                            return instantiateBytecodeType(ts);
                        }
                    }
                }
            }
        }
        if (!entryHint.empty() && aotDescriptor_ && aotDescriptor_->types) {
            for (std::uint32_t ti = 0u; ti < aotDescriptor_->typeCount; ++ti) {
                const auto& td = aotDescriptor_->types[ti];
                if (td.kind != rs_sem::TypeKind::Class || td.interfaceType || td.delegateType || !td.name) continue;
                const std::string_view modName = td.moduleName ? std::string_view(td.moduleName) : std::string_view{};
                if (NameMatchesTypeSpec(modName, td.name, entryHint)) {
                    return instantiateAotType(td);
                }
            }
        }

        const char* kStdFactories[] = {"::CreateMainWindow", "::Main", "::CreateRoot"};
        for (const char* suffix : kStdFactories) {
            const SymbolId fnId = programImage_
                ? FindBytecodeFunctionSymbol(*programImage_, suffix, true)
                : (aotDescriptor_ ? FindAotFunctionSymbol(*aotDescriptor_, suffix, true) : 0u);
            if (tryInvokeFn(fnId, entryObj)) {
                return MountScriptRootObject(entryObj);
            }
        }

        if (!preferredEntryClass_.empty() && programImage_) {
            const SymbolId buildFn = FindBytecodeFunctionSymbol(*programImage_, preferredEntryClass_ + "::Build");
            if (tryInvokeFn(buildFn, entryObj)) {
                return MountScriptRootObject(entryObj);
            }
            for (const auto& mod : programImage_->modules()) {
                if (IsStdlibModuleName(mod.name)) continue;
                for (const auto& ts : mod.types) {
                    if (ts.kind != rs_sem::TypeKind::Class || ts.abstractType || ts.staticType ||
                        IsStdlibModuleName(ts.moduleName)) continue;
                    if (NameMatchesTypeSpec(ts.moduleName, ts.name, preferredEntryClass_)) {
                        return instantiateBytecodeType(ts);
                    }
                }
            }
        }

        const char* kBasePriority[] = {"Window", "Page", "UserControl", "UIElement", "Application"};
        if (programImage_) {
            for (const char* baseName : kBasePriority) {
                for (const auto& mod : programImage_->modules()) {
                    if (IsStdlibModuleName(mod.name)) continue;
                    for (const auto& ts : mod.types) {
                        if (ts.kind != rs_sem::TypeKind::Class || ts.abstractType || ts.staticType ||
                            IsStdlibModuleName(ts.moduleName)) continue;
                        if (!ts.moduleName.empty() && ts.moduleName != mod.name) continue;
                        if (IsBytecodeTypeDerivedFrom(*programImage_, &ts, baseName)) {
                            return instantiateBytecodeType(ts);
                        }
                    }
                }
            }
        } else if (aotDescriptor_ && aotDescriptor_->types) {
            for (const char* baseName : kBasePriority) {
                for (std::uint32_t ti = 0u; ti < aotDescriptor_->typeCount; ++ti) {
                    const auto& td = aotDescriptor_->types[ti];
                    if (td.kind != rs_sem::TypeKind::Class || td.interfaceType || td.delegateType || !td.name) continue;
                    const std::string_view modName = td.moduleName ? std::string_view(td.moduleName) : std::string_view{};
                    if (IsStdlibModuleName(modName)) continue;
                    if (IsAotTypeDerivedFrom(*aotDescriptor_, &td, baseName)) {
                        return instantiateAotType(td);
                    }
                }
            }
        }

        lastError_ = "No UI entry function or root Window/UserControl/UIElement found.";
        return false;
    }

    bool MountScriptRootObject(ObjectRef candidate) {
        if (!candidate.valid()) {
            lastError_ = "MountScriptRootObject: invalid ObjectRef";
            return false;
        }
        const ScriptBackendView backend = MakeBackendView(
            domains_, programImage_.get(), interpreter_.get(), aotDescriptor_, aotContext_.get());
        const SymbolId candTypeId = domains_.uiHeap().objectTypeIdFast(candidate);
        if (IsTypeDerivedFrom(backend, candTypeId, "Application")) {
            if (const SymbolId initSym = FindBackendClassMethod(backend, candTypeId, "InitializeComponent", 0u); initSym != 0u) {
                const UnifiedValue args[1]{UnifiedValue{candidate}};
                (void)InvokeSymbol(initSym, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
            }
            UnifiedValue checkWin{};
            const bool hasMainWin = ReadSingleMember(backend, candidate, "MainWindow", checkWin) &&
                std::holds_alternative<ObjectRef>(checkWin) && std::get<ObjectRef>(checkWin).valid();
            if (!hasMainWin) {
                if (const SymbolId run1 = FindBackendClassMethod(backend, candTypeId, "Run", 1u); run1 != 0u) {
                    const UnifiedValue args[2]{UnifiedValue{candidate}, UnifiedValue{rs_rt::NullObject{}}};
                    (void)InvokeSymbol(run1, rs_rt::ValueSpan{args, 2u}, nullptr, DomainKind::UiPresentation);
                } else if (const SymbolId run0 = FindBackendClassMethod(backend, candTypeId, "Run", 0u); run0 != 0u) {
                    const UnifiedValue args[1]{UnifiedValue{candidate}};
                    (void)InvokeSymbol(run0, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
                }
            }
        }

        ObjectRef uiRoot = candidate;
        {
            UnifiedValue mainWinVal{};
            if (ReadSingleMember(backend, candidate, "MainWindow", mainWinVal)) {
                if (const auto* r = std::get_if<ObjectRef>(&mainWinVal); r && r->valid()) {
                    uiRoot = *r;
                }
            }
        }

        rootObject_ = uiRoot;
        rootObjectPin_ = domains_.uiHeap().retain(rootObject_);

        const SymbolId typeId = domains_.uiHeap().objectTypeIdFast(rootObject_);
        SymbolId deferredShowSym = 0u;
        SymbolId deferredLoadSym = 0u;
        if (typeId != 0u) {
            deferredShowSym = FindBackendClassMethod(backend, typeId, "Show", 0u);
            symbols_.stepGame = FindBackendClassMethod(backend, typeId, "StepGame", 1u);
            symbols_.rootSyncHudFromSim = FindBackendClassMethod(backend, typeId, "SyncHudFromSim", 0u);
            if (deferredShowSym == 0u && symbols_.windowShow != 0u && IsTypeDerivedFrom(backend, typeId, "Window")) {
                deferredShowSym = symbols_.windowShow;
            }
            if (symbols_.popupSetOverlayHost != 0u) {
                const UnifiedValue args[1]{UnifiedValue{rootObject_}};
                (void)InvokeSymbol(symbols_.popupSetOverlayHost, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
            }
            SymbolId tplSym = symbols_.applyTemplateSubtree != 0u
                ? symbols_.applyTemplateSubtree
                : FindBackendClassMethod(backend, typeId, "ApplyTemplate", 0u);
            if (tplSym == 0u) {
                tplSym = symbols_.controlApplyTemplate != 0u
                    ? symbols_.controlApplyTemplate
                    : symbols_.applyTemplate;
            }
            if (tplSym != 0u) {
                const UnifiedValue args[1]{UnifiedValue{rootObject_}};
                (void)InvokeSymbol(tplSym, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
            }
            deferredLoadSym = FindBackendClassMethod(backend, typeId, "EnsureLoadedSubtree", 0u);
            if (deferredLoadSym == 0u) {
                deferredLoadSym = symbols_.ensureLoadedSubtree;
            }
        }

        UnifiedValue handleVal{};
        if (!ReadSingleMember(backend, rootObject_, "__nativeHandle", handleVal)) {
            lastError_ = "Mounted root script object does not expose __nativeHandle";
            return false;
        }
        NativeHandle nh{};
        if (!handleVal.tryGetNativeHandle(nh)) {
            lastError_ = "Mounted root __nativeHandle is invalid";
            return false;
        }
        const VisualNodeId rootNode = world_.ResolveHandle(nh);
        if (!rootNode.IsValid()) {
            lastError_ = "Mounted root __nativeHandle does not resolve to a VisualNode";
            return false;
        }
        world_.SetRoot(rootNode);

        const float initW = std::max(1.0f, static_cast<float>(viewportWidth_) / dpiScale_);
        const float initH = std::max(1.0f, static_cast<float>(viewportHeight_) / dpiScale_);
        for (int pass = 0; pass < 3; ++pass) {
            world_.UpdateLayout(initW, initH);
            FlushBindings();
            if (world_.FlushTrackB() == 0u && !world_.HasLayoutOrTransformDirty()) {
                break;
            }
        }
        bool invokedShow = false;
        if (deferredShowSym != 0u) {
            const UnifiedValue args[1]{UnifiedValue{rootObject_}};
            invokedShow = InvokeSymbol(deferredShowSym, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
        }
        if (!invokedShow && deferredLoadSym != 0u) {
            const UnifiedValue args[1]{UnifiedValue{rootObject_}};
            (void)InvokeSymbol(deferredLoadSym, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
        }
        world_.UpdateLayout(initW, initH);
        FlushBindings();
        return true;
    }

    bool HandleScriptInputEvent(VisualNodeId nodeId, VisualCallbackFlags flag, const NativeInputEvent& ev) {
        const VisualNode* node = ActiveWorld().GetNode(nodeId);
        const bool allowNullNode =
            (flag == VisualCallback_PointerLeave ||
             flag == VisualCallback_PointerUp ||
             flag == VisualCallback_PointerMove ||
             flag == VisualCallback_PointerDown);
        if ((!node || !node->nativeHandle.valid()) && !allowNullNode) {
            return false;
        }
        domains_.setActiveDomain(DomainKind::UiPresentation);
        UnifiedValue res{};
        switch (flag) {
            case VisualCallback_PointerMove:
            case VisualCallback_PointerDown:
            case VisualCallback_PointerUp:
            case VisualCallback_PointerEnter:
            case VisualCallback_PointerLeave:
            case VisualCallback_MouseWheel: {
                if (symbols_.dispatchPointer == 0u) return false;
                const NativeHandle argHandle = (node && node->nativeHandle.valid()) ? node->nativeHandle : NativeHandle{};
                const UnifiedValue args[8]{
                    UnifiedValue{argHandle},
                    UnifiedValue{static_cast<std::int64_t>(static_cast<std::uint32_t>(flag))},
                    UnifiedValue{FloatValue{ev.x}},
                    UnifiedValue{FloatValue{ev.y}},
                    UnifiedValue{static_cast<std::int64_t>(static_cast<std::uint8_t>(ev.button))},
                    UnifiedValue{static_cast<std::int64_t>(ev.modifiers)},
                    UnifiedValue{FloatValue{ev.deltaX}},
                    UnifiedValue{FloatValue{ev.deltaY}},
                };
                if (!InvokeSymbol(symbols_.dispatchPointer, rs_rt::ValueSpan{args, 8u}, &res, DomainKind::UiPresentation)) {
                    return false;
                }
                bool handled = false;
                return res.tryGetBool(handled) && handled;
            }
            case VisualCallback_KeyDown:
            case VisualCallback_KeyUp: {
                if (symbols_.dispatchKey == 0u) return false;
                const UnifiedValue args[4]{
                    UnifiedValue{node->nativeHandle},
                    UnifiedValue{static_cast<std::int64_t>(static_cast<std::uint32_t>(flag))},
                    UnifiedValue{static_cast<std::int64_t>(static_cast<std::uint16_t>(ev.key))},
                    UnifiedValue{static_cast<std::int64_t>(ev.modifiers)},
                };
                if (!InvokeSymbol(symbols_.dispatchKey, rs_rt::ValueSpan{args, 4u}, &res, DomainKind::UiPresentation)) {
                    return false;
                }
                bool handled = false;
                return res.tryGetBool(handled) && handled;
            }
            case VisualCallback_TextInput: {
                if (symbols_.dispatchText == 0u) return false;
                const std::string text(ev.utf8Bytes.data(), ev.utf8Length);
                const UnifiedValue args[2]{UnifiedValue{node->nativeHandle}, UnifiedValue{StringValue{text}}};
                if (!InvokeSymbol(symbols_.dispatchText, rs_rt::ValueSpan{args, 2u}, &res, DomainKind::UiPresentation)) {
                    return false;
                }
                bool handled = false;
                return res.tryGetBool(handled) && handled;
            }
            case VisualCallback_FocusChanged: {
                if (symbols_.dispatchFocus == 0u) return false;
                const UnifiedValue args[2]{UnifiedValue{node->nativeHandle}, UnifiedValue{ev.isDown}};
                return InvokeSymbol(symbols_.dispatchFocus, rs_rt::ValueSpan{args, 2u}, nullptr, DomainKind::UiPresentation);
            }
            default:
                return false;
        }
    }

    Size HandleCustomMeasure(VisualWorld& world, VisualNodeId nodeId, Size availSize) {
        const VisualNode* node = world.GetNode(nodeId);
        if (!node) return Size{0.0f, 0.0f};
        if (symbols_.dispatchCustomMeasure != 0u && node->nativeHandle.valid()) {
            const float aw = std::isfinite(availSize.width) ? availSize.width : -1.0f;
            const float ah = std::isfinite(availSize.height) ? availSize.height : -1.0f;
            const UnifiedValue args[3]{UnifiedValue{node->nativeHandle}, UnifiedValue{FloatValue{aw}}, UnifiedValue{FloatValue{ah}}};
            domains_.setActiveDomain(DomainKind::UiPresentation);
            (void)InvokeSymbol(symbols_.dispatchCustomMeasure, rs_rt::ValueSpan{args, 3u}, nullptr, DomainKind::UiPresentation);
        }
        const VisualNode* updated = world.GetNode(nodeId);
        if (!updated) return Size{0.0f, 0.0f};
        const float marginH = std::max(0.0f, updated->layout.margin.left) + std::max(0.0f, updated->layout.margin.right);
        const float marginV = std::max(0.0f, updated->layout.margin.top) + std::max(0.0f, updated->layout.margin.bottom);
        const float padH = std::max(0.0f, updated->layout.padding.left) + std::max(0.0f, updated->layout.padding.right);
        const float padV = std::max(0.0f, updated->layout.padding.top) + std::max(0.0f, updated->layout.padding.bottom);
        auto axisDesired = [](float explicitDim, float minDim, float maxDim, float pad, float avail) noexcept -> float {
            const float lo = std::max(0.0f, std::isfinite(minDim) ? minDim : 0.0f);
            const float hi = (std::isfinite(maxDim) && maxDim >= lo) ? maxDim : 1e9f;
            if (std::isfinite(explicitDim)) return std::clamp(explicitDim, lo, hi);
            const float fb = std::max(pad, lo);
            if (std::isfinite(avail)) return std::clamp(fb, lo, std::min(hi, std::max(0.0f, avail)));
            return std::clamp(fb, lo, hi);
        };
        const float bw = axisDesired(updated->layout.width, updated->layout.minWidth, updated->layout.maxWidth, padH,
            std::isfinite(availSize.width) ? std::max(0.0f, availSize.width - marginH) : availSize.width);
        const float bh = axisDesired(updated->layout.height, updated->layout.minHeight, updated->layout.maxHeight, padV,
            std::isfinite(availSize.height) ? std::max(0.0f, availSize.height - marginV) : availSize.height);
        return Size{bw + marginH, bh + marginV};
    }

    void FlushBindings() {
        pendingScriptSync_ = false;
        scriptWakeRequested_ = false;
        if (symbols_.bindingFlush != 0u) {
            domains_.setActiveDomain(DomainKind::UiPresentation);
            (void)InvokeSymbol(symbols_.bindingFlush, rs_rt::ValueSpan{}, nullptr, DomainKind::UiPresentation);
        }
        hasFlushedBindings_ = true;
        lastFlushedObservableEpoch_ = domains_.globalObservableEpoch();
    }

    void FlushBindingsPostLayout() {
        if (symbols_.bindingFlushPostLayout == 0u) {
            FlushBindings();
            return;
        }
        domains_.setActiveDomain(DomainKind::UiPresentation);
        (void)InvokeSymbol(symbols_.bindingFlushPostLayout, rs_rt::ValueSpan{}, nullptr, DomainKind::UiPresentation);
    }

    bool DispatchPendingCanvasDraws() {
        if (symbols_.dispatchDraw == 0u) return false;
        const auto& canvasNodes = ActiveWorld().CanvasDrawNodes();
        if (canvasNodes.empty()) return false;
        std::vector<VisualNodeId> snapshot(canvasNodes.begin(), canvasNodes.end());
        bool any = false;
        for (const VisualNodeId nid : snapshot) {
            const VisualNode* node = ActiveWorld().GetNode(nid);
            if (!node || !node->nativeHandle.valid()) continue;
            const float cw = node->layout.layoutRect.width;
            const float ch = node->layout.layoutRect.height;
            const std::uint64_t key = VisualNodeKey(nid);
            auto it = lastCanvasDrawSizes_.find(key);
            const bool sizeChanged = (it == lastCanvasDrawSizes_.end()) ||
                std::fabs(it->second.first - cw) > 0.25f || std::fabs(it->second.second - ch) > 0.25f;
            if (node->drawDirty || !ActiveDrawBuffer().FindCommands(nid) || sizeChanged) {
                lastCanvasDrawSizes_[key] = {cw, ch};
                const UnifiedValue args[1]{UnifiedValue{node->nativeHandle}};
                domains_.setActiveDomain(DomainKind::UiPresentation);
                (void)InvokeSymbol(symbols_.dispatchDraw, rs_rt::ValueSpan{args, 1u}, nullptr, DomainKind::UiPresentation);
                any = true;
            }
        }
        return any;
    }

    bool FlushPendingSimCommands(bool) {
        if (domains_.pendingSimCommandCount() == 0u) return false;
        if (domains_.HasSimCommandForwarder()) {
            const std::size_t forwarded = domains_.flushSimCommandsToForwarder();
            if (forwarded > 0u) {
                pendingScriptSync_ = true;
                return true;
            }
            return false;
        }
        domains_.setActiveDomain(DomainKind::SimDeterministic);
        std::size_t ran = 0u;
        if (programImage_) {
            if (Interpreter* simInterp = EnsureSimInterpreter()) {
                ran = domains_.flushSimCommands(*simInterp);
            }
        } else if (simAotContext_) {
            ran = domains_.flushSimCommands(*simAotContext_);
        }
        domains_.setActiveDomain(DomainKind::UiPresentation);
        if (ran > 0u) {
            pendingScriptSync_ = true;
            return true;
        }
        return false;
    }

    bool HasHeadlessHudExternalTextures(const RenderFramePacket& pkt) {
        if (!resourceStore_) return false;
        NativeTextureHandle handle{};
        for (const auto& b : pkt.mainBatches) {
            if ((b.imageSlotId != 0u && resourceStore_->Images().TryGetExternalTextureHandle(b.imageSlotId, handle)) ||
                (b.auxImageSlotId != 0u && resourceStore_->Images().TryGetExternalTextureHandle(b.auxImageSlotId, handle))) {
                return true;
            }
        }
        return false;
    }

    void SyncGpuAtlasAndTexturesLocked(std::vector<HeadlessHudAtlasChange>* changes = nullptr) {
        std::vector<AtlasDeltaUpload> uploads;
        std::vector<std::uint32_t> released;
        {
            std::lock_guard<std::mutex> lock(packetBuildMutex_);
            uploads.swap(pendingAtlasUploads_);
            released.swap(pendingReleasedSlots_);
        }
        if (changes) {
            changes->reserve(uploads.size() + released.size());
            for (const auto& up : uploads) {
                changes->push_back({up.target, up.slotId, up.region, up.fullWidth, up.fullHeight, up.isFullReplace});
            }
            for (const auto slot : released) changes->push_back({AtlasUploadTarget::ImageSlot, slot, {}, 0u, 0u, true});
        }
        for (const std::uint32_t relSlot : released) {
            auto it = imageSlotTextures_.find(relSlot);
            if (it != imageSlotTextures_.end()) {
                if (it->second.IsValid()) {
                    device_->DestroyTexture(it->second);
                }
                imageSlotTextures_.erase(it);
                imageSlotTexDescs_.erase(relSlot);
            }
        }
        for (const AtlasDeltaUpload& up : uploads) {
            if (up.target == AtlasUploadTarget::UnifiedUiAtlas) {
                const void* px = AtlasUploadPixelData(up);
                if (!px || up.region.width == 0u || up.region.height == 0u) continue;
                if (!uiAtlasTex_.IsValid() || up.isFullReplace) {
                    if (!uiAtlasTex_.IsValid()) {
                        TextureDesc td{};
                        td.width = up.fullWidth > 0u ? up.fullWidth : 1024u;
                        td.height = up.fullHeight > 0u ? up.fullHeight : 1024u;
                        td.format = up.format;
                        td.isDynamic = true;
                        uiAtlasTex_ = device_->CreateTexture(td, up.isFullReplace ? px : nullptr);
                        if (!up.isFullReplace && uiAtlasTex_.IsValid()) {
                            device_->UpdateTextureRegion(uiAtlasTex_, up.region, px, up.region.width * 4u);
                        }
                    } else {
                        device_->UpdateTextureRegion(uiAtlasTex_, up.region, px, up.region.width * 4u);
                    }
                } else {
                    device_->UpdateTextureRegion(uiAtlasTex_, up.region, px, up.region.width * 4u);
                }
                continue;
            }

            if (up.isExternal) {
                auto it = imageSlotTextures_.find(up.slotId);
                if (it != imageSlotTextures_.end() && it->second.IsValid()) {
                    device_->DestroyTexture(it->second);
                }
                TextureHandle tex = device_->WrapExternalTexture(up.externalHandle);
                if (!tex.IsValid()) {
                    if (const void* px = AtlasUploadPixelData(up);
                        px != nullptr && up.fullWidth > 0u && up.fullHeight > 0u) {
                        TextureDesc td{};
                        td.width = up.fullWidth;
                        td.height = up.fullHeight;
                        td.format = TextureFormat::RGBA8_UNORM;
                        td.isSrgb = IsSrgbTextureFormat(td.format);
                        td.isDynamic = true;
                        tex = device_->CreateTexture(td, px);
                    }
                }
                imageSlotTextures_[up.slotId] = tex;
                imageSlotTexDescs_.erase(up.slotId);
                continue;
            }

            const void* px = AtlasUploadPixelData(up);
            if (!px || up.region.width == 0u || up.region.height == 0u) continue;
            const std::uint32_t bpp = TextureFormatBytesPerPixelOrBlock(up.format);
            auto it = imageSlotTextures_.find(up.slotId);
            const auto descIt = imageSlotTexDescs_.find(up.slotId);
            const bool canReuseInPlace =
                (it != imageSlotTextures_.end() && it->second.IsValid()) &&
                (descIt != imageSlotTexDescs_.end()) &&
                descIt->second.width == up.fullWidth &&
                descIt->second.height == up.fullHeight &&
                descIt->second.format == up.format &&
                !IsCompressedTextureFormat(up.format);
            if (it == imageSlotTextures_.end() || !it->second.IsValid() || (up.isFullReplace && !canReuseInPlace)) {
                if (it != imageSlotTextures_.end() && it->second.IsValid()) {
                    device_->DestroyTexture(it->second);
                }
                TextureDesc td{};
                td.width = up.fullWidth;
                td.height = up.fullHeight;
                td.format = up.format;
                td.isSrgb = IsSrgbTextureFormat(up.format);
                td.isDynamic = true;
                imageSlotTextures_[up.slotId] = device_->CreateTexture(td, up.isFullReplace ? px : nullptr);
                imageSlotTexDescs_[up.slotId] = SlotTexDesc{up.fullWidth, up.fullHeight, up.format};
                if (!up.isFullReplace && imageSlotTextures_[up.slotId].IsValid()) {
                    device_->UpdateTextureRegion(imageSlotTextures_[up.slotId], up.region, px, up.region.width * bpp);
                }
            } else {
                const RectU32 uploadRect = up.isFullReplace
                    ? RectU32{0u, 0u, up.fullWidth, up.fullHeight}
                    : up.region;
                device_->UpdateTextureRegion(it->second, uploadRect, px, uploadRect.width * bpp);
            }
        }
    }

    TextureHandle EnsureFallbackWhiteTexLocked() {
        if (fallbackWhiteTex_.IsValid()) {
            return fallbackWhiteTex_;
        }
        TextureDesc td{};
        td.width = 1u;
        td.height = 1u;
        td.format = TextureFormat::RGBA8_UNORM;
        constexpr std::uint8_t kWhite[4]{255u, 255u, 255u, 255u};
        fallbackWhiteTex_ = device_->CreateTexture(td, kWhite);
        return fallbackWhiteTex_;
    }

    TextureHandle ResolveMtsdfMaskTexLocked(std::uint64_t hash, const AxbMtsdfPathEntry* entry) {
        if (hash == 0u || !entry || entry->cellWidth == 0u || entry->cellHeight == 0u ||
            entry->mtsdfRgbaPixels.size() < static_cast<std::size_t>(entry->cellWidth) * entry->cellHeight * 4u) {
            return TextureHandle::Invalid();
        }
        if (auto it = mtsdfMaskTextures_.find(hash); it != mtsdfMaskTextures_.end() && it->second.IsValid()) {
            return it->second;
        }
        TextureDesc td{};
        td.width = entry->cellWidth;
        td.height = entry->cellHeight;
        td.format = TextureFormat::RGBA8_UNORM;
        const TextureHandle h = device_->CreateTexture(td, entry->mtsdfRgbaPixels.data());
        if (h.IsValid()) {
            mtsdfMaskTextures_[hash] = h;
        }
        return h;
    }

    void UploadPacketGeometryLocked(const RenderFramePacket& pkt) {
        const std::uint64_t frameGen = device_->BeginFrameGeneration();
        if (frameGen != 0u &&
            uploadedDevice_ == device_ &&
            uploadedBeginFrameGen_ == frameGen &&
            uploadedPacketSequence_ == pkt.frameSequence) {
            return;
        }
        baseVertexByteOffset_ = 0u;
        baseClipWFloatOffset_ = 0u;
        baseDynamicIndexOffset_ = 0u;
        hasDynamicIndexUpload_ = false;
        if (!pkt.vertices.empty()) {
            const std::size_t bytes = pkt.vertices.size() * sizeof(AeroVertex);
            if (void* dst = device_->MapVertices(bytes, baseVertexByteOffset_)) {
                std::memcpy(dst, pkt.vertices.data(), bytes);
            }
            device_->UnmapVertices();
        }
        if (!pkt.dynamicMeshIndices.empty()) {
            if (std::uint16_t* dstIdx = device_->MapDynamicIndices(pkt.dynamicMeshIndices.size(), baseDynamicIndexOffset_)) {
                std::memcpy(dstIdx, pkt.dynamicMeshIndices.data(), pkt.dynamicMeshIndices.size() * sizeof(std::uint16_t));
                hasDynamicIndexUpload_ = true;
            }
            device_->UnmapDynamicIndices();
        }
        if (!pkt.clipW.empty()) {
            if (float* dstW = device_->MapClipW(pkt.clipW.size(), baseClipWFloatOffset_)) {
                std::memcpy(dstW, pkt.clipW.data(), pkt.clipW.size() * sizeof(float));
            }
            device_->UnmapClipW();
        }
        uploadedDevice_ = device_;
        uploadedBeginFrameGen_ = frameGen;
        uploadedPacketSequence_ = pkt.frameSequence;
    }

    void DrawCompositePassLocked(
        const NativeCommandContext& cmdCtx,
        const RenderFramePacket& pkt,
        std::uint32_t passIndex,
        bool isBackdrop,
        std::uint32_t vpW,
        std::uint32_t vpH,
        bool originTopLeft,
        TextureHandle whiteFallback) {
        if (passIndex >= pkt.offscreenPasses.size() || passIndex >= passResolvedTextures_.size()) {
            return;
        }
        const TextureHandle resTex = passResolvedTextures_[passIndex];
        if (!resTex.IsValid()) {
            return;
        }
        const OffscreenPassNode& pass = pkt.offscreenPasses[passIndex];
        if (isBackdrop) {
            const int bx0 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                ? SafeFloorToInt(pass.maskDestRect.x, 0, static_cast<int>(vpW))
                : static_cast<int>(std::min(pass.boundsPx.x, vpW));
            const int by0 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                ? SafeFloorToInt(pass.maskDestRect.y, 0, static_cast<int>(vpH))
                : static_cast<int>(std::min(pass.boundsPx.y, vpH));
            const int bx1 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                ? SafeCeilToInt(pass.maskDestRect.x + pass.maskDestRect.width, bx0, static_cast<int>(vpW))
                : static_cast<int>(std::min(pass.boundsPx.x + pass.boundsPx.width, vpW));
            const int by1 = (pass.maskDestRect.width > 0.0f && pass.maskDestRect.height > 0.0f)
                ? SafeCeilToInt(pass.maskDestRect.y + pass.maskDestRect.height, by0, static_cast<int>(vpH))
                : static_cast<int>(std::min(pass.boundsPx.y + pass.boundsPx.height, vpH));
            if (bx1 <= bx0 || by1 <= by0) {
                return;
            }
            const float fx0 = static_cast<float>(bx0);
            const float fy0 = static_cast<float>(by0);
            const float fx1 = static_cast<float>(bx1);
            const float fy1 = static_cast<float>(by1);
            const float fVpW = static_cast<float>(vpW);
            const float fVpH = static_cast<float>(vpH);
            const float u0 = fx0 / fVpW;
            const float u1 = fx1 / fVpW;
            const float vTop = originTopLeft ? (fy0 / fVpH) : (1.0f - fy0 / fVpH);
            const float vBot = originTopLeft ? (fy1 / fVpH) : (1.0f - fy1 / fVpH);

            EffectUniformParams bp{};
            bp.passMode = 12u;
            bp.uvMinX = (fx0 + 0.5f) / fVpW;
            bp.uvMaxX = std::max(bp.uvMinX, (fx1 - 0.5f) / fVpW);
            bp.uvMinY = originTopLeft ? ((fy0 + 0.5f) / fVpH) : (1.0f - (fy1 - 0.5f) / fVpH);
            bp.uvMaxY = originTopLeft ? std::max(bp.uvMinY, (fy1 - 0.5f) / fVpH) : std::max(bp.uvMinY, 1.0f - (fy0 + 0.5f) / fVpH);
            bp.maskGradPts = {fx0, fy0, 1.0f / std::max(1.0f, fx1 - fx0), 1.0f / std::max(1.0f, fy1 - fy0)};
            bp.maskStopAlphas = {1.0f, 0.0f, std::clamp(pass.maskOpacity * pass.effectOpacity, 0.0f, 1.0f), 0.0f};
            TextureHandle maskAuxTex = whiteFallback;
            if (pass.maskMtsdfHash != 0u) {
                const AxbMtsdfPathEntry* maskEntry = renderTree_.FindMtsdfEntry(pass.maskMtsdfHash);
                if (!maskEntry && resourceStore_) {
                    maskEntry = resourceStore_->FindMtsdfPath(pass.maskMtsdfHash);
                }
                const TextureHandle mTex = ResolveMtsdfMaskTexLocked(pass.maskMtsdfHash, maskEntry);
                if (maskEntry && mTex.IsValid() && maskEntry->cellWidth > 0u && maskEntry->cellHeight > 0u) {
                    const float cellW = static_cast<float>(maskEntry->cellWidth);
                    const float cellH = static_cast<float>(maskEntry->cellHeight);
                    const float safeRange = std::max(maskEntry->pxRange, 1.0f);
                    const float padTexels = std::ceil(safeRange) + 1.0f;
                    const float usableW = std::max(2.0f, cellW - 2.0f * padTexels);
                    const float usableH = std::max(2.0f, cellH - 2.0f * padTexels);
                    const float uniformScale = std::min(
                        usableW / std::max(1e-3f, maskEntry->boundsW),
                        usableH / std::max(1e-3f, maskEntry->boundsH));
                    const float scaledW = std::max(1e-3f, maskEntry->boundsW * uniformScale);
                    const float scaledH = std::max(1e-3f, maskEntry->boundsH * uniformScale);
                    const float cellBoxX0 = (cellW - scaledW) * 0.5f;
                    const float cellBoxY0 = (cellH - scaledH) * 0.5f;
                    const float cellRenderedW = (fx1 - fx0) * (cellW / scaledW);
                    const float cellRenderedH = (fy1 - fy0) * (cellH / scaledH);
                    bp.maskStopOffsets = {
                        cellBoxX0 / cellW,
                        cellBoxY0 / cellH,
                        scaledW / cellW,
                        scaledH / cellH};
                    bp.maskStopAlphas[0] = std::max(1.0f, safeRange * 0.5f * ((cellRenderedW / cellW) + (cellRenderedH / cellH)));
                    bp.maskStopAlphas[3] = 1.0f;
                    maskAuxTex = mTex;
                }
            }
            DrawEffectQuadLocked(
                cmdCtx,
                fx0,
                fy0,
                fx1,
                fy1,
                u0,
                vTop,
                u1,
                vBot,
                vpW,
                vpH,
                resTex,
                maskAuxTex,
                BlendingMode::Normal,
                bp,
                0xFFFFFFFFu,
                pass.clipActive,
                pass.clipRectPx);
            return;
        }

        const RectU32& pb = (pass.paddedBoundsPx.width > 0u && pass.paddedBoundsPx.height > 0u)
            ? pass.paddedBoundsPx
            : pass.boundsPx;
        const int cx0 = static_cast<int>(std::min(pb.x, vpW));
        const int cy0 = static_cast<int>(std::min(pb.y, vpH));
        const int cx1 = static_cast<int>(std::min(pb.x + pb.width, vpW));
        const int cy1 = static_cast<int>(std::min(pb.y + pb.height, vpH));
        if (cx1 <= cx0 || cy1 <= cy0) {
            return;
        }
        const float fx0 = static_cast<float>(cx0);
        const float fy0 = static_cast<float>(cy0);
        const float fx1 = static_cast<float>(cx1);
        const float fy1 = static_cast<float>(cy1);
        const float fVpW = static_cast<float>(vpW);
        const float fVpH = static_cast<float>(vpH);
        const float u0 = fx0 / fVpW;
        const float u1 = fx1 / fVpW;
        const float vTop = originTopLeft ? (fy0 / fVpH) : (1.0f - fy0 / fVpH);
        const float vBot = originTopLeft ? (fy1 / fVpH) : (1.0f - fy1 / fVpH);

        EffectUniformParams cp{};
        cp.passMode = 0u;
        cp.paramX = 1.0f;
        cp.paramY = 1.0f;
        cp.uvMinX = (fx0 + 0.5f) / fVpW;
        cp.uvMaxX = std::max(cp.uvMinX, (fx1 - 0.5f) / fVpW);
        cp.uvMinY = originTopLeft ? ((fy0 + 0.5f) / fVpH) : (1.0f - (fy1 - 0.5f) / fVpH);
        cp.uvMaxY = originTopLeft ? std::max(cp.uvMinY, (fy1 - 0.5f) / fVpH) : std::max(cp.uvMinY, 1.0f - (fy0 + 0.5f) / fVpH);
        DrawEffectQuadLocked(
            cmdCtx,
            fx0,
            fy0,
            fx1,
            fy1,
            u0,
            vTop,
            u1,
            vBot,
            vpW,
            vpH,
            resTex,
            whiteFallback,
            pass.blendMode,
            cp,
            0xFFFFFFFFu,
            pass.clipActive,
            pass.clipRectPx);
    }

    bool EnsurePooledRtLocked(PooledRenderTarget& rt, std::uint32_t w, std::uint32_t h, bool needStencil = false) {
        if (w == 0u || h == 0u) return false;
        if (rt.handle.IsValid() && rt.width == w && rt.height == h && (!needStencil || rt.hasStencil)) {
            return true;
        }
        if (rt.handle.IsValid()) {
            device_->DestroyRenderTarget(rt.handle);
            rt = PooledRenderTarget{};
        }
        RenderTargetDesc desc{};
        desc.width = w;
        desc.height = h;
        desc.format = TextureFormat::RGBA8_UNORM;
        desc.outputEncoding = outputEncoding_;
        desc.paperWhiteNits = paperWhiteNits_;
        desc.needStencil = needStencil;
        rt.handle = device_->CreateRenderTarget(desc);
        if (!rt.handle.IsValid()) {
            return false;
        }
        rt.width = w;
        rt.height = h;
        rt.format = desc.format;
        rt.hasStencil = needStencil;
        return true;
    }

    PooledRenderTarget& EnsurePassResultRtLocked(std::size_t passIdx, std::uint32_t w, std::uint32_t h) {
        if (passIdx >= passResultRts_.size()) {
            passResultRts_.resize(passIdx + 1u);
        }
        (void)EnsurePooledRtLocked(passResultRts_[passIdx], w, h);
        return passResultRts_[passIdx];
    }

    CustomShaderHandle ResolveCustomShaderLocked(std::uint64_t shaderKey) {
        if (shaderKey == 0u) {
            return CustomShaderHandle::Invalid();
        }
        auto it = customShaders_.find(shaderKey);
        if (it != customShaders_.end()) {
            return it->second;
        }
        if (shaderKey == kBuiltinPlasmaShaderKey) {
            CustomShaderPackage pkg{};
            if (BuildBuiltinCustomShaderPackage(BuiltinShaderId::PlasmaBrush, device_->Kind(), pkg)) {
                const CustomShaderHandle h = device_->RegisterCustomShader(pkg);
                customShaders_[shaderKey] = h;
                return h;
            }
        }
        return CustomShaderHandle::Invalid();
    }

    void IssuePacketBatchLocked(
        const NativeCommandContext& cmdCtx,
        const RenderFramePacket& pkt,
        const RenderBatchRecord& batch,
        std::uint32_t vpW,
        std::uint32_t vpH,
        const RectU32* damage = nullptr) {
        if (batch.vertexCount == 0u) return;
        RenderBatchCommand cmd{};
        cmd.pipeline = batch.pipeline;
        cmd.vertexByteOffset = baseVertexByteOffset_ + static_cast<std::size_t>(batch.firstVertex) * sizeof(AeroVertex);
        cmd.vertexCount = batch.vertexCount;
        cmd.isTriangleList = batch.isTriangleList;
        cmd.isIndexedDynamicMesh = batch.isIndexedDynamicMesh && hasDynamicIndexUpload_;
        cmd.dynamicIndexOffset = cmd.isIndexedDynamicMesh ? (baseDynamicIndexOffset_ + batch.firstIndex) : 0u;
        cmd.stencilMode = batch.stencilMode;
        cmd.stencilClipMask = batch.stencilClipMask;
        cmd.indexCount = batch.isIndexedDynamicMesh
            ? batch.indexCount
            : (batch.isTriangleList ? batch.vertexCount : ((batch.vertexCount / 4u) * 6u));
        cmd.hasPerspective3D = batch.hasPerspective3D;
        cmd.clipWFloatOffset = (batch.hasPerspective3D && batch.firstClipW != RenderBatchRecord::kNoClipW)
            ? (baseClipWFloatOffset_ + batch.firstClipW)
            : 0u;
        cmd.uiAtlasTex = uiAtlasTex_;
        auto findImg = [&](std::uint32_t slotId) -> TextureHandle {
            if (auto it = imageSlotTextures_.find(slotId); it != imageSlotTextures_.end() && it->second.IsValid()) {
                return it->second;
            }
            return EnsureFallbackWhiteTexLocked();
        };
        cmd.imageTex = findImg(batch.imageSlotId);
        cmd.auxTex = (batch.auxImageSlotId > 0u) ? findImg(batch.auxImageSlotId) : cmd.imageTex;
        if (batch.pipeline == RenderPipelineKind::CustomBrush) {
            cmd.customShader = batch.customShader.IsValid()
                ? batch.customShader
                : ResolveCustomShaderLocked(batch.customShaderKey);
            cmd.customUserParams = batch.customUserParams;
            cmd.customUserParamBytes = batch.customUserParamBytes;
        }
        cmd.blendMode = batch.blendMode;
        cmd.scissorActive = batch.scissorActive;
        cmd.scissorRect = batch.scissorRectPx;
        if (damage) {
            cmd.scissorRect = cmd.scissorActive ? IntersectHeadlessHudScissor(cmd.scissorRect, *damage) : *damage;
            if (cmd.scissorRect.width == 0u || cmd.scissorRect.height == 0u) return;
            cmd.scissorActive = true;
        }
        cmd.viewportWidth = static_cast<float>(vpW);
        cmd.viewportHeight = static_cast<float>(vpH);
        cmd.dpiScale = pkt.dpiScale;
        cmd.outputEncoding = pkt.outputEncoding;
        cmd.paperWhiteNits = pkt.paperWhiteNits;
        device_->DrawBatch(cmdCtx, cmd);
    }

    void DrawEffectQuadLocked(
        const NativeCommandContext& cmdCtx,
        float x0,
        float y0,
        float x1,
        float y1,
        float u0,
        float vTop,
        float u1,
        float vBot,
        std::uint32_t vpW,
        std::uint32_t vpH,
        TextureHandle srcTex,
        TextureHandle auxTex,
        BlendingMode blendMode,
        const EffectUniformParams& ep,
        std::uint32_t packedColorRgba = 0xFFFFFFFFu,
        bool scissorActive = false,
        RectU32 scissorRect = RectU32{}) {
        const auto verts = MakeEffectQuadVertices(x0, y0, x1, y1, u0, vTop, u1, vBot, packedColorRgba);
        std::size_t off = 0u;
        void* dst = device_->MapVertices(sizeof(verts), off);
        if (dst) {
            std::memcpy(dst, verts.data(), sizeof(verts));
        }
        device_->UnmapVertices();
        if (!dst) {
            return;
        }
        RenderBatchCommand cmd{};
        cmd.pipeline = RenderPipelineKind::EffectPostProcess;
        cmd.vertexByteOffset = off;
        cmd.vertexCount = 4u;
        cmd.indexCount = 6u;
        cmd.hasPerspective3D = false;
        cmd.uiAtlasTex = uiAtlasTex_;
        cmd.imageTex = srcTex;
        cmd.auxTex = auxTex;
        cmd.blendMode = blendMode;
        cmd.scissorActive = scissorActive;
        cmd.scissorRect = scissorRect;
        cmd.viewportWidth = static_cast<float>(vpW);
        cmd.viewportHeight = static_cast<float>(vpH);
        cmd.dpiScale = 1.0f;
        cmd.outputEncoding = outputEncoding_;
        cmd.paperWhiteNits = paperWhiteNits_;
        cmd.effectParams = ep;
        cmd.effectParams.packedColorRgba = packedColorRgba;
        device_->DrawBatch(cmdCtx, cmd);
    }

    struct RayPointerState {
        bool active = false;
        std::uint32_t pointerId = 0u;
        std::uint8_t buttonMask = 0u;
        Point lastLogicalPos{};
    };

    [[nodiscard]] RayPointerState* FindRayPointerState(std::uint32_t pointerId) noexcept {
        for (RayPointerState& s : rayButtonStates_) {
            if (s.active && s.pointerId == pointerId) {
                return &s;
            }
        }
        return nullptr;
    }

    [[nodiscard]] RayPointerState* FindOrAllocRayPointerState(std::uint32_t pointerId) noexcept {
        if (RayPointerState* existing = FindRayPointerState(pointerId)) {
            return existing;
        }
        for (RayPointerState& s : rayButtonStates_) {
            if (!s.active) {
                s = RayPointerState{};
                s.active = true;
                s.pointerId = pointerId;
                return &s;
            }
        }
        return nullptr;
    }

    std::shared_ptr<IRenderDevice> ownedDevice_;
    IRenderDevice* device_ = nullptr;
    std::shared_ptr<UIResourceStore> resourceStore_;

    mutable ExecutionDomainContext domains_;
    VisualWorld world_;
    DrawingCommandBuffer drawBuffer_;
    VisualAnimationEngine animEngine_;
    UIHostPlatformHooks platformHooks_{};
    VisualInputRouter inputRouter_;
    PagedRenderTree renderTree_;

    VisualWorld* externalWorld_ = nullptr;
    DrawingCommandBuffer* externalDrawBuffer_ = nullptr;

    std::shared_ptr<const ProgramImage> programImage_;
    std::unique_ptr<Interpreter> interpreter_;
    mutable std::unique_ptr<Interpreter> simInterpreter_;
    const realscript::aot::ProgramDescriptor* aotDescriptor_ = nullptr;
    std::unordered_map<std::uint64_t, const realscript::aot::TypeDescriptor*> aotPrebuiltTypes_;
    std::unordered_map<std::uint64_t, const realscript::aot::FunctionDescriptor*> aotPrebuiltFunctions_;
    std::unique_ptr<realscript::aot::ExecutionContext> aotContext_;
    std::unique_ptr<realscript::aot::ExecutionContext> simAotContext_;
    std::shared_ptr<BindingRegistry> bindings_;
    std::string preferredEntryClass_;
    std::string entryClassName_;
    std::string entryFunctionName_;
    std::string lastError_;

    CachedDispatchSymbols symbols_{};
    ObjectRef rootObject_{};
    PersistentRoot rootObjectPin_{};
    ObjectRef simObject_{};
    PersistentRoot simObjectPin_{};

    std::function<void(float)> simTickCallback_;
    std::function<void(const ProgramImage*, ExecutionDomainContext&)> onInstallStencilJit_;
    std::function<void()> onResetStencilJit_;
    std::unordered_map<std::uint64_t, std::pair<float, float>> lastCanvasDrawSizes_;
    Size lastNotifiedViewport_{-1.0f, -1.0f};

    std::uint32_t viewportWidth_ = 1280u;
    std::uint32_t viewportHeight_ = 720u;
    float dpiScale_ = 1.0f;
    OutputColorEncoding outputEncoding_ = OutputColorEncoding::GammaSRGB;
    float paperWhiteNits_ = 80.0f;
    Color clearColor_{0.059f, 0.090f, 0.165f, 1.0f};
    bool clearMainTarget_ = true;
    bool standaloneSelfBackdropCapture_ = false;

    bool inUpdate_ = false;
    bool forceRenderSync_ = true;
    bool pendingScriptSync_ = true;
    bool hasFlushedBindings_ = false;
    bool scriptWakeRequested_ = false;
    std::uint64_t lastFlushedObservableEpoch_ = 0u;
    std::uint64_t packetSequence_ = 0u;

    std::mutex packetBuildMutex_;
    AtlasSyncTracker atlasTracker_{};
    std::array<std::shared_ptr<RenderFramePacket>, 4> packetPool_{};
    std::shared_ptr<const RenderFramePacket> headlessHudPreviousPacket_;
    std::vector<HeadlessHudQuad> headlessHudPreviousQuads_;
    std::vector<HeadlessHudQuad> headlessHudCurrentQuads_;
    std::vector<std::uint8_t> headlessHudClear_;
    RenderTargetHandle headlessHudTarget_{};
    IRenderDevice* headlessHudDevice_ = nullptr;
    std::uint32_t headlessHudGradientRevision_ = 0u;
    const UIResourceStore* headlessHudResourceStore_ = nullptr;
    std::vector<AtlasDeltaUpload> pendingAtlasUploads_;
    std::vector<std::uint32_t> pendingReleasedSlots_;
    std::shared_ptr<const RenderFramePacket> publishedPacket_;

    std::mutex gpuMutex_;
    IRenderDevice* uploadedDevice_ = nullptr;
    std::uint64_t uploadedBeginFrameGen_ = 0u;
    std::uint64_t uploadedPacketSequence_ = 0u;
    std::size_t baseVertexByteOffset_ = 0u;
    std::size_t baseClipWFloatOffset_ = 0u;
    std::size_t baseDynamicIndexOffset_ = 0u;
    bool hasDynamicIndexUpload_ = false;

    TextureHandle uiAtlasTex_{};
    TextureHandle fallbackWhiteTex_{};
    struct SlotTexDesc {
        std::uint32_t width = 0u;
        std::uint32_t height = 0u;
        TextureFormat format = TextureFormat::RGBA8_UNORM;
    };
    std::unordered_map<std::uint32_t, TextureHandle> imageSlotTextures_;
    std::unordered_map<std::uint32_t, SlotTexDesc> imageSlotTexDescs_;
    std::unordered_map<std::uint64_t, TextureHandle> mtsdfMaskTextures_;
    std::unordered_map<std::uint64_t, CustomShaderHandle> customShaders_;

    PooledRenderTarget effectOrigRt_{};
    PooledRenderTarget effectPingRt_{};
    PooledRenderTarget effectPongRt_{};
    PooledRenderTarget backdropCropRt_{};
    PooledRenderTarget standaloneSceneRt_{};
    std::array<PooledRenderTarget, 2> halfBlurRts_{};
    std::array<PooledRenderTarget, 2> quarterBlurRts_{};
    std::array<PooledRenderTarget, 2> eighthBlurRts_{};
    std::vector<PooledRenderTarget> passResultRts_;
    std::vector<TextureHandle> passResolvedTextures_;
    std::array<RayPointerState, VisualInputRouter::kMaxPointers> rayButtonStates_{};
};

std::unique_ptr<IView> CreateView(const ViewConfig& config) {
    return std::make_unique<ViewRuntime>(config);
}

} // namespace aero
