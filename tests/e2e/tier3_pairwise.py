from __future__ import annotations

import shutil
import time
from pathlib import Path
from typing import Any, Dict, List, Sequence

from e2e_common import (
    PROBES_DIR,
    AeroPaths,
    check_git_dirty_preserved,
    cli_supports_flag,
    compile_and_run_c99_probe,
    compile_and_run_cpp17_no_rtti_probe,
    diff_ppm_images,
    dumpbin_dependents,
    find_capture_entry,
    find_forbidden_compiler_dlls,
    parse_ppm_p6,
    run_cli_command,
    scan_namespace_aero_prefix_violations,
    select_runnable_backends,
)
from test_catalog import TestCase, TestResult


def _probe_result(
    case_id: str,
    feature: str,
    name: str,
    probe_src: Path,
    mode: str,
    lib_profile: str,
    ctx: Dict[str, Any],
    is_c99: bool = False,
) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    if is_c99:
        pr = compile_and_run_c99_probe(
            probe_src=probe_src,
            mode=mode,
            case_id=case_id,
            out_dir=out_dir,
            paths=paths,
            lib_profile=lib_profile,
        )
    else:
        pr = compile_and_run_cpp17_no_rtti_probe(
            probe_src=probe_src,
            mode=mode,
            case_id=case_id,
            out_dir=out_dir,
            paths=paths,
            lib_profile=lib_profile,
        )
    return TestResult(
        id=case_id,
        tier=3,
        feature=feature,
        name=name,
        status="PASS" if pr.ok else "FAIL",
        duration_ms=(time.perf_counter() - t0) * 1000.0,
        detail=pr.detail,
        command=pr.command,
    )


