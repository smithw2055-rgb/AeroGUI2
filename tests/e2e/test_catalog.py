from __future__ import annotations

from dataclasses import dataclass
from typing import Callable, Dict, List, Optional, Sequence, Tuple


VALID_STATUSES = ("PASS", "FAIL", "SKIP_UNAVAILABLE_SDK")


@dataclass(frozen=True)
class FeatureSpec:
    id: str
    name: str
    milestone: str
    sources: Tuple[str, ...]
    tier1_min: int = 5
    tier2_min: int = 5


@dataclass(frozen=True)
class BoundarySpec:
    id: str
    name: str
    description: str


@dataclass(frozen=True)
class TestCase:
    id: str
    tier: int
    feature: str
    name: str
    fn: Callable[..., "TestResult"]
    boundary: str = ""
    backends: Tuple[str, ...] = ()
    features: Tuple[str, ...] = ()


@dataclass
class TestResult:
    id: str
    tier: int
    feature: str
    name: str
    status: str
    duration_ms: float
    detail: str
    command: str

    def to_dict(self) -> Dict[str, object]:
        return {
            "id": self.id,
            "tier": self.tier,
            "feature": self.feature,
            "name": self.name,
            "status": self.status,
            "duration_ms": round(self.duration_ms, 2),
            "detail": self.detail,
            "command": self.command,
        }


FEATURES: Tuple[FeatureSpec, ...] = (
    FeatureSpec("F1", "AeroGUI::Foundation Providers", "M1", ("ORIGINAL_REQUEST R1", "MULTI_GPU §5.5", "PROJECT #1")),
    FeatureSpec("F2", "AeroGUI::Render Core & Software RHI", "M1", ("ORIGINAL_REQUEST R1", "MULTI_GPU §2.2-2.3", "PROJECT #2")),
    FeatureSpec("F3", "DeviceCaps & Coordinate/NDC Normalization", "M1", ("MULTI_GPU §2.1", "PROJECT #3")),
    FeatureSpec("F4", "64-bit NativeTextureHandle & NativeCommandContext", "M1", ("MULTI_GPU §2.2", "PROJECT #4")),
    FeatureSpec("F5", "Texture Format Support (RGBA8/SRGB/R8/16F/10A2/BC1-7/ASTC)", "M1", ("MULTI_GPU §2.3/4.4", "PROJECT #5")),
    FeatureSpec("F6", "RenderFramePacket Lock-Free Snapshot", "M1", ("MULTI_GPU §3", "PROJECT #6")),
    FeatureSpec("F7", "N-Frame Compact Upload Ring", "M1", ("MULTI_GPU §3", "PROJECT #7")),
    FeatureSpec("F8", "Authoritative HLSL/Slang + aero-shader-baker AOT Pipeline", "M2", ("ORIGINAL_REQUEST R1/R2", "MULTI_GPU §4.1", "PROJECT #8")),
    FeatureSpec("F9", "CustomShader Slot & GPU PlasmaBrush", "M2", ("ORIGINAL_REQUEST R1/AC", "MULTI_GPU §4.2", "PROJECT #9")),
    FeatureSpec("F10", "Color Space & HDR Pipeline", "M2", ("MULTI_GPU §4.4", "PROJECT #10")),
    FeatureSpec("F11", "Two-Stage RenderOffscreen/RenderMainPass & GPU BackdropBlur", "M3", ("ORIGINAL_REQUEST AC", "MULTI_GPU §4.3", "PROJECT #11")),
    FeatureSpec("F12", "AeroGUI::RhiGL & AeroGUI::RhiWebGL2", "M3", ("MULTI_GPU §2.3/6", "PROJECT #12")),
    FeatureSpec("F13", "Multi-Instance Windowless aero::IView", "M3", ("MULTI_GPU §5.1", "PROJECT #13")),
    FeatureSpec("F14", "AeroGUI::Host Split (IDisplaySurface + IRenderContext) & --backend CLI", "M3", ("ORIGINAL_REQUEST R1", "MULTI_GPU §6", "PROJECT #14")),
    FeatureSpec("F15", "AeroGUI::RhiD3D11 & DXGI Flip SwapChain", "M4", ("ORIGINAL_REQUEST R1", "MULTI_GPU §2.1/7", "PROJECT #15")),
    FeatureSpec("F16", "AeroGUI::RhiD3D12 & Debug Layer Compliance", "M4", ("ORIGINAL_REQUEST R1/AC", "MULTI_GPU §2.3/7", "PROJECT #16")),
    FeatureSpec("F17", "AeroGUI::RhiVulkan (Dynamic Loader + Dual RenderPass)", "M5", ("ORIGINAL_REQUEST R1", "MULTI_GPU §7", "PROJECT #17")),
    FeatureSpec("F18", "AeroGUI::RhiMetal & AeroGUI::RhiWebGPU", "M5", ("ORIGINAL_REQUEST R1", "MULTI_GPU §7", "PROJECT #18")),
    FeatureSpec("F19", "Upgraded VisualInputRouter & InjectWorldRayUv", "M6", ("ORIGINAL_REQUEST R1/AC", "MULTI_GPU §5.4", "PROJECT #19")),
    FeatureSpec("F20", "Pure C99 include/aero/c_api.h (AeroGUI::C_API) + UiDataBus", "M6", ("ORIGINAL_REQUEST R2/AC", "MULTI_GPU §5.3", "PROJECT #20")),
    FeatureSpec("F21", "AeroGUI::GamePackBridge (Realscript-Gamepack)", "M6", ("ORIGINAL_REQUEST R1/R3/AC", "MULTI_GPU §5.2", "PROJECT #21")),
    FeatureSpec("F22", "Samples/GameEngineIntegration 3D Sandbox + Workspace/ABI Hygiene", "M6", ("ORIGINAL_REQUEST R1/R3/AC", "MULTI_GPU §7", "PROJECT #22")),
)

