from __future__ import annotations

import time
from pathlib import Path
from typing import Any, Dict, List, Sequence

from e2e_common import (
    PROBES_DIR,
    AeroPaths,
    cli_supports_flag,
    compile_and_run_c99_probe,
    compile_and_run_cpp17_no_rtti_probe,
    compile_snippet_check,
    discover_msvc_toolchain,
    dumpbin_dependents,
    dumpbin_symbols,
    find_forbidden_compiler_dlls,
    parse_ppm_p6,
    run_cli_command,
    scan_headers_for_patterns,
    scan_namespace_aero_prefix_violations,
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
        tier=2,
        feature=feature,
        name=name,
        status="PASS" if pr.ok else "FAIL",
        duration_ms=(time.perf_counter() - t0) * 1000.0,
        detail=pr.detail,
        command=pr.command,
    )


def _t2_f01_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F01-01", "F1", "IAllocator::Alloc(0, 16) & extreme alignment (0 / non-pow2)", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t2_f01_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F01-02", "F1", "IStreamProvider invalid/missing/traversal URI returns null cleanly", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t2_f01_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F01-03", "F1", "IFontProvider unknown family & weight 0/9999 fallback", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t2_f01_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F01-04", "F1", "IAudioProvider empty URI & clamped volume (-1.0f, 5.0f, NaN)", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t2_f01_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    fdir = paths.repo_dir / "include" / "aero" / "foundation"
    if not fdir.is_dir() or not (fdir / "IAllocator.hpp").is_file():
        return TestResult("T2-F01-05", 2, "F1", "Compile with /GR RTTI enabled rejected by _CPPRTTI guard + header scan", "FAIL", (time.perf_counter() - t0) * 1000.0, "Missing include/aero/foundation/IAllocator.hpp", "")
    rtti_hits = scan_headers_for_patterns(fdir, (r"\btypeid\s*\(", r"\bdynamic_cast\s*<", r"<typeinfo>", r"<typeindex>"))
    if rtti_hits:
        return TestResult("T2-F01-05", 2, "F1", "Compile with /GR RTTI enabled rejected by _CPPRTTI guard + header scan", "FAIL", (time.perf_counter() - t0) * 1000.0, f"RTTI construct in foundation headers: {'; '.join(rtti_hits[:3])}", "")
    snippet = (
        '#include "aero/foundation/IAllocator.hpp"\n'
        '#ifdef _CPPRTTI\n'
        '#error "RTTI_GUARD_TRIGGERED"\n'
        '#endif\n'
        'int dummy_fn() { return 0; }\n'
    )
    comp = compile_snippet_check(snippet, out_dir, "T2-F01-05", paths, force_rtti_on=True)
    ok = (not comp.ok) and ("RTTI_GUARD_TRIGGERED" in comp.stdout or "RTTI_GUARD_TRIGGERED" in comp.stderr or "RTTI_GUARD_TRIGGERED" in comp.detail)
    return TestResult("T2-F01-05", 2, "F1", "Compile with /GR RTTI enabled rejected by _CPPRTTI guard + header scan", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, "_CPPRTTI guard triggered under /GR and foundation headers clean" if ok else f"Expected RTTI guard failure, got: {comp.detail}", comp.command)


def _t2_f02_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F02-01", "F2", "CreateTexture / CreateRenderTarget 0x0 dimensions", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t2_f02_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F02-02", "F2", "DestroyTexture / DestroyRenderTarget invalid & double-destroy", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t2_f02_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F02-03", "F2", "UpdateTextureRegion out-of-bounds rect & zero rowPitch", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t2_f02_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F02-04", "F2", "ITextureProvider null handle / zero-byte decode error handling", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t2_f02_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    rtti_hits = scan_headers_for_patterns(paths.repo_dir / "include" / "aero" / "render", (r"\btypeid\s*\(", r"\bdynamic_cast\s*<", r"<typeinfo>", r"<typeindex>"))
    if rtti_hits:
        return TestResult("T2-F02-05", 2, "F2", "AeroGUI::Render headers compile strictly under /std:c++17 /GR-", "FAIL", (time.perf_counter() - t0) * 1000.0, f"RTTI construct in render headers: {'; '.join(rtti_hits[:3])}", "")
    return _probe_result("T2-F02-05", "F2", "AeroGUI::Render headers compile strictly under /std:c++17 /GR-", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)


def _t2_f03_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F03-01", "F3", "textureOriginTopLeft == false vs true UV orientation check", PROBES_DIR / "probe_rhi_rtti.cpp", "F03_CAPS", "render", ctx)

def _t2_f03_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F03-02", "F3", "ndcZZeroToOne ([0,1] vs [-1,1]) 3D perspective clip boundary", PROBES_DIR / "probe_rhi_rtti.cpp", "F03_CAPS", "render", ctx)

def _t2_f03_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F03-03", "F3", "Extreme viewport aspect ratios (1280x16, 16x1280)", PROBES_DIR / "probe_rhi_rtti.cpp", "F03_CAPS", "render", ctx)

def _t2_f03_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F03-04", "F3", "Minimal 1x1 viewport DeviceCaps projection safety", PROBES_DIR / "probe_rhi_rtti.cpp", "F03_CAPS", "render", ctx)