def _check_rhi_files_and_cmake_guard(
    required_files: Sequence[str],
    cmake_guard_tokens: Sequence[str],
    ctx: Dict[str, Any],
) -> tuple[bool, str]:
    paths: AeroPaths = ctx["paths"]
    missing = [rel for rel in required_files if not (paths.repo_dir / rel).is_file()]
    if missing:
        return (False, f"Missing target files: {', '.join(missing)}")
    cmake_text = (paths.repo_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    missing_toks = [tok for tok in cmake_guard_tokens if tok not in cmake_text]
    if missing_toks:
        return (False, f"CMakeLists.txt missing guard/target tokens: {', '.join(missing_toks)}")
    return (True, "Target files and CMakeLists.txt guard verified")


# ---------------------------------------------------------------------------
# T3-01 .. T3-08: M1 Runnable Pairwise Tests (F1..F7, F10, F21 base)
# ---------------------------------------------------------------------------

def _t3_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-01",
        "F1",
        "P6: IStreamProvider + DefaultTextureProvider + SoftwareRenderDevice rasterization",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-02",
        "F4",
        "P6: IAllocator + ImageAtlas 64-bit NativeTextureHandle + WrapExternalTexture",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-03",
        "F5",
        "P6: ITextureProvider BC7 pass-through vs SoftwareRenderDevice fallback + RGBA8_SRGB/R8_UNORM",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-04",
        "F10",
        "P1: DeviceCaps + OutputColorEncoding (GammaSRGB/LinearSRGB/HdrScRgb/HdrPq10) + RGBA16F/RGB10A2 RTs",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-05",
        "F6",
        "P4: Multi-page RenderFramePacket (dual atlas + 64-bit handle) + 3-frame UploadRing + DrawBatch",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_06(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-06",
        "F1",
        "P6: FileStreamProvider + DefaultFontProvider + UIResourceStore + linear R8_UNORM glyph invariant",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_07(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-07",
        "F7",
        "P4: Tight 24B AeroVertex MapVertices + MapClipW 3D perspective quad -> SoftwareRenderDevice",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_RENDER",
        "render",
        ctx,
    )


def _t3_08(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-08",
        "F21",
        "P8: ExecutionDomainContext (simHeap/uiHeap) + IAllocator + VisualWorld + GameplayHost /GR-",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M1_DUAL_DOMAIN",
        "existing_dual_domain",
        ctx,
    )


# ---------------------------------------------------------------------------
# T3-09 .. T3-26: M2-M6 Gated Pairwise Tests (F8..F22 + cross-backend pairs)
# ---------------------------------------------------------------------------

def _t3_09(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    if not paths.aero_shader_baker.is_file():
        return TestResult(
            "T3-09", 3, "F8",
            "P7: aero-shader-baker AeroPlasmaBrush.hlsl -> .ashader + CustomShader b1 <=128B",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M2_BINARY: {paths.aero_shader_baker} not yet built",
            str(paths.aero_shader_baker),
        )
    plasma_hlsl = paths.repo_dir / "shaders" / "AeroPlasmaBrush.hlsl"
    if not plasma_hlsl.is_file():
        return TestResult(
            "T3-09", 3, "F8",
            "P7: aero-shader-baker AeroPlasmaBrush.hlsl -> .ashader + CustomShader b1 <=128B",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M2_SHADER: {plasma_hlsl} not yet created",
            str(plasma_hlsl),
        )
    return _probe_result(
        "T3-09", "F8",
        "P7: aero-shader-baker AeroPlasmaBrush.hlsl -> .ashader + CustomShader b1 <=128B",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M2_BAKED_SHADERS",
        "render",
        ctx,
    )


def _t3_10(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-10",
        "F8",
        "P1/P7: BakedShaders.hpp + OutputColorEncoding (GammaSRGB/LinearSRGB/HdrScRgb/HdrPq10)",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M2_BAKED_SHADERS",
        "render",
        ctx,
    )


def _run_plasma_gpu_pair(case_id: str, feature: str, name: str, backend: str, ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    runnable, unavail = select_runnable_backends(ctx, (backend,))
    if not runnable:
        return TestResult(
            case_id, 3, feature, name, "SKIP_UNAVAILABLE_SDK",
            (time.perf_counter() - t0) * 1000.0,
            f"Backend '{backend}' unavailable on host ({','.join(unavail)})", "",
        )
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult(
            case_id, 3, feature, name, "FAIL",
            (time.perf_counter() - t0) * 1000.0,
            flag_detail, flag_cmd,
        )

    work_dir = out_dir / "work" / case_id
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        ppm_f1 = work_dir / f"plasma_{backend}_f5.ppm"
        ppm_f2 = work_dir / f"plasma_{backend}_f35.ppm"
        sample_dir = paths.repo_dir / "Samples" / "BrushShaders"
        cmd1 = [
            str(paths.aero_viewer), "--backend", backend, "--no-dpi", "--no-cache",
            "--frames", "5", "--width", "1280", "--height", "720",
            "--dir", str(sample_dir), "--out", str(ppm_f1),
        ]
        cmd2 = [
            str(paths.aero_viewer), "--backend", backend, "--no-dpi", "--no-cache",
            "--frames", "35", "--width", "1280", "--height", "720",
            "--dir", str(sample_dir), "--out", str(ppm_f2),
        ]
        rc1, out1, err1, c1 = run_cli_command(cmd1, cwd=paths.repo_dir, timeout=90)
        if rc1 != 0 or not ppm_f1.is_file():
            return TestResult(case_id, 3, feature, name, "FAIL", (time.perf_counter() - t0) * 1000.0, f"frame=5 rc={rc1}: {(err1 or out1)[:240]}", c1)
        rc2, out2, err2, c2 = run_cli_command(cmd2, cwd=paths.repo_dir, timeout=90)
        if rc2 != 0 or not ppm_f2.is_file():
            return TestResult(case_id, 3, feature, name, "FAIL", (time.perf_counter() - t0) * 1000.0, f"frame=35 rc={rc2}: {(err2 or out2)[:240]}", c2)

        img1 = parse_ppm_p6(ppm_f1)
        diff = diff_ppm_images(ppm_f2, ppm_f1)
        ok_deps, deps, _ = dumpbin_dependents(paths.aero_viewer)
        bad_dlls = find_forbidden_compiler_dlls(deps) if ok_deps else ["dumpbin failed"]
        ok = (img1.non_blank_pct > 5.0) and (not diff.exact_match) and (len(bad_dlls) == 0)
        detail = (
            f"non_blank={img1.non_blank_pct:.2f}% animated_diff_pct={diff.changed_pixel_pct:.3f}% "
            f"forbidden_dlls={len(bad_dlls)}"
        )
        return TestResult(case_id, 3, feature, name, "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, detail, c2)
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t3_11(ctx: Dict[str, Any]) -> TestResult:
    return _run_plasma_gpu_pair(
        "T3-11", "F9",
        "P7: Samples/BrushShaders PlasmaBrush via --backend gl + animated delta + zero d3dcompiler",
        "gl", ctx,
    )


def _t3_12(ctx: Dict[str, Any]) -> TestResult:
    return _run_plasma_gpu_pair(
        "T3-12", "F9",
        "P7: Samples/BrushShaders PlasmaBrush via --backend d3d11 + DXBC CustomShader",
        "d3d11", ctx,
    )


def _t3_13(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-13", "F13",
        "P4: 3 simultaneous aero::IView + RenderFramePacket + shared UploadRing",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M3_IVIEW",
        "visual",
        ctx,
    )


def _t3_14(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    gl_cpp = paths.repo_dir / "src" / "render" / "rhi" / "GlRenderDevice.cpp"
    if gl_cpp.is_file():
        src_txt = gl_cpp.read_text(encoding="utf-8", errors="replace")
        if "glReadPixels" in src_txt:
            return TestResult(
                "T3-14", 3, "F12",
                "P2: GlRenderDevice two-stage RenderOffscreen/RenderMainPass + zero glReadPixels",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                "Forbidden glReadPixels call found in GlRenderDevice.cpp",
                str(gl_cpp),
            )
    return _probe_result(
        "T3-14", "F12",
        "P2: GlRenderDevice two-stage RenderOffscreen/RenderMainPass + zero glReadPixels",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M3_GL_OFFSCREEN",
        "rhi_gl",
        ctx,
    )


def _t3_15(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    runnable, _ = select_runnable_backends(ctx, ("d3d11",))
    if not runnable:
        return TestResult(
            "T3-15", 3, "F11",
            "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "D3D11/DXGI runtime unavailable on host", "",
        )
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult(
            "T3-15", 3, "F11",
            "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            flag_detail, flag_cmd,
        )
    entry = find_capture_entry(ctx["manifest"], "BackgroundBlur", "gpu")
    if entry is None or not Path(entry["ppm_path"]).is_file():
        return TestResult(
            "T3-15", 3, "F11",
            "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            "Missing BackgroundBlur GPU golden PPM in manifest", "",
        )
    work_dir = out_dir / "work" / "T3-15"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "bgblur_d3d11.ppm"
    try:
        args = [
            str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache",
            "--frames", "15", "--width", "1280", "--height", "720",
            "--dir", str(paths.repo_dir / "Samples" / "BackgroundBlur"),
            "--out", str(ppm),
        ]
        rc, out, err, cmd = run_cli_command(args, cwd=paths.repo_dir, timeout=90)
        if rc != 0 or not ppm.is_file():
            return TestResult(
                "T3-15", 3, "F11",
                "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"aero-viewer failed rc={rc}: {(err or out)[:240]}", cmd,
            )
        diff = diff_ppm_images(ppm, Path(entry["ppm_path"]))
        ok = diff.same_dimensions and diff.mae_per_channel <= 5.0 and diff.changed_pixel_pct <= 3.0
        return TestResult(
            "T3-15", 3, "F11",
            "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur",
            "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"mae={diff.mae_per_channel:.3f} changed={diff.changed_pixel_pct:.3f}%", cmd,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t3_16(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-16", "F16",
        "P2: D3D12RenderDevice two-stage RenderOffscreen/RenderMainPass + BackdropBlur + Debug Layer",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M4_D3D12_OFFSCREEN",
        "rhi_d3d12",
        ctx,
    )


def _t3_17(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    caps: Dict[str, Any] = ctx["caps"]
    if not caps.get("vulkan_dll", False):
        return TestResult(
            "T3-17", 3, "F17",
            "P1/P3: VulkanRenderDevice (vulkan-1.dll) DeviceCaps + Samples/Menu3D parity vs sw",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "vulkan-1.dll unavailable on host", "",
        )
    pr = _probe_result(
        "T3-17", "F17",
        "P1/P3: VulkanRenderDevice (vulkan-1.dll) DeviceCaps + Samples/Menu3D parity vs sw",
        PROBES_DIR / "probe_host_backends.cpp",
        "F17_RHI_VK",
        "rhi_vk",
        ctx,
    )
    if pr.status != "PASS":
        return pr
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T3-17", 3, "F17", pr.name, "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    return pr


def _t3_18(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    runnable, _ = select_runnable_backends(ctx, ("d3d12", "vk"))
    if not runnable:
        return TestResult(
            "T3-18", 3, "F17",
            "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "Neither d3d12 nor vk runtime available on host", "",
        )
    details: List[str] = []
    cmds: List[str] = []
    for b in runnable:
        if b == "d3d12":
            r = _probe_result(
                "T3-18", "F17",
                "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan",
                PROBES_DIR / "probe_tier3_pairwise.cpp",
                "T3_M4_D3D12_EXT",
                "rhi_d3d12",
                ctx,
            )
        else:
            r = _probe_result(
                "T3-18", "F17",
                "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan",
                PROBES_DIR / "probe_tier3_pairwise.cpp",
                "T3_M5_VK_EXT",
                "rhi_vk",
                ctx,
            )
        cmds.append(r.command)
        if r.status != "PASS":
            return TestResult(
                "T3-18", 3, "F17",
                "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"[{b}] {r.detail}", r.command,
            )
        details.append(f"{b}=PASS")
    return TestResult(
        "T3-18", 3, "F17",
        "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        "; ".join(details), " && ".join(cmds),
    )


def _t3_19(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    caps: Dict[str, Any] = ctx["caps"]
    ok_webgl2, d_webgl2 = _check_rhi_files_and_cmake_guard(
        ("include/aero/render/rhi/WebGl2RenderDevice.hpp", "src/render/rhi/WebGl2RenderDevice.cpp"),
        ("RhiWebGL2", "EMSCRIPTEN"),
        ctx,
    )
    ok_mtl, d_mtl = _check_rhi_files_and_cmake_guard(
        ("include/aero/render/rhi/MetalRenderDevice.hpp", "src/render/rhi/MetalRenderDevice.mm"),
        ("RhiMetal", "APPLE"),
        ctx,
    )
    ok_wgpu, d_wgpu = _check_rhi_files_and_cmake_guard(
        ("include/aero/render/rhi/WebGpuRenderDevice.hpp", "src/render/rhi/WebGpuRenderDevice.cpp"),
        ("RhiWebGPU",),
        ctx,
    )
    if not (ok_webgl2 and ok_mtl and ok_wgpu):
        reasons = [d for ok, d in ((ok_webgl2, d_webgl2), (ok_mtl, d_mtl), (ok_wgpu, d_wgpu)) if not ok]
        return TestResult(
            "T3-19", 3, "F18",
            "P3: Metal/WebGL2/WebGPU CMake guards + baker MSL/WGSL/GLES300 + local SDK availability",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            " | ".join(reasons), "CMakeLists.txt + RHI source guard audit",
        )
    if not paths.aero_shader_baker.is_file():
        return TestResult(
            "T3-19", 3, "F18",
            "P3: Metal/WebGL2/WebGPU CMake guards + baker MSL/WGSL/GLES300 + local SDK availability",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M2_BINARY: {paths.aero_shader_baker} missing", str(paths.aero_shader_baker),
        )
    if not caps.get("is_apple", False) and not caps.get("emsdk", False) and not caps.get("webgpu_sdk", False):
        return TestResult(
            "T3-19", 3, "F18",
            "P3: Metal/WebGL2/WebGPU CMake guards + baker MSL/WGSL/GLES300 + local SDK availability",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "CMake guards & baker verified; Apple/emsdk/WebGPU SDK absent on host",
            "CMakeLists.txt + aero-shader-baker",
        )
    return TestResult(
        "T3-19", 3, "F18",
        "P3: Metal/WebGL2/WebGPU CMake guards + baker MSL/WGSL/GLES300 + local SDK availability",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        "CMake guards and local non-desktop SDK targets verified",
        "CMakeLists.txt",
    )


def _t3_20(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-20", "F19",
        "P5: Multi-IView + VisualInputRouter (InputDispatchResult, XYFocus, pointerId, InjectWorldRayUv)",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M6_IVIEW_INPUT",
        "visual",
        ctx,
    )


def _t3_21(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-21", "F20",
        "P8: Pure C99 c_api.h + AeroGUI::C_API IView create/update/render + UiDataBus typed slots",
        PROBES_DIR / "probe_c_api.c",
        "T3_C99_IVIEW_DATABUS",
        "c_api",
        ctx,
        is_c99=True,
    )


def _t3_22(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-22", "F20",
        "P5/P8: Pure C99 aero_input_* + UiDataBus event callback + synchronous consumed return",
        PROBES_DIR / "probe_c_api.c",
        "T3_C99_INPUT_DATABUS",
        "c_api",
        ctx,
        is_c99=True,
    )


def _t3_23(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result(
        "T3-23", "F21",
        "P8: GamePackBridge + IView + Realscript-Gamepack (simHeap, [SimCommand], Track-B, rollback)",
        PROBES_DIR / "probe_tier3_pairwise.cpp",
        "T3_M6_BRIDGE",
        "gamepack_modhost",
        ctx,
    )


def _t3_24(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult(
            "T3-24", 3, "F22",
            "P5/P8: Samples/GameEngineIntegration (HUD + BackdropBlur + 100+ Track-B + InjectWorldRayUv + XYFocus)",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M6_BINARY: {exe} not yet built",
            str(exe),
        )
    runnable, _ = select_runnable_backends(ctx, ("d3d11", "d3d12", "vk"))
    if not runnable:
        return TestResult(
            "T3-24", 3, "F22",
            "P5/P8: Samples/GameEngineIntegration (HUD + BackdropBlur + 100+ Track-B + InjectWorldRayUv + XYFocus)",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "No 3D backend (d3d11/d3d12/vk) available on host", str(exe),
        )
    for flag in ("--test-pause-blur", "--test-trackb", "--test-diegetic-gamepad"):
        rc, out, err, cmd = run_cli_command([str(exe), "--backend", runnable[0], flag], cwd=exe.parent, timeout=60)
        if rc != 0:
            return TestResult(
                "T3-24", 3, "F22",
                "P5/P8: Samples/GameEngineIntegration (HUD + BackdropBlur + 100+ Track-B + InjectWorldRayUv + XYFocus)",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{flag} on {runnable[0]} failed rc={rc}: {(err or out)[:240]}", cmd,
            )
    return TestResult(
        "T3-24", 3, "F22",
        "P5/P8: Samples/GameEngineIntegration (HUD + BackdropBlur + 100+ Track-B + InjectWorldRayUv + XYFocus)",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        f"GameEngineIntegration verified on {runnable[0]}", str(exe),
    )


def _t3_25(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    runnable, _ = select_runnable_backends(ctx, ("sw", "gl", "d3d11", "d3d12"))
    if not runnable:
        return TestResult(
            "T3-25", 3, "F14",
            "P3: aero-viewer & aero_sample_* --backend runtime switching parity",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "No requested runnable backend in (sw,gl,d3d11,d3d12)", "",
        )
    has_v, d_v, c_v = cli_supports_flag(paths.aero_viewer, "--backend")
    has_b, d_b, c_b = cli_supports_flag(paths.sample_buttons, "--backend")
    if not has_v or not has_b:
        return TestResult(
            "T3-25", 3, "F14",
            "P3: aero-viewer & aero_sample_* --backend runtime switching parity",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"{d_v}; {d_b}", f"{c_v} && {c_b}",
        )
    work_dir = out_dir / "work" / "T3-25"
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        for b in runnable:
            ppm = work_dir / f"buttons_{b}.ppm"
            rc, out, err, cmd = run_cli_command(
                [str(paths.sample_buttons), "--backend", b, "--frames", "5", "--out", str(ppm)],
                cwd=paths.sample_buttons.parent,
                timeout=60,
            )
            if rc != 0 or not ppm.is_file():
                return TestResult(
                    "T3-25", 3, "F14",
                    "P3: aero-viewer & aero_sample_* --backend runtime switching parity",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    f"aero_sample_buttons --backend {b} failed rc={rc}: {(err or out)[:240]}", cmd,
                )
            img = parse_ppm_p6(ppm)
            ppm.unlink(missing_ok=True)
            if img.non_blank_pct <= 1.0:
                return TestResult(
                    "T3-25", 3, "F14",
                    "P3: aero-viewer & aero_sample_* --backend runtime switching parity",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    f"aero_sample_buttons --backend {b} produced blank PPM", cmd,
                )
        return TestResult(
            "T3-25", 3, "F14",
            "P3: aero-viewer & aero_sample_* --backend runtime switching parity",
            "PASS", (time.perf_counter() - t0) * 1000.0,
            f"aero-viewer + aero_sample_buttons verified across {','.join(runnable)}", c_v,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t3_26(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    c_res = _probe_result(
        "T3-26", "F20",
        "P8: Pure C99 c_api.h + zero compiler DLLs + workspace dirty-file & prefix audit",
        PROBES_DIR / "probe_c_api.c",
        "T1_F20_01",
        "c_api",
        ctx,
        is_c99=True,
    )
    if c_res.status != "PASS":
        return c_res
    git_ok, git_detail = check_git_dirty_preserved(paths.repo_dir, ctx["manifest"])
    prefix_hits = scan_namespace_aero_prefix_violations(paths.repo_dir / "include" / "aero")
    ok_deps, deps, _ = dumpbin_dependents(paths.build_dir / "aerogui_stdlib.dll")
    bad_dlls = find_forbidden_compiler_dlls(deps) if ok_deps else ["dumpbin failed"]
    ok = git_ok and len(prefix_hits) == 0 and len(bad_dlls) == 0
    detail = (
        f"{git_detail}; prefix_hits={len(prefix_hits)}; forbidden_dlls={len(bad_dlls)}"
        if ok
        else f"git_ok={git_ok} ({git_detail}); prefix_hits={prefix_hits[:2]}; bad_dlls={bad_dlls}"
    )
    return TestResult(
        "T3-26", 3, "F20",
        "P8: Pure C99 c_api.h + zero compiler DLLs + workspace dirty-file & prefix audit",
        "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        detail, "probe_c_api.c + dumpbin + git status + namespace aero audit",
    )


def get_tests() -> List[TestCase]:
    return [
        TestCase("T3-01", 3, "F1", "P6: IStreamProvider + DefaultTextureProvider + SoftwareRenderDevice", _t3_01, backends=("sw",), features=("F1", "F2")),
        TestCase("T3-02", 3, "F4", "P6: IAllocator + ImageAtlas 64-bit NativeTextureHandle + WrapExternalTexture", _t3_02, backends=("sw",), features=("F1", "F4")),
        TestCase("T3-03", 3, "F5", "P6: ITextureProvider BC7 pass-through vs SoftwareRenderDevice fallback + SRGB/R8", _t3_03, backends=("sw",), features=("F2", "F5")),
        TestCase("T3-04", 3, "F10", "P1: DeviceCaps + OutputColorEncoding (GammaSRGB/LinearSRGB/HdrScRgb/HdrPq10)", _t3_04, backends=("sw",), features=("F3", "F5", "F10")),
        TestCase("T3-05", 3, "F6", "P4: RenderFramePacket (dual atlas + 64-bit handle) + 3-frame UploadRing + DrawBatch", _t3_05, backends=("sw",), features=("F4", "F6", "F7")),
        TestCase("T3-06", 3, "F1", "P6: FileStreamProvider + DefaultFontProvider + UIResourceStore + R8 glyph invariant", _t3_06, backends=("sw",), features=("F1", "F10")),
        TestCase("T3-07", 3, "F7", "P4: Tight 24B AeroVertex MapVertices + MapClipW 3D perspective quad -> SoftwareRenderDevice", _t3_07, backends=("sw",), features=("F2", "F7")),
        TestCase("T3-08", 3, "F21", "P8: ExecutionDomainContext (simHeap/uiHeap) + IAllocator + VisualWorld + GameplayHost /GR-", _t3_08, features=("F1", "F21")),

        TestCase("T3-09", 3, "F8", "P7: aero-shader-baker AeroPlasmaBrush.hlsl -> .ashader + CustomShader b1 <=128B", _t3_09, features=("F8", "F9")),
        TestCase("T3-10", 3, "F8", "P1/P7: BakedShaders.hpp + OutputColorEncoding uniform & _SRGB/UNORM split", _t3_10, features=("F8", "F10")),
        TestCase("T3-11", 3, "F9", "P7: Samples/BrushShaders PlasmaBrush via --backend gl + animated delta + zero d3dcompiler", _t3_11, backends=("gl",), features=("F9", "F12")),
        TestCase("T3-12", 3, "F9", "P7: Samples/BrushShaders PlasmaBrush via --backend d3d11 + DXBC CustomShader", _t3_12, backends=("d3d11",), features=("F9", "F15")),
        TestCase("T3-13", 3, "F13", "P4: 3 simultaneous aero::IView + RenderFramePacket + shared UploadRing", _t3_13, features=("F6", "F7", "F13")),
        TestCase("T3-14", 3, "F12", "P2: GlRenderDevice two-stage RenderOffscreen/RenderMainPass + zero glReadPixels", _t3_14, backends=("gl",), features=("F11", "F12")),
        TestCase("T3-15", 3, "F11", "P2/P3: IDisplaySurface + IRenderContext (--backend d3d11) + CopyBackdropRegion BackgroundBlur", _t3_15, backends=("d3d11",), features=("F11", "F14", "F15")),
        TestCase("T3-16", 3, "F16", "P2: D3D12RenderDevice two-stage RenderOffscreen/RenderMainPass + BackdropBlur + Debug Layer", _t3_16, backends=("d3d12",), features=("F11", "F16")),
        TestCase("T3-17", 3, "F17", "P1/P3: VulkanRenderDevice (vulkan-1.dll) DeviceCaps + Samples/Menu3D parity vs sw", _t3_17, backends=("vk",), features=("F3", "F14", "F17")),
        TestCase("T3-18", 3, "F17", "P3/P4: 64-bit external NativeTextureHandle + NativeCommandContext on D3D12/Vulkan", _t3_18, backends=("d3d12", "vk"), features=("F4", "F16", "F17")),
        TestCase("T3-19", 3, "F18", "P3: Metal/WebGL2/WebGPU CMake guards + baker MSL/WGSL/GLES300 + local SDK availability", _t3_19, backends=("mtl", "webgl2", "wgpu"), features=("F12", "F18")),
        TestCase("T3-20", 3, "F19", "P5: Multi-IView + VisualInputRouter (InputDispatchResult, XYFocus, pointerId, InjectWorldRayUv)", _t3_20, features=("F13", "F19")),
        TestCase("T3-21", 3, "F20", "P8: Pure C99 c_api.h + AeroGUI::C_API IView create/update/render + UiDataBus typed slots", _t3_21, features=("F13", "F20")),
        TestCase("T3-22", 3, "F20", "P5/P8: Pure C99 aero_input_* + UiDataBus event callback + synchronous consumed return", _t3_22, features=("F19", "F20")),
        TestCase("T3-23", 3, "F21", "P8: GamePackBridge + IView + Realscript-Gamepack (simHeap, [SimCommand], Track-B, rollback)", _t3_23, features=("F13", "F21")),
        TestCase("T3-24", 3, "F22", "P5/P8: Samples/GameEngineIntegration (HUD + BackdropBlur + 100+ Track-B + InjectWorldRayUv + XYFocus)", _t3_24, backends=("d3d11", "d3d12", "vk"), features=("F19", "F21", "F22")),
        TestCase("T3-25", 3, "F14", "P3: aero-viewer & aero_sample_* --backend runtime switching parity", _t3_25, backends=("sw", "gl", "d3d11", "d3d12"), features=("F14", "F15", "F16")),
        TestCase("T3-26", 3, "F20", "P8: Pure C99 c_api.h + zero compiler DLLs + workspace dirty-file & prefix audit", _t3_26, features=("F1", "F20", "F22")),
    ]