FEATURE_MAP: Dict[str, FeatureSpec] = {f.id: f for f in FEATURES}

BOUNDARY_CATEGORIES: Tuple[BoundarySpec, ...] = (
    BoundarySpec("B1", "RTTI & Zero Compiler Constraint", "C++17 /GR- / -fno-rtti, zero typeid/dynamic_cast, zero runtime shader compiler DLLs"),
    BoundarySpec("B2", "BackdropBlur without scene color", "RenderOffscreen(ctx, nullptr) frosted-glass fallback and zero glReadPixels"),
    BoundarySpec("B3", "Mid-pass RenderTarget switches", "Zero RT/FBO switches inside RenderMainPass"),
    BoundarySpec("B4", "NativeTextureHandle & NativeCommandContext", "64-bit pointer/descriptor safety, zero/null/mismatched backend rejection"),
    BoundarySpec("B5", "Texture Formats & Color Encoding", "_SRGB bitmap vs UNORM SDF/alpha, paperWhiteNits, BC1-7/ASTC bounds"),
    BoundarySpec("B6", "CustomShader Slot & UserParams", ">128B UserParams, >2 textures, corrupted .ashader, invalid handle"),
    BoundarySpec("B7", "N-Frame Compact Upload Ring", "Zero/oversized MapVertices, frameInFlight >= 3 wrapping, multi-IView stress"),
    BoundarySpec("B8", "Backend & Host Availability", "Dynamic vulkan-1.dll, unavailable Metal/WebGL2/WebGPU, unknown --backend, 0x0 resize"),
    BoundarySpec("B9", "VisualInputRouter & InjectWorldRayUv", "Transparent pass-through, WASD focus, OOB/NaN UV, 10+ pointerId, <=64B struct"),
    BoundarySpec("B10", "Dual-Domain Security & Rollback", "CrossHeapWriteViolation, CrossHeapReferenceViolation, 100% rollback frameHash invariance"),
    BoundarySpec("B11", "AbiContractManifest & RSGS/RSBS Corruption", "Incompatible ABI preflight, bit-flipped rollback snapshot rejection"),
    BoundarySpec("B12", "ModHost Faults & Heap Limits", "ModState::Tripped circuit breaker and forbidden SimHeap isolation"),
    BoundarySpec("B13", "AeroGUI::C_API (c_api.h)", "Pure C99 compilation, NULL handles, invalid UiDataBus slots, bad UTF-8"),
)

TIER3_MIN_TESTS = 24
TIER4_MIN_TESTS = 12


def validate_catalog(
    tests: Sequence[TestCase],
    check_tiers: Sequence[int] = (1, 2),
) -> Tuple[bool, List[str]]:
    errors: List[str] = []
    seen_ids = set()
    by_tier_feature: Dict[Tuple[int, str], int] = {}
    by_tier: Dict[int, int] = {}
    seen_boundaries = set()
    t3_features = set()

    for tc in tests:
        if tc.id in seen_ids:
            errors.append(f"Duplicate test id: {tc.id}")
        seen_ids.add(tc.id)
        if tc.feature not in FEATURE_MAP:
            errors.append(f"Test {tc.id} references unknown feature '{tc.feature}'")
        for extra_f in tc.features:
            if extra_f not in FEATURE_MAP:
                errors.append(f"Test {tc.id} references unknown feature '{extra_f}' in features")
        by_tier[tc.tier] = by_tier.get(tc.tier, 0) + 1
        by_tier_feature[(tc.tier, tc.feature)] = by_tier_feature.get((tc.tier, tc.feature), 0) + 1
        if tc.tier == 3:
            t3_features.add(tc.feature)
            t3_features.update(tc.features)
        if tc.boundary:
            seen_boundaries.add(tc.boundary)

    for tier in check_tiers:
        if tier in (1, 2):
            for feat in FEATURES:
                req = feat.tier1_min if tier == 1 else feat.tier2_min
                actual = by_tier_feature.get((tier, feat.id), 0)
                if actual < req:
                    errors.append(f"Tier {tier} feature {feat.id} has {actual} tests (< {req})")
        elif tier == 3:
            if by_tier.get(3, 0) < TIER3_MIN_TESTS:
                errors.append(f"Tier 3 has {by_tier.get(3, 0)} tests (< {TIER3_MIN_TESTS})")
            for feat in FEATURES:
                if feat.id not in t3_features:
                    errors.append(f"Tier 3 missing feature coverage for {feat.id}")
        elif tier == 4:
            if by_tier.get(4, 0) < TIER4_MIN_TESTS:
                errors.append(f"Tier 4 has {by_tier.get(4, 0)} tests (< {TIER4_MIN_TESTS})")

    if 2 in check_tiers:
        for b in BOUNDARY_CATEGORIES:
            if b.id not in seen_boundaries:
                errors.append(f"Tier 2 missing boundary category {b.id} ({b.name})")

    return (len(errors) == 0, errors)