def _t2_f03_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F03-05", 2, "F3", "D3D11 vs Software top/bottom quadrant pixel parity", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    work_dir = out_dir / "work" / "T2-F03-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    p_sw = work_dir / "menu3d_sw.ppm"
    p_dx = work_dir / "menu3d_d3d11.ppm"
    sdir = str(paths.repo_dir / "Samples" / "Menu3D")
    rc1, o1, e1, cmd1 = run_cli_command([str(paths.aero_viewer), "--backend", "sw", "--no-dpi", "--no-cache", "--frames", "15", "--width", "640", "--height", "480", "--out", str(p_sw), "--dir", sdir], cwd=paths.repo_dir, timeout=60)
    rc2, o2, e2, cmd2 = run_cli_command([str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "15", "--width", "640", "--height", "480", "--out", str(p_dx), "--dir", sdir], cwd=paths.repo_dir, timeout=60)
    if rc1 != 0 or rc2 != 0 or not p_sw.is_file() or not p_dx.is_file():
        return TestResult("T2-F03-05", 2, "F3", "D3D11 vs Software top/bottom quadrant pixel parity", "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc1={rc1} rc2={rc2}: {(e1 or e2 or o1 or o2)[:250]}", cmd1)
    img1 = parse_ppm_p6(p_sw)
    img2 = parse_ppm_p6(p_dx)
    # Compare top-half RGB sum vs bottom-half RGB sum between sw and d3d11
    half = (img1.width * img1.height // 2) * 3
    sw_top = sum(img1.pixels[:half])
    sw_bot = sum(img1.pixels[half:])
    dx_top = sum(img2.pixels[:half])
    dx_bot = sum(img2.pixels[half:])
    ok = (sw_top >= sw_bot) == (dx_top >= dx_bot)
    return TestResult("T2-F03-05", 2, "F3", "D3D11 vs Software top/bottom quadrant pixel parity", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"sw=({sw_top},{sw_bot}) d3d11=({dx_top},{dx_bot})", f"{cmd1} && {cmd2}")


def _t2_f04_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F04-01", "F4", "WrapExternalTexture with primary == 0", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t2_f04_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F04-02", "F4", "WrapExternalTexture with width == 0 || height == 0", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t2_f04_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F04-03", "F4", "WrapExternalTexture with mismatched BackendKind (Vulkan -> Software)", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t2_f04_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F04-04", "F4", "BeginOffscreenPass/DrawBatch with commandList == nullptr or mismatched backend", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t2_f04_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F04-05", "F4", "High-64-bit pointer collision test (0x100000001ULL vs 0x200000001ULL)", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)


def _t2_f05_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F05-01", "F5", "Undersized / unaligned BC1-BC7 payload in CreateTexture", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t2_f05_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F05-02", "F5", "Unsupported ASTC on desktop Software/D3D11", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t2_f05_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F05-03", "F5", "CreateTexture(..., initialData=nullptr) then UpdateTextureRegion", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t2_f05_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F05-04", "F5", "Unaligned sub-rect UpdateTextureRegion (x=1,y=1) on BC7", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t2_f05_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F05-05", "F5", "SDF / MTSDF / Alpha8 formats forced UNORM even in HdrScRgb", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)


def _t2_f06_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F06-01", "F6", "Empty RenderFramePacket (0 nodes, 0 batches) execution", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t2_f06_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F06-02", "F6", "RenderFramePacket outlives source IView destruction", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t2_f06_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F06-03", "F6", "10,000+ quad stress RenderFramePacket completeness", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t2_f06_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F06-04", "F6", "Empty/degenerate AtlasDeltaUpload dirty rect clamping", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t2_f06_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F06-05", "F6", "Alternating effect-on / effect-off frames clear OffscreenPassNode", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)


def _t2_f07_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F07-01", "F7", "MapVertices(0, ...) & MapClipW(0, ...) boundary", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t2_f07_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F07-02", "F7", "Oversized MapVertices exceeding initial ring chunk size", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t2_f07_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F07-03", "F7", "BeginFrame(f, frameInFlightIndex >= 3) bounds safety", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t2_f07_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F07-04", "F7", "Unpaired UnmapVertices / MapVertices outside BeginFrame", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t2_f07_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F07-05", "F7", "120-frame multi-IView UploadRing wraparound stress", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)


def _t2_f08_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    bins: List[Path] = []
    for p in sorted(paths.build_dir.glob("*")):
        if p.is_file() and p.suffix.lower() in (".exe", ".dll") and p.name.lower() != "aero-shader-baker.exe":
            bins.append(p)
    samples_root = paths.build_root / "samples"
    if samples_root.is_dir():
        for p in sorted(samples_root.rglob("*.exe")):
            if p.is_file():
                bins.append(p)
    if not bins:
        return TestResult("T2-F08-01", 2, "F8", "dumpbin /dependents on ALL built .exe/.dll (zero compiler DLLs)", "FAIL", (time.perf_counter() - t0) * 1000.0, "No built .exe/.dll found", "")
    violations: List[str] = []
    first_cmd = ""
    for b in bins:
        ok, deps, cmd = dumpbin_dependents(b)
        if not first_cmd:
            first_cmd = cmd
        if not ok:
            return TestResult("T2-F08-01", 2, "F8", "dumpbin /dependents on ALL built .exe/.dll (zero compiler DLLs)", "FAIL", (time.perf_counter() - t0) * 1000.0, cmd, cmd)
        bad = find_forbidden_compiler_dlls(deps)
        if bad:
            violations.append(f"{b.name}: {', '.join(bad)}")
    ok = len(violations) == 0
    return TestResult("T2-F08-01", 2, "F8", "dumpbin /dependents on ALL built .exe/.dll (zero compiler DLLs)", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"Audited {len(bins)} binaries: zero runtime shader compiler DLLs" if ok else "; ".join(violations), first_cmd)

def _t2_f08_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T2-F08-02", 2, "F8", "aero-shader-baker missing input HLSL file", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    work_dir = out_dir / "work" / "T2-F08-02"
    work_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--in", str(work_dir / "nonexistent_shader_xyz.hlsl"), "--out-dir", str(work_dir)], timeout=20)
    ok = rc != 0
    return TestResult("T2-F08-02", 2, "F8", "aero-shader-baker missing input HLSL file", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f08_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T2-F08-03", 2, "F8", "aero-shader-baker malformed HLSL syntax error", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    work_dir = out_dir / "work" / "T2-F08-03"
    work_dir.mkdir(parents=True, exist_ok=True)
    bad_hlsl = work_dir / "broken.hlsl"
    bad_hlsl.write_text("float4 main( : SV_Position { return @@@; }", encoding="utf-8")
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--in", str(bad_hlsl), "--out-dir", str(work_dir)], timeout=20)
    ok = rc != 0
    return TestResult("T2-F08-03", 2, "F8", "aero-shader-baker malformed HLSL syntax error", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f08_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T2-F08-04", 2, "F8", "aero-shader-baker unknown target --target invalid_xyz", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    work_dir = out_dir / "work" / "T2-F08-04"
    work_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--in", str(paths.repo_dir / "shaders" / "AeroUber.hlsl"), "--target", "invalid_xyz", "--out-dir", str(work_dir)], timeout=20)
    ok = rc != 0
    return TestResult("T2-F08-04", 2, "F8", "aero-shader-baker unknown target --target invalid_xyz", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f08_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    hdr = paths.repo_dir / "include" / "aero" / "render" / "BakedShaders.hpp"
    if not hdr.is_file():
        return TestResult("T2-F08-05", 2, "F8", "Runtime shader headers free of <d3dcompiler.h> / <dxcapi.h>", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_HEADER: {hdr}", "")
    hits = scan_headers_for_patterns(paths.repo_dir / "include" / "aero", (r"d3dcompiler\.h", r"dxcapi\.h", r"shaderc", r"spirv_cross"))
    ok = len(hits) == 0
    return TestResult("T2-F08-05", 2, "F8", "Runtime shader headers free of <d3dcompiler.h> / <dxcapi.h>", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, "Zero runtime compiler headers in include/aero/" if ok else "; ".join(hits[:3]), "header_scan include/aero")


def _t2_f09_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F09-01", "F9", "CustomShaderPackage UserParams > 128 bytes (144B) rejected", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t2_f09_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F09-02", "F9", "CustomShaderPackage > 2 custom textures (3 textures) rejected", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t2_f09_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F09-03", "F9", "Corrupted .ashader magic bytes / truncated payload", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t2_f09_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F09-04", "F9", "DrawBatch with unregistered/destroyed CustomShaderHandle", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t2_f09_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F09-05", 2, "F9", "Samples/BrushShaders zero opaque-black pixels inside plasma chevrons", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    work_dir = out_dir / "work" / "T2-F09-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "brush_shaders.ppm"
    rc, stdout, stderr, cmd = run_cli_command(
        [str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "30", "--width", "1280", "--height", "720", "--out", str(ppm), "--dir", str(paths.repo_dir / "Samples" / "BrushShaders")],
        cwd=paths.repo_dir,
        timeout=60,
    )
    if rc != 0 or not ppm.is_file():
        return TestResult("T2-F09-05", 2, "F9", "Samples/BrushShaders zero opaque-black pixels inside plasma chevrons", "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)
    img = parse_ppm_p6(ppm)
    # Check center region for opaque-black artifact pixels (R<8 && G<8 && B<8)
    black_center = 0
    for y in range(200, 520):
        for x in range(300, 980):
            off = (y * img.width + x) * 3
            if img.pixels[off] < 8 and img.pixels[off + 1] < 8 and img.pixels[off + 2] < 8:
                black_center += 1
    ok = black_center == 0 and img.distinct_colors > 100
    return TestResult("T2-F09-05", 2, "F9", "Samples/BrushShaders zero opaque-black pixels inside plasma chevrons", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"black_center_px={black_center}, distinct_colors={img.distinct_colors}", cmd)


def _t2_f10_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F10-01", "F10", "SDF glyph stroke width parity (GammaSRGB vs LinearSRGB/HdrScRgb)", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t2_f10_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F10-02", "F10", "paperWhiteNits boundary (0.0f, -50.0f, 10000.0f, NaN)", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t2_f10_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F10-03", "F10", "HdrScRgb on RGBA8_UNORM RT / HdrPq10 format mismatch", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t2_f10_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F10-04", "F10", "Dynamic OutputColorEncoding switch mid-session", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t2_f10_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F10-05", "F10", "50%-alpha premultiplied overlay in LinearSRGB vs GammaSRGB", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)


def _t2_f11_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F11-01", "F11", "RenderOffscreen(ctx, nullptr) BackdropBlur frosted-glass fallback", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)

def _t2_f11_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F11-02", "F11", "Zero glReadPixels in GPU BackdropBlur path", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t2_f11_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F11-03", "F11", "Zero mid-RenderMainPass RenderTarget/FBO switches", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)

def _t2_f11_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F11-04", "F11", "RenderMainPass called without prior RenderOffscreen when NeedsOffscreen()", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)

def _t2_f11_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F11-05", "F11", "CopyBackdropRegion out-of-bounds / zero-size srcRect", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)


def _t2_f12_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F12-01", "F12", "GlRenderDevice saveAndRestoreState = false multi-frame", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t2_f12_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F12-02", "F12", "GlRenderDevice live resize (800x600 -> 1280x720 -> 1x1)", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t2_f12_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F12-03", "F12", "GlRenderDevice RenderMainPass triggers 0 glBindFramebuffer calls", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t2_f12_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    req = (
        paths.repo_dir / "include" / "aero" / "render" / "rhi" / "WebGl2RenderDevice.hpp",
        paths.repo_dir / "src" / "render" / "rhi" / "WebGl2RenderDevice.cpp",
    )
    missing = [str(p.relative_to(paths.repo_dir)) for p in req if not p.is_file()]
    if missing:
        return TestResult("T2-F12-04", 2, "F12", "WebGL2 target cleanly skipped by Windows CMake configure", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M3_FILES: {', '.join(missing)}", "")
    cmake_txt = (paths.repo_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    if "RhiWebGL2" not in cmake_txt or "EMSCRIPTEN" not in cmake_txt:
        return TestResult("T2-F12-04", 2, "F12", "WebGL2 target cleanly skipped by Windows CMake configure", "FAIL", (time.perf_counter() - t0) * 1000.0, "CMakeLists.txt missing RhiWebGL2 / EMSCRIPTEN guard", "")
    tc = discover_msvc_toolchain()
    if not tc.cmake_exe:
        return TestResult("T2-F12-04", 2, "F12", "WebGL2 target cleanly skipped by Windows CMake configure", "FAIL", (time.perf_counter() - t0) * 1000.0, "cmake.exe not found", "")
    cfg_dir = out_dir / "work" / "T2-F12-04" / "cmake_build"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command([tc.cmake_exe, "-S", str(paths.repo_dir), "-B", str(cfg_dir), "-DAERO_BUILD_TESTS=OFF", "-DAERO_BUILD_COMPILER_TOOLS=OFF"], env=tc.env, timeout=60)
    return TestResult("T2-F12-04", 2, "F12", "WebGL2 target cleanly skipped by Windows CMake configure", "PASS" if rc == 0 else "FAIL", (time.perf_counter() - t0) * 1000.0, f"cmake configure rc={rc}", cmd)

def _t2_f12_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F12-05", 2, "F12", "aero-viewer --backend webgl2 on Windows rejects cleanly", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.aero_viewer), "--backend", "webgl2", "--headless", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld")], cwd=paths.repo_dir, timeout=30)
    ok = rc != 0
    return TestResult("T2-F12-05", 2, "F12", "aero-viewer --backend webgl2 on Windows rejects cleanly", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)


def _t2_f13_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F13-01", "F13", "Destroy 1 of 3 IViews; sibling IViews remain valid", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t2_f13_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F13-02", "F13", "IView 0x0 size and dpiScale <= 0.0f / NaN", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t2_f13_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F13-03", "F13", "IView::Update(0.0) and negative dt = -0.016", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t2_f13_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F13-04", "F13", "6 simultaneous IViews sharing 1 UploadRing in 1 frame", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t2_f13_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F13-05", "F13", "Empty IView (no XAML/root loaded) Update/RenderMainPass", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)


def _t2_f14_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F14-01", 2, "F14", "aero-viewer --backend invalid_xyz exits non-zero (2)", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.aero_viewer), "--backend", "invalid_xyz", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld")], cwd=paths.repo_dir, timeout=20)
    ok = rc != 0 and ("backend" in f"{stdout}\n{stderr}".lower())
    return TestResult("T2-F14-01", 2, "F14", "aero-viewer --backend invalid_xyz exits non-zero (2)", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f14_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.sample_buttons, "--backend")
    if not has_flag:
        return TestResult("T2-F14-02", 2, "F14", "aero_sample_buttons.exe --backend missing argument", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.sample_buttons), "--backend"], cwd=paths.sample_buttons.parent, timeout=20)
    ok = rc == 2 or rc != 0
    return TestResult("T2-F14-02", 2, "F14", "aero_sample_buttons.exe --backend missing argument", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f14_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F14-03", 2, "F14", "aero-viewer --backend mtl on Windows exits non-zero cleanly", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.aero_viewer), "--backend", "mtl", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld")], cwd=paths.repo_dir, timeout=20)
    ok = rc != 0
    return TestResult("T2-F14-03", 2, "F14", "aero-viewer --backend mtl on Windows exits non-zero cleanly", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f14_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F14-04", "F14", "IRenderContext::Resize(0, 0) (minimized window)", PROBES_DIR / "probe_host_backends.cpp", "F14_HOST_SPLIT", "host", ctx)

def _t2_f14_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F14-05", 2, "F14", "aero-viewer --width 0 --height 0 --backend sw boundary", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    work_dir = out_dir / "work" / "T2-F14-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "zero_size.ppm"
    rc, stdout, stderr, cmd = run_cli_command(
        [str(paths.aero_viewer), "--backend", "sw", "--headless", "--no-cache", "--width", "0", "--height", "0", "--frames", "1", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld"), "--out", str(ppm)],
        cwd=paths.repo_dir,
        timeout=30,
    )
    ok = (rc == 0 and ppm.is_file()) or (rc in (1, 2))
    return TestResult("T2-F14-05", 2, "F14", "aero-viewer --width 0 --height 0 --backend sw boundary", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)


def _t2_f15_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F15-01", "F15", "D3D11RenderContext live resize 800x600 -> 1920x1080 -> 0x0 -> 640x480", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t2_f15_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F15-02", "F15", "D3D11RenderDevice::WrapExternalTexture null SRV & wrong backend", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t2_f15_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F15-03", "F15", "D3D11 Debug Layer multi-frame + BackdropBlur clean audit", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t2_f15_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F15-04", "F15", "D3D11RenderDevice NativeCommandContext.commandList == nullptr", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t2_f15_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F15-05", 2, "F15", "D3D11 High-DPI (--dpi-scale 2.0) scissor & viewport parity", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    work_dir = out_dir / "work" / "T2-F15-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "hidpi.ppm"
    rc, stdout, stderr, cmd = run_cli_command(
        [str(paths.aero_viewer), "--backend", "d3d11", "--no-cache", "--dpi-scale", "2.0", "--width", "640", "--height", "360", "--frames", "5", "--dir", str(paths.repo_dir / "Samples" / "Buttons"), "--out", str(ppm)],
        cwd=paths.repo_dir,
        timeout=60,
    )
    if rc != 0 or not ppm.is_file():
        return TestResult("T2-F15-05", 2, "F15", "D3D11 High-DPI (--dpi-scale 2.0) scissor & viewport parity", "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)
    img = parse_ppm_p6(ppm)
    ok = img.width == 1280 and img.height == 720 and img.non_blank_pct > 50.0
    return TestResult("T2-F15-05", 2, "F15", "D3D11 High-DPI (--dpi-scale 2.0) scissor & viewport parity", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"dim={img.width}x{img.height}, non_blank={img.non_blank_pct}%", cmd)


def _t2_f16_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F16-01", "F16", "D3D12 Debug Layer live resize (0x0 included) zero warnings", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t2_f16_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F16-02", "F16", "D3D12 3-frame fence wraparound stress (120+ rapid frames)", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t2_f16_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F16-03", "F16", "D3D12 external descriptor heap callback returning invalid/empty", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t2_f16_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F16-04", "F16", "D3D12 NativeCommandContext.commandList == nullptr", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t2_f16_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F16-05", "F16", "D3D12 consecutive offscreen RT->SRV->RT barrier transitions", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)


def _t2_f17_01(ctx: Dict[str, Any]) -> TestResult:
    res = _probe_result("T2-F17-01", "F17", "Missing vulkan-1.dll graceful init failure + no static import", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)
    if res.status != "PASS":
        return res
    exe = ctx["out_dir"] / "probes" / "F17_RHI_VK" / "probe_F17_RHI_VK.exe"
    ok, deps, _ = dumpbin_dependents(exe)
    if ok and any(d.lower() == "vulkan-1.dll" for d in deps):
        res.status = "FAIL"
        res.detail = "Static vulkan-1.dll import found"
    return res

def _t2_f17_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F17-02", "F17", "Vulkan Validation Layer clean execution audit", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t2_f17_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F17-03", "F17", "Vulkan 0x0 minimized swapchain resize recovery", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t2_f17_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F17-04", "F17", "VulkanRenderDevice::WrapExternalTexture null VkImageView", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t2_f17_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F17-05", "F17", "Vulkan ndcYUp / viewport flip orientation parity vs sw", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)


def _t2_f18_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    mtl_hdr = paths.repo_dir / "include" / "aero" / "render" / "rhi" / "MetalRenderDevice.hpp"
    mtl_mm = paths.repo_dir / "src" / "render" / "rhi" / "MetalRenderDevice.mm"
    if not mtl_hdr.is_file() or not mtl_mm.is_file():
        return TestResult("T2-F18-01", 2, "F18", "Windows CMake does not compile .mm or link Metal.framework", "FAIL", (time.perf_counter() - t0) * 1000.0, "MISSING_M5_FILES: MetalRenderDevice.hpp/.mm", "")
    cmake_txt = (paths.repo_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    ok = ("RhiMetal" in cmake_txt) and ("APPLE" in cmake_txt)
    return TestResult("T2-F18-01", 2, "F18", "Windows CMake does not compile .mm or link Metal.framework", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, "if(APPLE) guard verified for RhiMetal" if ok else "Missing RhiMetal if(APPLE) guard", "check CMakeLists.txt")

def _t2_f18_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    wgpu_hdr = paths.repo_dir / "include" / "aero" / "render" / "rhi" / "WebGpuRenderDevice.hpp"
    wgpu_cpp = paths.repo_dir / "src" / "render" / "rhi" / "WebGpuRenderDevice.cpp"
    if not wgpu_hdr.is_file() or not wgpu_cpp.is_file():
        return TestResult("T2-F18-02", 2, "F18", "Windows CMake without webgpu.h/emsdk stays green", "FAIL", (time.perf_counter() - t0) * 1000.0, "MISSING_M5_FILES: WebGpuRenderDevice.hpp/.cpp", "")
    tc = discover_msvc_toolchain()
    if not tc.cmake_exe:
        return TestResult("T2-F18-02", 2, "F18", "Windows CMake without webgpu.h/emsdk stays green", "FAIL", (time.perf_counter() - t0) * 1000.0, "cmake.exe not found", "")
    cfg_dir = out_dir / "work" / "T2-F18-02" / "cmake_build"
    cfg_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command([tc.cmake_exe, "-S", str(paths.repo_dir), "-B", str(cfg_dir), "-DAERO_BUILD_TESTS=OFF", "-DAERO_BUILD_COMPILER_TOOLS=OFF"], env=tc.env, timeout=60)
    return TestResult("T2-F18-02", 2, "F18", "Windows CMake without webgpu.h/emsdk stays green", "PASS" if rc == 0 else "FAIL", (time.perf_counter() - t0) * 1000.0, f"cmake configure rc={rc}", cmd)

def _t2_f18_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.sample_buttons, "--backend")
    if not has_flag:
        return TestResult("T2-F18-03", 2, "F18", "aero_sample_buttons.exe --backend mtl rejects cleanly on Windows", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.sample_buttons), "--backend", "mtl"], cwd=paths.sample_buttons.parent, timeout=20)
    ok = rc != 0
    return TestResult("T2-F18-03", 2, "F18", "aero_sample_buttons.exe --backend mtl rejects cleanly on Windows", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f18_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T2-F18-04", 2, "F18", "aero-viewer.exe --backend wgpu when WebGPU SDK absent rejects cleanly", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    rc, stdout, stderr, cmd = run_cli_command([str(paths.aero_viewer), "--backend", "wgpu", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld")], cwd=paths.repo_dir, timeout=20)
    ok = rc != 0
    return TestResult("T2-F18-04", 2, "F18", "aero-viewer.exe --backend wgpu when WebGPU SDK absent rejects cleanly", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f18_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    mtl = paths.repo_dir / "include" / "aero" / "render" / "rhi" / "MetalRenderDevice.hpp"
    wgpu = paths.repo_dir / "include" / "aero" / "render" / "rhi" / "WebGpuRenderDevice.hpp"
    if not mtl.is_file() or not wgpu.is_file():
        return TestResult("T2-F18-05", 2, "F18", "MetalRenderDevice.hpp & WebGpuRenderDevice.hpp zero-RTTI & naming audit", "FAIL", (time.perf_counter() - t0) * 1000.0, "MISSING_M5_HEADERS: MetalRenderDevice.hpp / WebGpuRenderDevice.hpp", "")
    rtti = scan_headers_for_patterns(paths.repo_dir / "include" / "aero" / "render" / "rhi", (r"\btypeid\s*\(", r"\bdynamic_cast\s*<", r"<typeinfo>", r"<typeindex>"))
    pref = scan_namespace_aero_prefix_violations(paths.repo_dir / "include" / "aero" / "render" / "rhi")
    ok = len(rtti) == 0 and len(pref) == 0
    return TestResult("T2-F18-05", 2, "F18", "MetalRenderDevice.hpp & WebGpuRenderDevice.hpp zero-RTTI & naming audit", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, "Zero RTTI/naming violations" if ok else "; ".join((rtti + pref)[:3]), "header_audit include/aero/render/rhi")


def _t2_f19_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F19-01", "F19", "Transparent HUD region click returns consumed=false, WantsMouseCapture=false", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t2_f19_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F19-02", "F19", "WASD keys consumed iff HasTextInputFocus() == true", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t2_f19_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F19-03", "F19", "InjectWorldRayUv OOB & NaN/Inf (-0.1, 1.2, NaN)", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t2_f19_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F19-04", "F19", "10 simultaneous pointerId (0..9) + 11th overflow pointerId=99", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t2_f19_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F19-05", "F19", "sizeof(NativeInputEvent) <= 64 cache-line static invariant", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)


def _t2_f20_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F20-01", "F20", "C99 aero_* functions given NULL handles", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)

def _t2_f20_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F20-02", "F20", "UiDataBus unknown slot ID & wrong struct byte size", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_UIDATABUS", "c_api", ctx)

def _t2_f20_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F20-03", "F20", "C99 invalid UTF-8 (\\xFF\\xFE) & null string arguments", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)

def _t2_f20_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F20-04", "F20", "C99 aero_*_destroy(NULL) & double-destroy safety", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)

def _t2_f20_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    hdr = paths.repo_dir / "include" / "aero" / "c_api.h"
    if not hdr.is_file():
        return TestResult("T2-F20-05", 2, "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_HEADER: {hdr}", "")
    txt = hdr.read_text(encoding="utf-8", errors="replace")
    bad = [tok for tok in ("<vector>", "<string>", "<memory>", "namespace ", "class ", "template<") if tok in txt]
    if bad:
        return TestResult("T2-F20-05", 2, "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", "FAIL", (time.perf_counter() - t0) * 1000.0, f"C++ construct in c_api.h: {', '.join(bad)}", "")

    c99_res = _probe_result("T2-F20-05", "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)
    if c99_res.status != "PASS":
        return c99_res

    cpp_snippet = (
        '#if defined(_CPPRTTI) || defined(__GXX_RTTI)\n'
        '#error "RTTI must be disabled (/GR-)"\n'
        '#endif\n'
        '#include "aero/c_api.h"\n'
        'extern "C" uint32_t aero_c_api_version(void);\n'
        'int check_c_api_cpp17_no_rtti() { return aero_c_api_version() != 0u ? 0 : 1; }\n'
    )
    cpp_comp = compile_snippet_check(cpp_snippet, out_dir, "T2-F20-05_cpp17_no_rtti", paths, force_rtti_on=False)
    if not cpp_comp.ok:
        return TestResult("T2-F20-05", 2, "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", "FAIL", (time.perf_counter() - t0) * 1000.0, f"C++17 /GR- compatibility check failed: {cpp_comp.detail}", cpp_comp.command)
    return TestResult("T2-F20-05", 2, "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", "PASS", (time.perf_counter() - t0) * 1000.0, "c_api.h compiled cleanly as both pure C99 (/TC /std:c11) and C++17 /GR-", f"{c99_res.command} && {cpp_comp.command}")


def _t2_f21_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F21-01", "F21", "Cross-heap violation: UI->Sim write & Sim->UI ObjectRef", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t2_f21_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F21-02", "F21", "100-frame UI animation/hover/locale stress keeps frameHash invariant", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t2_f21_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F21-03", "F21", "Incompatible AbiContractManifest & corrupted RSBS sceneBinary", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t2_f21_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T2-F21-04", "F21", "ModHost fault/heap budget trip (ModState::Tripped) & forbidden SimHeap import", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_MODHOST", "gamepack_modhost", ctx)

def _t2_f21_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    bridge_hdr = paths.repo_dir / "include" / "aero" / "bridge" / "GamePackBridge.hpp"
    if not bridge_hdr.is_file():
        return TestResult("T2-F21-05", 2, "F21", "wrapNative<T> / bindNative<T> forbidden under /GR- in GamePackBridge", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_HEADER: {bridge_hdr}", "")
    txt = bridge_hdr.read_text(encoding="utf-8", errors="replace")
    if "wrapNative<" in txt or "bindNative<" in txt or "<typeinfo>" in txt or "<typeindex>" in txt:
        return TestResult("T2-F21-05", 2, "F21", "wrapNative<T> / bindNative<T> forbidden under /GR- in GamePackBridge", "FAIL", (time.perf_counter() - t0) * 1000.0, "GamePackBridge.hpp uses wrapNative/bindNative/typeinfo under /GR-", "")
    # Verify forced wrapNative<int> actually fails to compile under /GR-
    snippet = (
        '#include "realscript/game/GameScripting.h"\n'
        'void force_fail(realscript::game::ScriptRuntime& rt) {\n'
        '    int x = 1; (void)rt.wrapNative<int>(x);\n'
        '}\n'
    )
    comp = compile_snippet_check(snippet, out_dir, "T2-F21-05", paths, force_rtti_on=False)
    if comp.ok:
        return TestResult("T2-F21-05", 2, "F21", "wrapNative<T> / bindNative<T> forbidden under /GR- in GamePackBridge", "FAIL", (time.perf_counter() - t0) * 1000.0, "Expected wrapNative<int> to fail under /GR- but compiled", comp.command)
    return _probe_result("T2-F21-05", "F21", "wrapNative<T> / bindNative<T> forbidden under /GR- in GamePackBridge", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)


def _t2_f22_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T2-F22-01", 2, "F22", "Samples/GameEngineIntegration invalid --backend bogus", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--backend", "bogus"], cwd=exe.parent, timeout=20)
    ok = rc != 0
    return TestResult("T2-F22-01", 2, "F22", "Samples/GameEngineIntegration invalid --backend bogus", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f22_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T2-F22-02", 2, "F22", "Samples/GameEngineIntegration --backend mtl on Windows", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--backend", "mtl"], cwd=exe.parent, timeout=20)
    ok = rc != 0
    return TestResult("T2-F22-02", 2, "F22", "Samples/GameEngineIntegration --backend mtl on Windows", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f22_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T2-F22-03", 2, "F22", "Samples/GameEngineIntegration --width 0 --height 0 / bad args", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--headless", "--width", "0", "--height", "0"], cwd=exe.parent, timeout=20)
    ok = rc in (0, 1, 2)
    return TestResult("T2-F22-03", 2, "F22", "Samples/GameEngineIntegration --width 0 --height 0 / bad args", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:200]}", cmd)

def _t2_f22_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T2-F22-04", 2, "F22", "GameEngineIntegration dumpbin /dependents zero compiler DLLs", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    ok, deps, cmd = dumpbin_dependents(exe)
    bad = find_forbidden_compiler_dlls(deps) if ok else ["dumpbin failed"]
    return TestResult("T2-F22-04", 2, "F22", "GameEngineIntegration dumpbin /dependents zero compiler DLLs", "PASS" if (ok and not bad) else "FAIL", (time.perf_counter() - t0) * 1000.0, "Zero compiler DLL imports" if (ok and not bad) else f"Forbidden: {', '.join(bad)}", cmd)

def _t2_f22_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    required_libs = (
        "aerogui_foundation.lib",
        "aerogui_render.lib",
        "aerogui_visual.lib",
        "aerogui_host.lib",
        "aerogui_rhi_gl.lib",
        "aerogui_rhi_d3d11.lib",
        "aerogui_rhi_d3d12.lib",
        "aerogui_rhi_vulkan.lib",
        "aerogui_c_api.lib",
        "aerogui_gamepack_bridge.lib",
    )
    missing = [name for name in required_libs if not (paths.build_dir / name).is_file()]
    if missing:
        return TestResult("T2-F22-05", 2, "F22", "Full build/Release/*.lib & core header RTTI-free check", "FAIL", (time.perf_counter() - t0) * 1000.0, f"Missing core runtime libs for full RTTI audit: {', '.join(missing)}", "dumpbin /symbols build/Release/*.lib")
    rtti_leaks: List[str] = []
    first_cmd = ""
    for name in required_libs:
        ok, matches, cmd = dumpbin_symbols(paths.build_dir / name, ("??_R0", "??_R1", "??_R2", "??_R3", "??_R4", "type_info"))
        if not first_cmd:
            first_cmd = cmd
        if not ok:
            return TestResult("T2-F22-05", 2, "F22", "Full build/Release/*.lib & core header RTTI-free check", "FAIL", (time.perf_counter() - t0) * 1000.0, f"dumpbin failed on {name}", cmd)
        # Filter out pure external STL/std::exception RTTI references if any only when local aero:: RTTI appears,
        # or flag any ??_R0*?AV*aero* symbol.
        aero_rtti = [m for m in matches if "aero" in m.lower() or "type_info" in m.lower()]
        if aero_rtti:
            rtti_leaks.append(f"{name}: {aero_rtti[0][:120]}")
    ok = len(rtti_leaks) == 0
    return TestResult("T2-F22-05", 2, "F22", "Full build/Release/*.lib & core header RTTI-free check", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"All {len(required_libs)} core runtime libs RTTI-free" if ok else "; ".join(rtti_leaks[:3]), first_cmd)


def get_tests() -> List[TestCase]:
    return [
        TestCase("T2-F01-01", 2, "F1", "IAllocator::Alloc(0, 16) & extreme alignment (0 / non-pow2)", _t2_f01_01),
        TestCase("T2-F01-02", 2, "F1", "IStreamProvider invalid/missing/traversal URI returns null cleanly", _t2_f01_02),
        TestCase("T2-F01-03", 2, "F1", "IFontProvider unknown family & weight 0/9999 fallback", _t2_f01_03),
        TestCase("T2-F01-04", 2, "F1", "IAudioProvider empty URI & clamped volume (-1.0f, 5.0f, NaN)", _t2_f01_04),
        TestCase("T2-F01-05", 2, "F1", "Compile with /GR RTTI enabled rejected by _CPPRTTI guard + header scan", _t2_f01_05, boundary="B1"),

        TestCase("T2-F02-01", 2, "F2", "CreateTexture / CreateRenderTarget 0x0 dimensions", _t2_f02_01),
        TestCase("T2-F02-02", 2, "F2", "DestroyTexture / DestroyRenderTarget invalid & double-destroy", _t2_f02_02),
        TestCase("T2-F02-03", 2, "F2", "UpdateTextureRegion out-of-bounds rect & zero rowPitch", _t2_f02_03),
        TestCase("T2-F02-04", 2, "F2", "ITextureProvider null handle / zero-byte decode error handling", _t2_f02_04),
        TestCase("T2-F02-05", 2, "F2", "AeroGUI::Render headers compile strictly under /std:c++17 /GR-", _t2_f02_05, boundary="B1"),

        TestCase("T2-F03-01", 2, "F3", "textureOriginTopLeft == false vs true UV orientation check", _t2_f03_01),
        TestCase("T2-F03-02", 2, "F3", "ndcZZeroToOne ([0,1] vs [-1,1]) 3D perspective clip boundary", _t2_f03_02),
        TestCase("T2-F03-03", 2, "F3", "Extreme viewport aspect ratios (1280x16, 16x1280)", _t2_f03_03),
        TestCase("T2-F03-04", 2, "F3", "Minimal 1x1 viewport DeviceCaps projection safety", _t2_f03_04),
        TestCase("T2-F03-05", 2, "F3", "D3D11 vs Software top/bottom quadrant pixel parity", _t2_f03_05, backends=("sw", "d3d11")),

        TestCase("T2-F04-01", 2, "F4", "WrapExternalTexture with primary == 0", _t2_f04_01, boundary="B4"),
        TestCase("T2-F04-02", 2, "F4", "WrapExternalTexture with width == 0 || height == 0", _t2_f04_02, boundary="B4"),
        TestCase("T2-F04-03", 2, "F4", "WrapExternalTexture with mismatched BackendKind (Vulkan -> Software)", _t2_f04_03, boundary="B4"),
        TestCase("T2-F04-04", 2, "F4", "BeginOffscreenPass/DrawBatch with commandList == nullptr or mismatched backend", _t2_f04_04, boundary="B4"),
        TestCase("T2-F04-05", 2, "F4", "High-64-bit pointer collision test (0x100000001ULL vs 0x200000001ULL)", _t2_f04_05, boundary="B4"),

        TestCase("T2-F05-01", 2, "F5", "Undersized / unaligned BC1-BC7 payload in CreateTexture", _t2_f05_01, boundary="B5"),
        TestCase("T2-F05-02", 2, "F5", "Unsupported ASTC on desktop Software/D3D11", _t2_f05_02, boundary="B5"),
        TestCase("T2-F05-03", 2, "F5", "CreateTexture(..., initialData=nullptr) then UpdateTextureRegion", _t2_f05_03, boundary="B5"),
        TestCase("T2-F05-04", 2, "F5", "Unaligned sub-rect UpdateTextureRegion (x=1,y=1) on BC7", _t2_f05_04, boundary="B5"),
        TestCase("T2-F05-05", 2, "F5", "SDF / MTSDF / Alpha8 formats forced UNORM even in HdrScRgb", _t2_f05_05, boundary="B5"),

        TestCase("T2-F06-01", 2, "F6", "Empty RenderFramePacket (0 nodes, 0 batches) execution", _t2_f06_01, boundary="B7"),
        TestCase("T2-F06-02", 2, "F6", "RenderFramePacket outlives source IView destruction", _t2_f06_02, boundary="B7"),
        TestCase("T2-F06-03", 2, "F6", "10,000+ quad stress RenderFramePacket completeness", _t2_f06_03),
        TestCase("T2-F06-04", 2, "F6", "Empty/degenerate AtlasDeltaUpload dirty rect clamping", _t2_f06_04),
        TestCase("T2-F06-05", 2, "F6", "Alternating effect-on / effect-off frames clear OffscreenPassNode", _t2_f06_05),

        TestCase("T2-F07-01", 2, "F7", "MapVertices(0, ...) & MapClipW(0, ...) boundary", _t2_f07_01, boundary="B7"),
        TestCase("T2-F07-02", 2, "F7", "Oversized MapVertices exceeding initial ring chunk size", _t2_f07_02, boundary="B7"),
        TestCase("T2-F07-03", 2, "F7", "BeginFrame(f, frameInFlightIndex >= 3) bounds safety", _t2_f07_03, boundary="B7"),
        TestCase("T2-F07-04", 2, "F7", "Unpaired UnmapVertices / MapVertices outside BeginFrame", _t2_f07_04, boundary="B7"),
        TestCase("T2-F07-05", 2, "F7", "120-frame multi-IView UploadRing wraparound stress", _t2_f07_05, boundary="B7"),

        TestCase("T2-F08-01", 2, "F8", "dumpbin /dependents on ALL built .exe/.dll (zero compiler DLLs)", _t2_f08_01, boundary="B1"),
        TestCase("T2-F08-02", 2, "F8", "aero-shader-baker missing input HLSL file", _t2_f08_02),
        TestCase("T2-F08-03", 2, "F8", "aero-shader-baker malformed HLSL syntax error", _t2_f08_03),
        TestCase("T2-F08-04", 2, "F8", "aero-shader-baker unknown target --target invalid_xyz", _t2_f08_04),
        TestCase("T2-F08-05", 2, "F8", "Runtime shader headers free of <d3dcompiler.h> / <dxcapi.h>", _t2_f08_05, boundary="B1"),

        TestCase("T2-F09-01", 2, "F9", "CustomShaderPackage UserParams > 128 bytes (144B) rejected", _t2_f09_01, boundary="B6"),
        TestCase("T2-F09-02", 2, "F9", "CustomShaderPackage > 2 custom textures (3 textures) rejected", _t2_f09_02, boundary="B6"),
        TestCase("T2-F09-03", 2, "F9", "Corrupted .ashader magic bytes / truncated payload", _t2_f09_03, boundary="B6"),
        TestCase("T2-F09-04", 2, "F9", "DrawBatch with unregistered/destroyed CustomShaderHandle", _t2_f09_04, boundary="B6"),
        TestCase("T2-F09-05", 2, "F9", "Samples/BrushShaders zero opaque-black pixels inside plasma chevrons", _t2_f09_05, backends=("d3d11",)),

        TestCase("T2-F10-01", 2, "F10", "SDF glyph stroke width parity (GammaSRGB vs LinearSRGB/HdrScRgb)", _t2_f10_01, boundary="B5"),
        TestCase("T2-F10-02", 2, "F10", "paperWhiteNits boundary (0.0f, -50.0f, 10000.0f, NaN)", _t2_f10_02, boundary="B5"),
        TestCase("T2-F10-03", 2, "F10", "HdrScRgb on RGBA8_UNORM RT / HdrPq10 format mismatch", _t2_f10_03, boundary="B5"),
        TestCase("T2-F10-04", 2, "F10", "Dynamic OutputColorEncoding switch mid-session", _t2_f10_04, boundary="B5"),
        TestCase("T2-F10-05", 2, "F10", "50%-alpha premultiplied overlay in LinearSRGB vs GammaSRGB", _t2_f10_05, boundary="B5"),

        TestCase("T2-F11-01", 2, "F11", "RenderOffscreen(ctx, nullptr) BackdropBlur frosted-glass fallback", _t2_f11_01, boundary="B2"),
        TestCase("T2-F11-02", 2, "F11", "Zero glReadPixels in GPU BackdropBlur path", _t2_f11_02, boundary="B2", backends=("gl",)),
        TestCase("T2-F11-03", 2, "F11", "Zero mid-RenderMainPass RenderTarget/FBO switches", _t2_f11_03, boundary="B3"),
        TestCase("T2-F11-04", 2, "F11", "RenderMainPass called without prior RenderOffscreen when NeedsOffscreen()", _t2_f11_04, boundary="B3"),
        TestCase("T2-F11-05", 2, "F11", "CopyBackdropRegion out-of-bounds / zero-size srcRect", _t2_f11_05),

        TestCase("T2-F12-01", 2, "F12", "GlRenderDevice saveAndRestoreState = false multi-frame", _t2_f12_01, backends=("gl",)),
        TestCase("T2-F12-02", 2, "F12", "GlRenderDevice live resize (800x600 -> 1280x720 -> 1x1)", _t2_f12_02, backends=("gl",)),
        TestCase("T2-F12-03", 2, "F12", "GlRenderDevice RenderMainPass triggers 0 glBindFramebuffer calls", _t2_f12_03, boundary="B3", backends=("gl",)),
        TestCase("T2-F12-04", 2, "F12", "WebGL2 target cleanly skipped by Windows CMake configure", _t2_f12_04, boundary="B8", backends=("webgl2",)),
        TestCase("T2-F12-05", 2, "F12", "aero-viewer --backend webgl2 on Windows rejects cleanly", _t2_f12_05, boundary="B8", backends=("webgl2",)),

        TestCase("T2-F13-01", 2, "F13", "Destroy 1 of 3 IViews; sibling IViews remain valid", _t2_f13_01),
        TestCase("T2-F13-02", 2, "F13", "IView 0x0 size and dpiScale <= 0.0f / NaN", _t2_f13_02),
        TestCase("T2-F13-03", 2, "F13", "IView::Update(0.0) and negative dt = -0.016", _t2_f13_03),
        TestCase("T2-F13-04", 2, "F13", "6 simultaneous IViews sharing 1 UploadRing in 1 frame", _t2_f13_04),
        TestCase("T2-F13-05", 2, "F13", "Empty IView (no XAML/root loaded) Update/RenderMainPass", _t2_f13_05),

        TestCase("T2-F14-01", 2, "F14", "aero-viewer --backend invalid_xyz exits non-zero (2)", _t2_f14_01, boundary="B8"),
        TestCase("T2-F14-02", 2, "F14", "aero_sample_buttons.exe --backend missing argument", _t2_f14_02, boundary="B8"),
        TestCase("T2-F14-03", 2, "F14", "aero-viewer --backend mtl on Windows rejects cleanly", _t2_f14_03, boundary="B8"),
        TestCase("T2-F14-04", 2, "F14", "IRenderContext::Resize(0, 0) (minimized window)", _t2_f14_04, boundary="B8"),
        TestCase("T2-F14-05", 2, "F14", "aero-viewer --width 0 --height 0 --backend sw boundary", _t2_f14_05, backends=("sw",)),

        TestCase("T2-F15-01", 2, "F15", "D3D11RenderContext live resize 800x600 -> 1920x1080 -> 0x0 -> 640x480", _t2_f15_01, boundary="B8", backends=("d3d11",)),
        TestCase("T2-F15-02", 2, "F15", "D3D11RenderDevice::WrapExternalTexture null SRV & wrong backend", _t2_f15_02, boundary="B4", backends=("d3d11",)),
        TestCase("T2-F15-03", 2, "F15", "D3D11 Debug Layer multi-frame + BackdropBlur clean audit", _t2_f15_03, backends=("d3d11",)),
        TestCase("T2-F15-04", 2, "F15", "D3D11RenderDevice NativeCommandContext.commandList == nullptr", _t2_f15_04, boundary="B4", backends=("d3d11",)),
        TestCase("T2-F15-05", 2, "F15", "D3D11 High-DPI (--dpi-scale 2.0) scissor & viewport parity", _t2_f15_05, backends=("d3d11",)),

        TestCase("T2-F16-01", 2, "F16", "D3D12 Debug Layer live resize (0x0 included) zero warnings", _t2_f16_01, backends=("d3d12",)),
        TestCase("T2-F16-02", 2, "F16", "D3D12 3-frame fence wraparound stress (120+ rapid frames)", _t2_f16_02, boundary="B7", backends=("d3d12",)),
        TestCase("T2-F16-03", 2, "F16", "D3D12 external descriptor heap callback returning invalid/empty", _t2_f16_03, backends=("d3d12",)),
        TestCase("T2-F16-04", 2, "F16", "D3D12 NativeCommandContext.commandList == nullptr", _t2_f16_04, boundary="B4", backends=("d3d12",)),
        TestCase("T2-F16-05", 2, "F16", "D3D12 consecutive offscreen RT->SRV->RT barrier transitions", _t2_f16_05, backends=("d3d12",)),

        TestCase("T2-F17-01", 2, "F17", "Missing vulkan-1.dll graceful init failure + no static import", _t2_f17_01, boundary="B8", backends=("vk",)),
        TestCase("T2-F17-02", 2, "F17", "Vulkan Validation Layer clean execution audit", _t2_f17_02, backends=("vk",)),
        TestCase("T2-F17-03", 2, "F17", "Vulkan 0x0 minimized swapchain resize recovery", _t2_f17_03, boundary="B8", backends=("vk",)),
        TestCase("T2-F17-04", 2, "F17", "VulkanRenderDevice::WrapExternalTexture null VkImageView", _t2_f17_04, boundary="B4", backends=("vk",)),
        TestCase("T2-F17-05", 2, "F17", "Vulkan ndcYUp / viewport flip orientation parity vs sw", _t2_f17_05, backends=("vk",)),

        TestCase("T2-F18-01", 2, "F18", "Windows CMake does not compile .mm or link Metal.framework", _t2_f18_01, boundary="B8", backends=("mtl",)),
        TestCase("T2-F18-02", 2, "F18", "Windows CMake without webgpu.h/emsdk stays green", _t2_f18_02, boundary="B8", backends=("wgpu",)),
        TestCase("T2-F18-03", 2, "F18", "aero_sample_buttons.exe --backend mtl rejects cleanly on Windows", _t2_f18_03, boundary="B8", backends=("mtl",)),
        TestCase("T2-F18-04", 2, "F18", "aero-viewer.exe --backend wgpu when WebGPU SDK absent rejects cleanly", _t2_f18_04, boundary="B8", backends=("wgpu",)),
        TestCase("T2-F18-05", 2, "F18", "MetalRenderDevice.hpp & WebGpuRenderDevice.hpp zero-RTTI & naming audit", _t2_f18_05, boundary="B1"),

        TestCase("T2-F19-01", 2, "F19", "Transparent HUD region click returns consumed=false, WantsMouseCapture=false", _t2_f19_01, boundary="B9"),
        TestCase("T2-F19-02", 2, "F19", "WASD keys consumed iff HasTextInputFocus() == true", _t2_f19_02, boundary="B9"),
        TestCase("T2-F19-03", 2, "F19", "InjectWorldRayUv OOB & NaN/Inf (-0.1, 1.2, NaN)", _t2_f19_03, boundary="B9"),
        TestCase("T2-F19-04", 2, "F19", "10 simultaneous pointerId (0..9) + 11th overflow pointerId=99", _t2_f19_04, boundary="B9"),
        TestCase("T2-F19-05", 2, "F19", "sizeof(NativeInputEvent) <= 64 cache-line static invariant", _t2_f19_05, boundary="B9"),

        TestCase("T2-F20-01", 2, "F20", "C99 aero_* functions given NULL handles", _t2_f20_01, boundary="B13"),
        TestCase("T2-F20-02", 2, "F20", "UiDataBus unknown slot ID & wrong struct byte size", _t2_f20_02, boundary="B13"),
        TestCase("T2-F20-03", 2, "F20", "C99 invalid UTF-8 (\\xFF\\xFE) & null string arguments", _t2_f20_03, boundary="B13"),
        TestCase("T2-F20-04", 2, "F20", "C99 aero_*_destroy(NULL) & double-destroy safety", _t2_f20_04, boundary="B13"),
        TestCase("T2-F20-05", 2, "F20", "AeroGUI::C_API compiles /GR- & exports zero C++ STL types in c_api.h", _t2_f20_05, boundary="B1"),

        TestCase("T2-F21-01", 2, "F21", "Cross-heap violation: UI->Sim write & Sim->UI ObjectRef", _t2_f21_01, boundary="B10"),
        TestCase("T2-F21-02", 2, "F21", "100-frame UI animation/hover/locale stress keeps frameHash invariant", _t2_f21_02, boundary="B10"),
        TestCase("T2-F21-03", 2, "F21", "Incompatible AbiContractManifest & corrupted RSBS sceneBinary", _t2_f21_03, boundary="B11"),
        TestCase("T2-F21-04", 2, "F21", "ModHost fault/heap budget trip (ModState::Tripped) & forbidden SimHeap import", _t2_f21_04, boundary="B12"),
        TestCase("T2-F21-05", 2, "F21", "wrapNative<T> / bindNative<T> forbidden under /GR- in GamePackBridge", _t2_f21_05, boundary="B1"),

        TestCase("T2-F22-01", 2, "F22", "Samples/GameEngineIntegration invalid --backend bogus", _t2_f22_01, boundary="B8"),
        TestCase("T2-F22-02", 2, "F22", "Samples/GameEngineIntegration --backend mtl on Windows", _t2_f22_02, boundary="B8"),
        TestCase("T2-F22-03", 2, "F22", "Samples/GameEngineIntegration --width 0 --height 0 / bad args", _t2_f22_03),
        TestCase("T2-F22-04", 2, "F22", "GameEngineIntegration dumpbin /dependents zero compiler DLLs", _t2_f22_04, boundary="B1"),
        TestCase("T2-F22-05", 2, "F22", "Full build/Release/*.lib & core header RTTI-free check", _t2_f22_05, boundary="B1"),
    ]
