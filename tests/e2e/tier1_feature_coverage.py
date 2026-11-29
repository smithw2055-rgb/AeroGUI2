from __future__ import annotations

import re
import time
from pathlib import Path
from typing import Any, Dict, List, Sequence, Tuple

from e2e_common import (
    PROBES_DIR,
    AeroPaths,
    check_git_dirty_preserved,
    cli_supports_flag,
    compile_and_run_c99_probe,
    compile_and_run_cpp17_no_rtti_probe,
    diff_ppm_images,
    dumpbin_dependents,
    dumpbin_symbols,
    find_capture_entry,
    find_forbidden_compiler_dlls,
    parse_ppm_p6,
    run_cli_command,
    scan_namespace_aero_prefix_violations,
)
from test_catalog import TestCase, TestResult


def _probe_result(
    case_id: str,
    tier: int,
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
        tier=tier,
        feature=feature,
        name=name,
        status="PASS" if pr.ok else "FAIL",
        duration_ms=(time.perf_counter() - t0) * 1000.0,
        detail=pr.detail,
        command=pr.command,
    )


def _run_viewer_ppm_parity(
    case_id: str,
    feature: str,
    name: str,
    sample_dir: str,
    target_name: str,
    backend_flag: str,
    golden_backend: str,
    frames: int,
    max_mae: float,
    max_changed_pct: float,
    ctx: Dict[str, Any],
    extra_flags: Sequence[str] = ("--no-dpi", "--no-cache"),
    require_backend_flag: bool = True,
) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    manifest: Dict[str, Any] = ctx["manifest"]
    work_dir = out_dir / "work" / case_id
    work_dir.mkdir(parents=True, exist_ok=True)
    out_ppm = work_dir / f"{target_name}_{backend_flag.strip('-')}.ppm"

    if require_backend_flag:
        has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
        if not has_flag:
            return TestResult(
                id=case_id,
                tier=1,
                feature=feature,
                name=name,
                status="FAIL",
                duration_ms=(time.perf_counter() - t0) * 1000.0,
                detail=flag_detail,
                command=flag_cmd,
            )

    golden_entry = find_capture_entry(manifest, target_name, golden_backend)
    if golden_entry is None:
        return TestResult(
            id=case_id,
            tier=1,
            feature=feature,
            name=name,
            status="FAIL",
            duration_ms=(time.perf_counter() - t0) * 1000.0,
            detail=f"Missing baseline manifest capture for ({target_name}, {golden_backend})",
            command="",
        )
    golden_ppm = Path(golden_entry["ppm_path"])
    if not golden_ppm.is_file():
        return TestResult(
            id=case_id,
            tier=1,
            feature=feature,
            name=name,
            status="FAIL",
            duration_ms=(time.perf_counter() - t0) * 1000.0,
            detail=f"Golden PPM missing on disk: {golden_ppm}",
            command="",
        )

    args: List[str] = [str(paths.aero_viewer)]
    if backend_flag.startswith("--backend="):
        args.extend(["--backend", backend_flag.split("=", 1)[1]])
    else:
        args.append(backend_flag)
    args.extend(extra_flags)
    args.extend(
        [
            "--frames",
            str(frames),
            "--width",
            "1280",
            "--height",
            "720",
            "--out",
            str(out_ppm),
            "--dir",
            str(paths.repo_dir / "Samples" / sample_dir),
        ]
    )
    rc, stdout, stderr, cmd_str = run_cli_command(args, cwd=paths.repo_dir, timeout=90)
    if rc != 0 or not out_ppm.is_file():
        err_snip = (stderr or stdout).strip()[:400]
        return TestResult(
            id=case_id,
            tier=1,
            feature=feature,
            name=name,
            status="FAIL",
            duration_ms=(time.perf_counter() - t0) * 1000.0,
            detail=f"aero-viewer failed (rc={rc}): {err_snip}",
            command=cmd_str,
        )

    diff = diff_ppm_images(out_ppm, golden_ppm)
    if not diff.same_dimensions:
        return TestResult(
            id=case_id,
            tier=1,
            feature=feature,
            name=name,
            status="FAIL",
            duration_ms=(time.perf_counter() - t0) * 1000.0,
            detail=f"Dimension mismatch: actual={diff.actual_width}x{diff.actual_height} vs golden={diff.golden_width}x{diff.golden_height}",
            command=cmd_str,
        )
    ok = diff.mae_per_channel <= max_mae and diff.changed_pixel_pct <= max_changed_pct
    return TestResult(
        id=case_id,
        tier=1,
        feature=feature,
        name=name,
        status="PASS" if ok else "FAIL",
        duration_ms=(time.perf_counter() - t0) * 1000.0,
        detail=(
            f"exact={diff.exact_match} mae={diff.mae_per_channel:.3f} "
            f"changed={diff.changed_pixel_pct:.3f}% (max_mae={max_mae}, max_chg={max_changed_pct}%)"
        ),
        command=cmd_str,
    )


def _check_rhi_files_and_cmake_guard(
    case_id: str,
    feature: str,
    name: str,
    required_files: Sequence[str],
    cmake_guard_tokens: Sequence[str],
    ctx: Dict[str, Any],
) -> Tuple[bool, str]:
    paths: AeroPaths = ctx["paths"]
    missing = [rel for rel in required_files if not (paths.repo_dir / rel).is_file()]
    if missing:
        return (False, f"Missing target files: {', '.join(missing)}")
    cmake_text = (paths.repo_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    missing_toks = [tok for tok in cmake_guard_tokens if tok not in cmake_text]
    if missing_toks:
        return (False, f"CMakeLists.txt missing required target/guard tokens: {', '.join(missing_toks)}")
    return (True, "Target files and CMakeLists.txt guard verified")


def _t1_f01_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F01-01", 1, "F1", "IAllocator custom alloc/realloc/free alignment", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t1_f01_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F01-02", 1, "F1", "IStreamProvider custom URI read & default fallback", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t1_f01_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F01-03", 1, "F1", "IFontProvider family/weight stream & fallback", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t1_f01_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F01-04", 1, "F1", "IAudioProvider PlaySoundAction event routing", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)

def _t1_f01_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F01-05", 1, "F1", "AeroGUI::Foundation C++17 /GR- & unprefixed aero ABI", PROBES_DIR / "probe_rhi_rtti.cpp", "F01_FOUNDATION", "foundation", ctx)


def _t1_f02_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F02-01", 1, "F2", "SoftwareRenderDevice lifecycle & Kind()", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t1_f02_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F02-02", 1, "F2", "All 9 AeroPrimType primitives via SoftwareRenderDevice", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t1_f02_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F02-03", 1, "F2", "ITextureProvider pass-through & Skyline atlas fallback", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t1_f02_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F02-04", 1, "F2", "CreateTexture, UpdateTextureRegion, CreateRenderTarget", PROBES_DIR / "probe_rhi_rtti.cpp", "F02_RENDER_SW", "render", ctx)

def _t1_f02_05(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity(
        "T1-F02-05",
        "F2",
        "aero-viewer --headless Buttons baseline parity",
        sample_dir="Buttons",
        target_name="Buttons",
        backend_flag="--headless",
        golden_backend="software",
        frames=60,
        max_mae=1.0,
        max_changed_pct=0.5,
        ctx=ctx,
        extra_flags=("--no-cache",),
        require_backend_flag=False,
    )


def _t1_f03_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F03-01", 1, "F3", "SoftwareRenderDevice::Caps() top-left texture origin", PROBES_DIR / "probe_rhi_rtti.cpp", "F03_CAPS", "render", ctx)

def _t1_f03_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F03-02", 1, "F3", "GlRenderDevice::Caps() NDC Z [-1,1] & bottom-left origin", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t1_f03_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F03-03", 1, "F3", "D3D11/D3D12 Caps() NDC [0,1] & top-left origin", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t1_f03_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F03-04", 1, "F3", "VulkanRenderDevice::Caps() NDC & origin semantics", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t1_f03_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T1-F03-05", 1, "F3", "Asymmetric sample orientation parity (sw vs gl)", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    r_sw = _run_viewer_ppm_parity("T1-F03-05_sw", "F3", "Menu3D sw", "Menu3D", "Menu3D", "--backend=sw", "software", 15, 4.0, 2.5, ctx)
    if r_sw.status != "PASS":
        r_sw.id = "T1-F03-05"
        r_sw.name = "Asymmetric sample orientation parity (sw vs gl)"
        return r_sw
    r_gl = _run_viewer_ppm_parity("T1-F03-05_gl", "F3", "Menu3D gl", "Menu3D", "Menu3D", "--backend=gl", "gpu", 15, 4.0, 2.5, ctx)
    r_gl.id = "T1-F03-05"
    r_gl.name = "Asymmetric sample orientation parity (sw vs gl)"
    return r_gl


def _t1_f04_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F04-01", 1, "F4", "BackendKind, NativeCommandContext, NativeTextureHandle ABI", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t1_f04_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F04-02", 1, "F4", "64-bit primary & descriptor high-bit preservation", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t1_f04_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F04-03", 1, "F4", "ImageAtlas 64-bit NativeTextureHandle migration", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t1_f04_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F04-04", 1, "F4", "IRenderDevice::WrapExternalTexture round-trip", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)

def _t1_f04_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F04-05", 1, "F4", "NativeCommandContext frameInFlight & extraContext routing", PROBES_DIR / "probe_rhi_rtti.cpp", "F04_HANDLES", "render", ctx)


def _t1_f05_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F05-01", 1, "F5", "RGBA8_UNORM & RGBA8_SRGB texture creation & upload", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t1_f05_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F05-02", 1, "F5", "R8_UNORM linear single-channel SDF/mask texture", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t1_f05_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F05-03", 1, "F5", "HDR RGBA16F & RGB10A2_UNORM RT/texture creation", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t1_f05_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F05-04", 1, "F5", "Hardware-compressed BC1-BC7 pass-through", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)

def _t1_f05_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F05-05", 1, "F5", "ASTC format descriptor & capability query", PROBES_DIR / "probe_rhi_rtti.cpp", "F05_FORMATS", "render", ctx)


def _t1_f06_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F06-01", 1, "F6", "RenderFramePacket built at end of IView::Update(dt)", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t1_f06_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F06-02", 1, "F6", "OffscreenPassNode graph extraction for effects", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t1_f06_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F06-03", 1, "F6", "Zero script-heap ObjectRef / mutable VisualWorld pointers", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t1_f06_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F06-04", 1, "F6", "Dual-thread Game/Render concurrent RenderFramePacket", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)

def _t1_f06_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F06-05", 1, "F6", "Cross-page identical-state draw batch merging", PROBES_DIR / "probe_rhi_rtti.cpp", "F06_FRAME_PACKET", "visual", ctx)


def _t1_f07_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F07-01", 1, "F7", "MapVertices / UnmapVertices tight 24B AeroVertex packing", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t1_f07_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F07-02", 1, "F7", "MapClipW / UnmapClipW 3D perspective float stream", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t1_f07_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F07-03", 1, "F7", "3-frame (frameIdx % 3) ring slot isolation", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t1_f07_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F07-04", 1, "F7", "Multi-IView shared UploadRing allocation on one device", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_UPLOAD_RING", "render", ctx)

def _t1_f07_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F07-05", 1, "F7", "RenderMainPass zero mid-pass CopyBuffer barriers", PROBES_DIR / "probe_rhi_rtti.cpp", "F07_RENDER_MAIN_PASS", "visual", ctx)


def _t1_f08_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    req = (
        "shaders/AeroCommon.hlsli",
        "shaders/AeroUber.hlsl",
        "shaders/AeroEffect.hlsl",
        "shaders/AeroPlasmaBrush.hlsl",
    )
    missing = [r for r in req if not (paths.repo_dir / r).is_file() or (paths.repo_dir / r).stat().st_size == 0]
    ok = len(missing) == 0
    return TestResult(
        "T1-F08-01", 1, "F8", "Authoritative HLSL source files in shaders/",
        "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        "All 4 authoritative HLSL files present" if ok else f"Missing/empty HLSL files: {', '.join(missing)}",
        "file_check shaders/*.hlsl*",
    )

def _t1_f08_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T1-F08-02", 1, "F8", "aero-shader-baker.exe CLI --help & discovery", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--help"], timeout=15)
    txt = f"{stdout}\n{stderr}".lower()
    has_targets = all(k in txt for k in ("dxbc", "dxil", "spirv", "msl", "glsl", "wgsl"))
    ok = (rc == 0) and has_targets
    return TestResult("T1-F08-02", 1, "F8", "aero-shader-baker.exe CLI --help & discovery", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}, targets_listed={has_targets}", cmd)

def _t1_f08_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T1-F08-03", 1, "F8", "aero-shader-baker emits all 7 backend shader formats", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    work_dir = out_dir / "work" / "T1-F08-03"
    work_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command(
        [str(baker), "--in", str(paths.repo_dir / "shaders" / "AeroUber.hlsl"), "--out-dir", str(work_dir)],
        timeout=60,
    )
    if rc != 0:
        return TestResult("T1-F08-03", 1, "F8", "aero-shader-baker emits all 7 backend shader formats", "FAIL", (time.perf_counter() - t0) * 1000.0, f"baker rc={rc}: {(stderr or stdout)[:300]}", cmd)
    files = list(work_dir.rglob("*"))
    non_empty = [p.name.lower() for p in files if p.is_file() and p.stat().st_size > 0]
    ok = len(non_empty) >= 7
    return TestResult("T1-F08-03", 1, "F8", "aero-shader-baker emits all 7 backend shader formats", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"emitted={len(non_empty)} files", cmd)

def _t1_f08_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F08-04", 1, "F8", "include/aero/render/BakedShaders.hpp /GR- usage", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t1_f08_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    targets = [
        paths.aero_viewer,
        paths.build_dir / "aerogui_stdlib.dll",
        paths.sample_buttons,
        paths.sample_gallery,
        paths.sample_inventory,
    ]
    checked: List[str] = []
    violations: List[str] = []
    cmds: List[str] = []
    for bin_path in targets:
        ok, deps, info = dumpbin_dependents(bin_path)
        cmds.append(info)
        if not ok:
            return TestResult("T1-F08-05", 1, "F8", "Zero runtime shader compiler DLL imports in core binaries", "FAIL", (time.perf_counter() - t0) * 1000.0, info, info)
        checked.append(bin_path.name)
        bad = find_forbidden_compiler_dlls(deps)
        if bad:
            violations.append(f"{bin_path.name}: {', '.join(bad)}")
    ok = len(violations) == 0
    return TestResult(
        "T1-F08-05", 1, "F8", "Zero runtime shader compiler DLL imports in core binaries",
        "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        f"Checked {len(checked)} binaries ({', '.join(checked)}): zero runtime shader compiler DLLs" if ok else "; ".join(violations),
        cmds[0] if cmds else "",
    )


def _t1_f09_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    hlsl = paths.repo_dir / "shaders" / "AeroPlasmaBrush.hlsl"
    if not baker.is_file() or not hlsl.is_file():
        return TestResult("T1-F09-01", 1, "F9", "aero-shader-baker compiles AeroPlasmaBrush.hlsl to .ashader", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_ARTIFACT: baker={baker.is_file()}, hlsl={hlsl.is_file()}", str(baker))
    work_dir = out_dir / "work" / "T1-F09-01"
    work_dir.mkdir(parents=True, exist_ok=True)
    out_ashader = work_dir / "plasma.ashader"
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--in", str(hlsl), "--entry", "CustomBrushMain", "--out-ashader", str(out_ashader)], timeout=60)
    ok = rc == 0 and out_ashader.is_file() and out_ashader.stat().st_size > 16
    return TestResult("T1-F09-01", 1, "F9", "aero-shader-baker compiles AeroPlasmaBrush.hlsl to .ashader", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}, out_bytes={out_ashader.stat().st_size if out_ashader.is_file() else 0}", cmd)

def _t1_f09_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F09-02", 1, "F9", "RegisterCustomShader & DrawBatch b1 UserParams (<=128B)", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)

def _t1_f09_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T1-F09-03", 1, "F9", "Samples/BrushShaders PlasmaBrush runs via GPU CustomShader", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    return _run_viewer_ppm_parity("T1-F09-03", "F9", "Samples/BrushShaders PlasmaBrush runs via GPU CustomShader", "BrushShaders", "BrushShaders", "--backend=gl", "gpu", 15, 5.0, 3.0, ctx)

def _t1_f09_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult("T1-F09-04", 1, "F9", "PlasmaBrush.Time & PlasmaSeed live GPU animation", "FAIL", (time.perf_counter() - t0) * 1000.0, flag_detail, flag_cmd)
    work_dir = out_dir / "work" / "T1-F09-04"
    work_dir.mkdir(parents=True, exist_ok=True)
    p5 = work_dir / "frame5.ppm"
    p45 = work_dir / "frame45.ppm"
    sdir = str(paths.repo_dir / "Samples" / "BrushShaders")
    rc1, o1, e1, cmd1 = run_cli_command([str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "5", "--width", "1280", "--height", "720", "--out", str(p5), "--dir", sdir], cwd=paths.repo_dir, timeout=60)
    rc2, o2, e2, cmd2 = run_cli_command([str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "45", "--width", "1280", "--height", "720", "--out", str(p45), "--dir", sdir], cwd=paths.repo_dir, timeout=60)
    if rc1 != 0 or rc2 != 0 or not p5.is_file() or not p45.is_file():
        return TestResult("T1-F09-04", 1, "F9", "PlasmaBrush.Time & PlasmaSeed live GPU animation", "FAIL", (time.perf_counter() - t0) * 1000.0, f"viewer failed rc1={rc1} rc2={rc2}: {(e1 or e2 or o1 or o2)[:300]}", cmd1)
    diff = diff_ppm_images(p5, p45)
    ok = diff.changed_pixels > 100
    return TestResult("T1-F09-04", 1, "F9", "PlasmaBrush.Time & PlasmaSeed live GPU animation", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"changed_pixels={diff.changed_pixels}", f"{cmd1} && {cmd2}")

def _t1_f09_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F09-05", 1, "F9", "Native engine PSO/shader handle injection in CustomShaderPackage", PROBES_DIR / "probe_rhi_rtti.cpp", "F09_CUSTOM_SHADER", "render", ctx)


def _t1_f10_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F10-01", 1, "F10", "ColorEncoding.hpp defines all 4 OutputColorEncoding modes", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t1_f10_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F10-02", 1, "F10", "GammaSRGB output matches sRGB baseline", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t1_f10_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F10-03", 1, "F10", "LinearSRGB _SRGB bitmap vs UNORM SDF view split", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t1_f10_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F10-04", 1, "F10", "HdrScRgb (RGBA16F) paperWhiteNits / 80.0f scaling", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)

def _t1_f10_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F10-05", 1, "F10", "HdrPq10 (RGB10A2_UNORM) ST.2084 PQ encoding", PROBES_DIR / "probe_rhi_rtti.cpp", "F10_COLOR_HDR", "render", ctx)


def _t1_f11_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F11-01", 1, "F11", "IView::NeedsOffscreen() accuracy", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)

def _t1_f11_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F11-02", 1, "F11", "Two-stage RenderOffscreen(ctx, &sceneTex) + RenderMainPass", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)

def _t1_f11_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F11-03", 1, "F11", "Standalone IRenderContext uses CopyBackdropRegion", PROBES_DIR / "probe_host_backends.cpp", "F14_HOST_SPLIT", "host", ctx)

def _t1_f11_04(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity("T1-F11-04", "F11", "Samples/BackgroundBlur GPU parity vs golden baseline", "BackgroundBlur", "BackgroundBlur", "--backend=d3d11", "gpu", 15, 5.0, 3.0, ctx)

def _t1_f11_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F11-05", 1, "F11", "BlurEffect, DropShadowEffect, VisualBrush in RenderOffscreen", PROBES_DIR / "probe_rhi_rtti.cpp", "F11_OFFSCREEN_BLUR", "visual", ctx)


def _t1_f12_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F12-01", 1, "F12", "AeroGUI::RhiGL (GlRenderDevice) /GR- & IRenderDevice", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t1_f12_02(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity("T1-F12-02", "F12", "aero-viewer --backend gl Buttons golden-frame parity", "Buttons", "Buttons", "--backend=gl", "gpu", 1100, 4.0, 2.5, ctx)

def _t1_f12_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F12-03", 1, "F12", "GlRenderDevice saveAndRestoreState = true preservation", PROBES_DIR / "probe_host_backends.cpp", "F12_RHI_GL", "rhi_gl", ctx)

def _t1_f12_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    ok, detail = _check_rhi_files_and_cmake_guard(
        "T1-F12-04", "F12", "AeroGUI::RhiWebGL2 target & if(EMSCRIPTEN) CMake guard",
        ("include/aero/render/rhi/WebGl2RenderDevice.hpp", "src/render/rhi/WebGl2RenderDevice.cpp"),
        ("RhiWebGL2", "EMSCRIPTEN"),
        ctx,
    )
    return TestResult("T1-F12-04", 1, "F12", "AeroGUI::RhiWebGL2 target & if(EMSCRIPTEN) CMake guard", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, detail, "check WebGl2RenderDevice + CMakeLists.txt")

def _t1_f12_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    caps: Dict[str, Any] = ctx["caps"]
    files_ok, files_detail = _check_rhi_files_and_cmake_guard(
        "T1-F12-05", "F12", "WebGL2 (--backend webgl2 / Emscripten build) execution",
        ("include/aero/render/rhi/WebGl2RenderDevice.hpp", "src/render/rhi/WebGl2RenderDevice.cpp"),
        ("RhiWebGL2", "EMSCRIPTEN"),
        ctx,
    )
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not files_ok or not has_flag:
        reason = files_detail if not files_ok else flag_detail
        return TestResult("T1-F12-05", 1, "F12", "WebGL2 (--backend webgl2 / Emscripten build) execution", "FAIL", (time.perf_counter() - t0) * 1000.0, f"M3 WebGL2 implementation incomplete: {reason}", flag_cmd)
    if not caps.get("emsdk", False):
        return TestResult("T1-F12-05", 1, "F12", "WebGL2 (--backend webgl2 / Emscripten build) execution", "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0, "M3 WebGL2 files + --backend verified; emsdk not installed on host", flag_cmd)
    return TestResult("T1-F12-05", 1, "F12", "WebGL2 (--backend webgl2 / Emscripten build) execution", "FAIL", (time.perf_counter() - t0) * 1000.0, "emsdk detected; Wasm build check pending", flag_cmd)


def _t1_f13_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F13-01", 1, "F13", "Windowless aero::IView compiles under /GR- without OS HWND", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t1_f13_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F13-02", 1, "F13", "3 simultaneous IViews share 1 IRenderDevice + UIResourceStore", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t1_f13_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F13-03", 1, "F13", "Diegetic 3D IView renders into offscreen RenderTargetHandle", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t1_f13_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F13-04", 1, "F13", "IView dynamic resize & DPI scale update", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)

def _t1_f13_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F13-05", 1, "F13", "Suspended/hidden IView gating alongside active IView", PROBES_DIR / "probe_visual_input.cpp", "F13_IVIEW", "visual", ctx)


def _t1_f14_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F14-01", 1, "F14", "IDisplaySurface + IRenderContext headers & factories /GR-", PROBES_DIR / "probe_host_backends.cpp", "F14_HOST_SPLIT", "host", ctx)

def _t1_f14_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F14-02", 1, "F14", "HeadlessDisplay + IRenderContext full lifecycle", PROBES_DIR / "probe_host_backends.cpp", "F14_HOST_SPLIT", "host", ctx)

def _t1_f14_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    ok1, d1, c1 = cli_supports_flag(paths.aero_viewer, "--backend")
    ok2, d2, c2 = cli_supports_flag(paths.sample_buttons, "--backend")
    ok = ok1 and ok2
    return TestResult("T1-F14-03", 1, "F14", "aero-viewer & aero_sample_buttons --help list --backend", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"{d1}; {d2}", f"{c1} && {c2}")

def _t1_f14_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    ok_flag, d_flag, cmd_flag = cli_supports_flag(paths.sample_buttons, "--backend")
    if not ok_flag:
        return TestResult("T1-F14-04", 1, "F14", "aero_sample_buttons.exe --backend sw|gl|d3d11 PPM emission", "FAIL", (time.perf_counter() - t0) * 1000.0, d_flag, cmd_flag)
    work_dir = out_dir / "work" / "T1-F14-04"
    work_dir.mkdir(parents=True, exist_ok=True)
    for b in ("sw", "gl", "d3d11"):
        ppm = work_dir / f"buttons_{b}.ppm"
        rc, stdout, stderr, cmd = run_cli_command([str(paths.sample_buttons), "--backend", b, "--frames", "5", "--out", str(ppm)], cwd=paths.sample_buttons.parent, timeout=60)
        if rc != 0 or not ppm.is_file():
            return TestResult("T1-F14-04", 1, "F14", "aero_sample_buttons.exe --backend sw|gl|d3d11 PPM emission", "FAIL", (time.perf_counter() - t0) * 1000.0, f"backend={b} failed rc={rc}: {(stderr or stdout)[:250]}", cmd)
        img = parse_ppm_p6(ppm)
        if img.non_blank_pct <= 1.0:
            return TestResult("T1-F14-04", 1, "F14", "aero_sample_buttons.exe --backend sw|gl|d3d11 PPM emission", "FAIL", (time.perf_counter() - t0) * 1000.0, f"backend={b} blank PPM", cmd)
    return TestResult("T1-F14-04", 1, "F14", "aero_sample_buttons.exe --backend sw|gl|d3d11 PPM emission", "PASS", (time.perf_counter() - t0) * 1000.0, "sw, gl, d3d11 all emitted valid non-blank PPMs", cmd_flag)

def _t1_f14_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    ok_flag, d_flag, cmd_flag = cli_supports_flag(paths.aero_viewer, "--backend")
    if not ok_flag:
        return TestResult("T1-F14-05", 1, "F14", "aero-viewer --backend auto selects D3D11 on Windows", "FAIL", (time.perf_counter() - t0) * 1000.0, d_flag, cmd_flag)
    work_dir = out_dir / "work" / "T1-F14-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "auto.ppm"
    rc, stdout, stderr, cmd = run_cli_command(
        [str(paths.aero_viewer), "--backend", "auto", "--profile-startup", "--no-cache", "--frames", "3", "--dir", str(paths.repo_dir / "Samples" / "HelloWorld"), "--out", str(ppm)],
        cwd=paths.repo_dir,
        timeout=60,
    )
    txt = f"{stdout}\n{stderr}"
    ok = rc == 0 and ppm.is_file() and ("d3d11" in txt.lower())
    return TestResult("T1-F14-05", 1, "F14", "aero-viewer --backend auto selects D3D11 on Windows", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}, d3d11_selected={'d3d11' in txt.lower()}", cmd)


def _t1_f15_01(ctx: Dict[str, Any]) -> TestResult:
    res = _probe_result("T1-F15-01", 1, "F15", "AeroGUI::RhiD3D11 /GR- & zero d3dcompiler runtime import", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)
    if res.status != "PASS":
        return res
    exe = ctx["out_dir"] / "probes" / "F15_RHI_D3D11" / "probe_F15_RHI_D3D11.exe"
    ok, deps, _ = dumpbin_dependents(exe)
    bad = find_forbidden_compiler_dlls(deps) if ok else ["dumpbin failed"]
    if bad:
        res.status = "FAIL"
        res.detail = f"Forbidden DLL dependency: {', '.join(bad)}"
    return res

def _t1_f15_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F15-02", 1, "F15", "D3D11RenderDevice renders 9 primitives with baked DXBC", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t1_f15_03(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity("T1-F15-03", "F15", "D3D11RenderContext Flip SwapChain & Buttons parity", "Buttons", "Buttons", "--backend=d3d11", "gpu", 1100, 4.0, 2.5, ctx)

def _t1_f15_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F15-04", 1, "F15", "D3D11RenderDevice saveAndRestoreState = true", PROBES_DIR / "probe_host_backends.cpp", "F15_RHI_D3D11", "rhi_d3d11", ctx)

def _t1_f15_05(ctx: Dict[str, Any]) -> TestResult:
    r1 = _run_viewer_ppm_parity("T1-F15-05", "F15", "D3D11 renders BackgroundBlur & BrushShaders", "BackgroundBlur", "BackgroundBlur", "--backend=d3d11", "gpu", 15, 5.0, 3.0, ctx)
    if r1.status != "PASS":
        return r1
    r2 = _run_viewer_ppm_parity("T1-F15-05", "F15", "D3D11 renders BackgroundBlur & BrushShaders", "BrushShaders", "BrushShaders", "--backend=d3d11", "gpu", 15, 5.0, 3.0, ctx)
    r2.detail = f"BackgroundBlur: {r1.detail} | BrushShaders: {r2.detail}"
    r2.command = f"{r1.command} && {r2.command}"
    return r2


def _t1_f16_01(ctx: Dict[str, Any]) -> TestResult:
    res = _probe_result("T1-F16-01", 1, "F16", "AeroGUI::RhiD3D12 /GR- & zero dxcompiler runtime import", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)
    if res.status != "PASS":
        return res
    exe = ctx["out_dir"] / "probes" / "F16_RHI_D3D12" / "probe_F16_RHI_D3D12.exe"
    ok, deps, _ = dumpbin_dependents(exe)
    bad = find_forbidden_compiler_dlls(deps) if ok else ["dumpbin failed"]
    if bad:
        res.status = "FAIL"
        res.detail = f"Forbidden DLL dependency: {', '.join(bad)}"
    return res

def _t1_f16_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F16-02", 1, "F16", "D3D12RenderDevice DXIL, 3-frame fence, UPLOAD ring, PSO cache", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t1_f16_03(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity("T1-F16-03", "F16", "aero-viewer --backend d3d12 Buttons golden-frame parity", "Buttons", "Buttons", "--backend=d3d12", "gpu", 1100, 4.0, 2.5, ctx)

def _t1_f16_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F16-04", 1, "F16", "External ID3D12GraphicsCommandList* + external descriptor heap", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)

def _t1_f16_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F16-05", 1, "F16", "D3D12 Debug Layer clean BackgroundBlur + Menu3D", PROBES_DIR / "probe_host_backends.cpp", "F16_RHI_D3D12", "rhi_d3d12", ctx)


def _t1_f17_01(ctx: Dict[str, Any]) -> TestResult:
    res = _probe_result("T1-F17-01", 1, "F17", "AeroGUI::RhiVulkan builds without VULKAN_SDK & dynamic load", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)
    if res.status != "PASS":
        return res
    exe = ctx["out_dir"] / "probes" / "F17_RHI_VK" / "probe_F17_RHI_VK.exe"
    ok, deps, _ = dumpbin_dependents(exe)
    if ok and any(d.lower() == "vulkan-1.dll" for d in deps):
        res.status = "FAIL"
        res.detail = "vulkan-1.dll must be dynamically loaded, not statically imported"
    return res

def _t1_f17_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F17-02", 1, "F17", "VulkanRenderDevice VK_KHR_dynamic_rendering + SPIR-V", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t1_f17_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F17-03", 1, "F17", "VulkanRenderDevice legacy VkRenderPass path parity", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)

def _t1_f17_04(ctx: Dict[str, Any]) -> TestResult:
    return _run_viewer_ppm_parity("T1-F17-04", "F17", "aero-viewer --backend vk Buttons golden-frame parity", "Buttons", "Buttons", "--backend=vk", "gpu", 1100, 4.0, 2.5, ctx)

def _t1_f17_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F17-05", 1, "F17", "External VkCommandBuffer + external descriptor callback", PROBES_DIR / "probe_host_backends.cpp", "F17_RHI_VK", "rhi_vk", ctx)


def _t1_f18_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    ok, detail = _check_rhi_files_and_cmake_guard(
        "T1-F18-01", "F18", "AeroGUI::RhiMetal source & CMake if(APPLE) guard",
        ("include/aero/render/rhi/MetalRenderDevice.hpp", "src/render/rhi/MetalRenderDevice.mm"),
        ("RhiMetal", "APPLE"),
        ctx,
    )
    return TestResult("T1-F18-01", 1, "F18", "AeroGUI::RhiMetal source & CMake if(APPLE) guard", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, detail, "check MetalRenderDevice + CMakeLists.txt")

def _t1_f18_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    ok, detail = _check_rhi_files_and_cmake_guard(
        "T1-F18-02", "F18", "AeroGUI::RhiWebGPU source & CMake SDK/Emscripten guard",
        ("include/aero/render/rhi/WebGpuRenderDevice.hpp", "src/render/rhi/WebGpuRenderDevice.cpp"),
        ("RhiWebGPU",),
        ctx,
    )
    return TestResult("T1-F18-02", 1, "F18", "AeroGUI::RhiWebGPU source & CMake SDK/Emscripten guard", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, detail, "check WebGpuRenderDevice + CMakeLists.txt")

def _t1_f18_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    caps: Dict[str, Any] = ctx["caps"]
    files_ok, files_detail = _check_rhi_files_and_cmake_guard(
        "T1-F18-03", "F18", "MetalRenderDevice (--backend mtl) runtime execution",
        ("include/aero/render/rhi/MetalRenderDevice.hpp", "src/render/rhi/MetalRenderDevice.mm"),
        ("RhiMetal", "APPLE"),
        ctx,
    )
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not files_ok or not has_flag:
        reason = files_detail if not files_ok else flag_detail
        return TestResult("T1-F18-03", 1, "F18", "MetalRenderDevice (--backend mtl) runtime execution", "FAIL", (time.perf_counter() - t0) * 1000.0, f"M5 Metal implementation incomplete: {reason}", flag_cmd)
    if not caps.get("is_apple", False):
        return TestResult("T1-F18-03", 1, "F18", "MetalRenderDevice (--backend mtl) runtime execution", "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0, "M5 Metal files + --backend verified; non-Apple host OS", flag_cmd)
    return _probe_result("T1-F18-03", 1, "F18", "MetalRenderDevice (--backend mtl) runtime execution", PROBES_DIR / "probe_host_backends.cpp", "F18_RHI_METAL_WGPU", "rhi_wgpu", ctx)

def _t1_f18_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    caps: Dict[str, Any] = ctx["caps"]
    files_ok, files_detail = _check_rhi_files_and_cmake_guard(
        "T1-F18-04", "F18", "WebGpuRenderDevice (--backend wgpu) runtime execution",
        ("include/aero/render/rhi/WebGpuRenderDevice.hpp", "src/render/rhi/WebGpuRenderDevice.cpp"),
        ("RhiWebGPU",),
        ctx,
    )
    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not files_ok or not has_flag:
        reason = files_detail if not files_ok else flag_detail
        return TestResult("T1-F18-04", 1, "F18", "WebGpuRenderDevice (--backend wgpu) runtime execution", "FAIL", (time.perf_counter() - t0) * 1000.0, f"M5 WebGPU implementation incomplete: {reason}", flag_cmd)
    if not caps.get("webgpu_sdk", False) and not caps.get("emsdk", False):
        return TestResult("T1-F18-04", 1, "F18", "WebGpuRenderDevice (--backend wgpu) runtime execution", "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0, "M5 WebGPU files + --backend verified; webgpu.h/Dawn/emsdk not installed on host", flag_cmd)
    return _probe_result("T1-F18-04", 1, "F18", "WebGpuRenderDevice (--backend wgpu) runtime execution", PROBES_DIR / "probe_host_backends.cpp", "F18_RHI_METAL_WGPU", "rhi_wgpu", ctx)

def _t1_f18_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    baker = paths.aero_shader_baker
    if not baker.is_file():
        return TestResult("T1-F18-05", 1, "F18", "Pre-baked MSL & WGSL shaders from aero-shader-baker", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M2_BINARY: {baker}", str(baker))
    work_dir = out_dir / "work" / "T1-F18-05"
    work_dir.mkdir(parents=True, exist_ok=True)
    rc, stdout, stderr, cmd = run_cli_command([str(baker), "--in", str(paths.repo_dir / "shaders" / "AeroUber.hlsl"), "--targets", "msl,wgsl", "--out-dir", str(work_dir)], timeout=60)
    if rc != 0:
        return TestResult("T1-F18-05", 1, "F18", "Pre-baked MSL & WGSL shaders from aero-shader-baker", "FAIL", (time.perf_counter() - t0) * 1000.0, f"baker rc={rc}: {(stderr or stdout)[:300]}", cmd)
    msl = [p for p in work_dir.rglob("*") if p.is_file() and ("msl" in p.name.lower() or p.suffix.lower() == ".metal")]
    wgsl = [p for p in work_dir.rglob("*") if p.is_file() and ("wgsl" in p.name.lower() or p.suffix.lower() == ".wgsl")]
    ok = bool(msl and wgsl)
    return TestResult("T1-F18-05", 1, "F18", "Pre-baked MSL & WGSL shaders from aero-shader-baker", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"msl_count={len(msl)}, wgsl_count={len(wgsl)}", cmd)


def _t1_f19_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F19-01", 1, "F19", "Synchronous InputDispatchResult { consumed, cursor }", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t1_f19_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F19-02", 1, "F19", "WantsMouseCapture() & HasTextInputFocus() queries", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t1_f19_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F19-03", 1, "F19", "GamepadButton, 2D XYFocus & right-stick ScrollViewer", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t1_f19_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F19-04", 1, "F19", "Multi-touch pointerId (0 and 1) independent capture", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)

def _t1_f19_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F19-05", 1, "F19", "IView::InjectWorldRayUv(u, v, ...) diegetic UI click", PROBES_DIR / "probe_visual_input.cpp", "F19_INPUT_ROUTER", "visual", ctx)


def _t1_f20_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F20-01", 1, "F20", "Pure C99 compilation of include/aero/c_api.h", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)

def _t1_f20_02(ctx: Dict[str, Any]) -> TestResult:
    res = _probe_result("T1-F20-02", 1, "F20", "aero_* symbol prefix & extern \"C\" opaque handles", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)
    if res.status != "PASS":
        return res
    c_api_lib = ctx["paths"].build_dir / "aerogui_c_api.lib"
    ok, syms, _ = dumpbin_symbols(c_api_lib, ("aero_",))
    if not ok or not syms:
        res.status = "FAIL"
        res.detail = f"No aero_* symbols found in {c_api_lib}"
    return res

def _t1_f20_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F20-03", 1, "F20", "Full C99 device + IView create/update/render/destroy", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)

def _t1_f20_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F20-04", 1, "F20", "UiDataBus typed slot struct push & UI event callback", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_UIDATABUS", "c_api", ctx)

def _t1_f20_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F20-05", 1, "F20", "C99 input injection synchronous consumed return", PROBES_DIR / "probe_c_api.c", "F20_C99", "c_api", ctx, is_c99=True)


def _t1_f21_01(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F21-01", 1, "F21", "GamePackBridge /GR- (simHeap, uiHeap) & readCrossHeapFieldFast", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t1_f21_02(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F21-02", 1, "F21", "[SimCommand] -> GameplayHost::publish/enqueueDirect tick dispatch", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t1_f21_03(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F21-03", 1, "F21", "Track-B 100-entity ECS zero-alloc fast path (FlushTrackB)", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t1_f21_04(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F21-04", 1, "F21", "ResourceRegistry / AssetGuid, AbiContractManifest & hotReload", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)

def _t1_f21_05(ctx: Dict[str, Any]) -> TestResult:
    return _probe_result("T1-F21-05", 1, "F21", "GamePack captureRollbackFrame().frameHash 100% invariance", PROBES_DIR / "probe_gamepack_bridge.cpp", "F21_BRIDGE", "gamepack", ctx)


def _t1_f22_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T1-F22-01", 1, "F22", "Samples/GameEngineIntegration builds & runs headless/3D backend", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    work_dir = out_dir / "work" / "T1-F22-01"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "sandbox.ppm"
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--headless", "--backend", "d3d11", "--frames", "10", "--out", str(ppm)], cwd=exe.parent, timeout=60)
    ok = rc == 0 and ppm.is_file() and parse_ppm_p6(ppm).non_blank_pct > 1.0
    return TestResult("T1-F22-01", 1, "F22", "Samples/GameEngineIntegration builds & runs headless/3D backend", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)

def _t1_f22_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T1-F22-02", 1, "F22", "Sandbox main-pass HUD + GPU BackdropBlur pause menu", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    work_dir = out_dir / "work" / "T1-F22-02"
    work_dir.mkdir(parents=True, exist_ok=True)
    ppm = work_dir / "pause_blur.ppm"
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--test-pause-blur", "--backend", "d3d11", "--out", str(ppm)], cwd=exe.parent, timeout=60)
    ok = rc == 0 and ppm.is_file() and parse_ppm_p6(ppm).non_blank_pct > 1.0
    return TestResult("T1-F22-02", 1, "F22", "Sandbox main-pass HUD + GPU BackdropBlur pause menu", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)

def _t1_f22_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T1-F22-03", 1, "F22", "Sandbox 100+ Track-B world-projected entity markers", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--test-trackb", "--frames", "30"], cwd=exe.parent, timeout=60)
    ok = rc == 0
    return TestResult("T1-F22-03", 1, "F22", "Sandbox 100+ Track-B world-projected entity markers", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)

def _t1_f22_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult("T1-F22-04", 1, "F22", "Sandbox 3D diegetic RT screen (InjectWorldRayUv) + XYFocus", "FAIL", (time.perf_counter() - t0) * 1000.0, f"MISSING_M6_BINARY: {exe}", str(exe))
    rc, stdout, stderr, cmd = run_cli_command([str(exe), "--test-diegetic-gamepad"], cwd=exe.parent, timeout=60)
    ok = rc == 0
    return TestResult("T1-F22-04", 1, "F22", "Sandbox 3D diegetic RT screen (InjectWorldRayUv) + XYFocus", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, f"rc={rc}: {(stderr or stdout)[:250]}", cmd)

def _t1_f22_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    manifest: Dict[str, Any] = ctx["manifest"]
    git_ok, git_detail = check_git_dirty_preserved(paths.repo_dir, manifest)
    prefix_hits = scan_namespace_aero_prefix_violations(paths.repo_dir / "include" / "aero")
    ok = git_ok and len(prefix_hits) == 0
    detail = git_detail if ok else (git_detail if not git_ok else f"Redundant Aero* prefix in namespace aero: {'; '.join(prefix_hits[:3])}")
    return TestResult("T1-F22-05", 1, "F22", "Workspace dirty-file preservation & Realscript-Gamepack clean tree", "PASS" if ok else "FAIL", (time.perf_counter() - t0) * 1000.0, detail, "git status + namespace aero header audit")


def get_tests() -> List[TestCase]:
    return [
        TestCase("T1-F01-01", 1, "F1", "IAllocator custom alloc/realloc/free alignment", _t1_f01_01),
        TestCase("T1-F01-02", 1, "F1", "IStreamProvider custom URI read & default fallback", _t1_f01_02),
        TestCase("T1-F01-03", 1, "F1", "IFontProvider family/weight stream & fallback", _t1_f01_03),
        TestCase("T1-F01-04", 1, "F1", "IAudioProvider PlaySoundAction event routing", _t1_f01_04),
        TestCase("T1-F01-05", 1, "F1", "AeroGUI::Foundation C++17 /GR- & unprefixed aero ABI", _t1_f01_05),

        TestCase("T1-F02-01", 1, "F2", "SoftwareRenderDevice lifecycle & Kind()", _t1_f02_01, backends=("sw",)),
        TestCase("T1-F02-02", 1, "F2", "All 9 AeroPrimType primitives via SoftwareRenderDevice", _t1_f02_02, backends=("sw",)),
        TestCase("T1-F02-03", 1, "F2", "ITextureProvider pass-through & Skyline atlas fallback", _t1_f02_03),
        TestCase("T1-F02-04", 1, "F2", "CreateTexture, UpdateTextureRegion, CreateRenderTarget", _t1_f02_04),
        TestCase("T1-F02-05", 1, "F2", "aero-viewer --headless Buttons baseline parity", _t1_f02_05, backends=("sw",)),

        TestCase("T1-F03-01", 1, "F3", "SoftwareRenderDevice::Caps() top-left texture origin", _t1_f03_01, backends=("sw",)),
        TestCase("T1-F03-02", 1, "F3", "GlRenderDevice::Caps() NDC Z [-1,1] & bottom-left origin", _t1_f03_02, backends=("gl",)),
        TestCase("T1-F03-03", 1, "F3", "D3D11/D3D12 Caps() NDC [0,1] & top-left origin", _t1_f03_03, backends=("d3d11", "d3d12")),
        TestCase("T1-F03-04", 1, "F3", "VulkanRenderDevice::Caps() NDC & origin semantics", _t1_f03_04, backends=("vk",)),
        TestCase("T1-F03-05", 1, "F3", "Asymmetric sample orientation parity (sw vs gl)", _t1_f03_05, backends=("sw", "gl")),

        TestCase("T1-F04-01", 1, "F4", "BackendKind, NativeCommandContext, NativeTextureHandle ABI", _t1_f04_01),
        TestCase("T1-F04-02", 1, "F4", "64-bit primary & descriptor high-bit preservation", _t1_f04_02),
        TestCase("T1-F04-03", 1, "F4", "ImageAtlas 64-bit NativeTextureHandle migration", _t1_f04_03),
        TestCase("T1-F04-04", 1, "F4", "IRenderDevice::WrapExternalTexture round-trip", _t1_f04_04),
        TestCase("T1-F04-05", 1, "F4", "NativeCommandContext frameInFlight & extraContext routing", _t1_f04_05),

        TestCase("T1-F05-01", 1, "F5", "RGBA8_UNORM & RGBA8_SRGB texture creation & upload", _t1_f05_01),
        TestCase("T1-F05-02", 1, "F5", "R8_UNORM linear single-channel SDF/mask texture", _t1_f05_02),
        TestCase("T1-F05-03", 1, "F5", "HDR RGBA16F & RGB10A2_UNORM RT/texture creation", _t1_f05_03),
        TestCase("T1-F05-04", 1, "F5", "Hardware-compressed BC1-BC7 pass-through", _t1_f05_04),
        TestCase("T1-F05-05", 1, "F5", "ASTC format descriptor & capability query", _t1_f05_05),

        TestCase("T1-F06-01", 1, "F6", "RenderFramePacket built at end of IView::Update(dt)", _t1_f06_01),
        TestCase("T1-F06-02", 1, "F6", "OffscreenPassNode graph extraction for effects", _t1_f06_02),
        TestCase("T1-F06-03", 1, "F6", "Zero script-heap ObjectRef / mutable VisualWorld pointers", _t1_f06_03),
        TestCase("T1-F06-04", 1, "F6", "Dual-thread Game/Render concurrent RenderFramePacket", _t1_f06_04),
        TestCase("T1-F06-05", 1, "F6", "Cross-page identical-state draw batch merging", _t1_f06_05),

        TestCase("T1-F07-01", 1, "F7", "MapVertices / UnmapVertices tight 24B AeroVertex packing", _t1_f07_01),
        TestCase("T1-F07-02", 1, "F7", "MapClipW / UnmapClipW 3D perspective float stream", _t1_f07_02),
        TestCase("T1-F07-03", 1, "F7", "3-frame (frameIdx % 3) ring slot isolation", _t1_f07_03),
        TestCase("T1-F07-04", 1, "F7", "Multi-IView shared UploadRing allocation on one device", _t1_f07_04),
        TestCase("T1-F07-05", 1, "F7", "RenderMainPass zero mid-pass CopyBuffer barriers", _t1_f07_05),

        TestCase("T1-F08-01", 1, "F8", "Authoritative HLSL source files in shaders/", _t1_f08_01),
        TestCase("T1-F08-02", 1, "F8", "aero-shader-baker.exe CLI --help & discovery", _t1_f08_02),
        TestCase("T1-F08-03", 1, "F8", "aero-shader-baker emits all 7 backend shader formats", _t1_f08_03),
        TestCase("T1-F08-04", 1, "F8", "include/aero/render/BakedShaders.hpp /GR- usage", _t1_f08_04),
        TestCase("T1-F08-05", 1, "F8", "Zero runtime shader compiler DLL imports in core binaries", _t1_f08_05),

        TestCase("T1-F09-01", 1, "F9", "aero-shader-baker compiles AeroPlasmaBrush.hlsl to .ashader", _t1_f09_01),
        TestCase("T1-F09-02", 1, "F9", "RegisterCustomShader & DrawBatch b1 UserParams (<=128B)", _t1_f09_02),
        TestCase("T1-F09-03", 1, "F9", "Samples/BrushShaders PlasmaBrush runs via GPU CustomShader", _t1_f09_03, backends=("gl",)),
        TestCase("T1-F09-04", 1, "F9", "PlasmaBrush.Time & PlasmaSeed live GPU animation", _t1_f09_04, backends=("d3d11",)),
        TestCase("T1-F09-05", 1, "F9", "Native engine PSO/shader handle injection in CustomShaderPackage", _t1_f09_05),

        TestCase("T1-F10-01", 1, "F10", "ColorEncoding.hpp defines all 4 OutputColorEncoding modes", _t1_f10_01),
        TestCase("T1-F10-02", 1, "F10", "GammaSRGB output matches sRGB baseline", _t1_f10_02),
        TestCase("T1-F10-03", 1, "F10", "LinearSRGB _SRGB bitmap vs UNORM SDF view split", _t1_f10_03),
        TestCase("T1-F10-04", 1, "F10", "HdrScRgb (RGBA16F) paperWhiteNits / 80.0f scaling", _t1_f10_04),
        TestCase("T1-F10-05", 1, "F10", "HdrPq10 (RGB10A2_UNORM) ST.2084 PQ encoding", _t1_f10_05),

        TestCase("T1-F11-01", 1, "F11", "IView::NeedsOffscreen() accuracy", _t1_f11_01),
        TestCase("T1-F11-02", 1, "F11", "Two-stage RenderOffscreen(ctx, &sceneTex) + RenderMainPass", _t1_f11_02),
        TestCase("T1-F11-03", 1, "F11", "Standalone IRenderContext uses CopyBackdropRegion", _t1_f11_03),
        TestCase("T1-F11-04", 1, "F11", "Samples/BackgroundBlur GPU parity vs golden baseline", _t1_f11_04, backends=("d3d11",)),
        TestCase("T1-F11-05", 1, "F11", "BlurEffect, DropShadowEffect, VisualBrush in RenderOffscreen", _t1_f11_05),

        TestCase("T1-F12-01", 1, "F12", "AeroGUI::RhiGL (GlRenderDevice) /GR- & IRenderDevice", _t1_f12_01, backends=("gl",)),
        TestCase("T1-F12-02", 1, "F12", "aero-viewer --backend gl Buttons golden-frame parity", _t1_f12_02, backends=("gl",)),
        TestCase("T1-F12-03", 1, "F12", "GlRenderDevice saveAndRestoreState = true preservation", _t1_f12_03, backends=("gl",)),
        TestCase("T1-F12-04", 1, "F12", "AeroGUI::RhiWebGL2 target & if(EMSCRIPTEN) CMake guard", _t1_f12_04, backends=("webgl2",)),
        TestCase("T1-F12-05", 1, "F12", "WebGL2 (--backend webgl2 / Emscripten build) execution", _t1_f12_05, backends=("webgl2",)),

        TestCase("T1-F13-01", 1, "F13", "Windowless aero::IView compiles under /GR- without OS HWND", _t1_f13_01),
        TestCase("T1-F13-02", 1, "F13", "3 simultaneous IViews share 1 IRenderDevice + UIResourceStore", _t1_f13_02),
        TestCase("T1-F13-03", 1, "F13", "Diegetic 3D IView renders into offscreen RenderTargetHandle", _t1_f13_03),
        TestCase("T1-F13-04", 1, "F13", "IView dynamic resize & DPI scale update", _t1_f13_04),
        TestCase("T1-F13-05", 1, "F13", "Suspended/hidden IView gating alongside active IView", _t1_f13_05),

        TestCase("T1-F14-01", 1, "F14", "IDisplaySurface + IRenderContext headers & factories /GR-", _t1_f14_01),
        TestCase("T1-F14-02", 1, "F14", "HeadlessDisplay + IRenderContext full lifecycle", _t1_f14_02),
        TestCase("T1-F14-03", 1, "F14", "aero-viewer & aero_sample_buttons --help list --backend", _t1_f14_03),
        TestCase("T1-F14-04", 1, "F14", "aero_sample_buttons.exe --backend sw|gl|d3d11 PPM emission", _t1_f14_04, backends=("sw", "gl", "d3d11")),
        TestCase("T1-F14-05", 1, "F14", "aero-viewer --backend auto selects D3D11 on Windows", _t1_f14_05, backends=("d3d11",)),

        TestCase("T1-F15-01", 1, "F15", "AeroGUI::RhiD3D11 /GR- & zero d3dcompiler runtime import", _t1_f15_01, backends=("d3d11",)),
        TestCase("T1-F15-02", 1, "F15", "D3D11RenderDevice renders 9 primitives with baked DXBC", _t1_f15_02, backends=("d3d11",)),
        TestCase("T1-F15-03", 1, "F15", "D3D11RenderContext Flip SwapChain & Buttons parity", _t1_f15_03, backends=("d3d11",)),
        TestCase("T1-F15-04", 1, "F15", "D3D11RenderDevice saveAndRestoreState = true", _t1_f15_04, backends=("d3d11",)),
        TestCase("T1-F15-05", 1, "F15", "D3D11 renders BackgroundBlur & BrushShaders", _t1_f15_05, backends=("d3d11",)),

        TestCase("T1-F16-01", 1, "F16", "AeroGUI::RhiD3D12 /GR- & zero dxcompiler runtime import", _t1_f16_01, backends=("d3d12",)),
        TestCase("T1-F16-02", 1, "F16", "D3D12RenderDevice DXIL, 3-frame fence, UPLOAD ring, PSO cache", _t1_f16_02, backends=("d3d12",)),
        TestCase("T1-F16-03", 1, "F16", "aero-viewer --backend d3d12 Buttons golden-frame parity", _t1_f16_03, backends=("d3d12",)),
        TestCase("T1-F16-04", 1, "F16", "External ID3D12GraphicsCommandList* + external descriptor heap", _t1_f16_04, backends=("d3d12",)),
        TestCase("T1-F16-05", 1, "F16", "D3D12 Debug Layer clean BackgroundBlur + Menu3D", _t1_f16_05, backends=("d3d12",)),

        TestCase("T1-F17-01", 1, "F17", "AeroGUI::RhiVulkan builds without VULKAN_SDK & dynamic load", _t1_f17_01, backends=("vk",)),
        TestCase("T1-F17-02", 1, "F17", "VulkanRenderDevice VK_KHR_dynamic_rendering + SPIR-V", _t1_f17_02, backends=("vk",)),
        TestCase("T1-F17-03", 1, "F17", "VulkanRenderDevice legacy VkRenderPass path parity", _t1_f17_03, backends=("vk",)),
        TestCase("T1-F17-04", 1, "F17", "aero-viewer --backend vk Buttons golden-frame parity", _t1_f17_04, backends=("vk",)),
        TestCase("T1-F17-05", 1, "F17", "External VkCommandBuffer + external descriptor callback", _t1_f17_05, backends=("vk",)),

        TestCase("T1-F18-01", 1, "F18", "AeroGUI::RhiMetal source & CMake if(APPLE) guard", _t1_f18_01, backends=("mtl",)),
        TestCase("T1-F18-02", 1, "F18", "AeroGUI::RhiWebGPU source & CMake SDK/Emscripten guard", _t1_f18_02, backends=("wgpu",)),
        TestCase("T1-F18-03", 1, "F18", "MetalRenderDevice (--backend mtl) runtime execution", _t1_f18_03, backends=("mtl",)),
        TestCase("T1-F18-04", 1, "F18", "WebGpuRenderDevice (--backend wgpu) runtime execution", _t1_f18_04, backends=("wgpu",)),
        TestCase("T1-F18-05", 1, "F18", "Pre-baked MSL & WGSL shaders from aero-shader-baker", _t1_f18_05),

        TestCase("T1-F19-01", 1, "F19", "Synchronous InputDispatchResult { consumed, cursor }", _t1_f19_01),
        TestCase("T1-F19-02", 1, "F19", "WantsMouseCapture() & HasTextInputFocus() queries", _t1_f19_02),
        TestCase("T1-F19-03", 1, "F19", "GamepadButton, 2D XYFocus & right-stick ScrollViewer", _t1_f19_03),
        TestCase("T1-F19-04", 1, "F19", "Multi-touch pointerId (0 and 1) independent capture", _t1_f19_04),
        TestCase("T1-F19-05", 1, "F19", "IView::InjectWorldRayUv(u, v, ...) diegetic UI click", _t1_f19_05),

        TestCase("T1-F20-01", 1, "F20", "Pure C99 compilation of include/aero/c_api.h", _t1_f20_01),
        TestCase("T1-F20-02", 1, "F20", "aero_* symbol prefix & extern \"C\" opaque handles", _t1_f20_02),
        TestCase("T1-F20-03", 1, "F20", "Full C99 device + IView create/update/render/destroy", _t1_f20_03),
        TestCase("T1-F20-04", 1, "F20", "UiDataBus typed slot struct push & UI event callback", _t1_f20_04),
        TestCase("T1-F20-05", 1, "F20", "C99 input injection synchronous consumed return", _t1_f20_05),

        TestCase("T1-F21-01", 1, "F21", "GamePackBridge /GR- (simHeap, uiHeap) & readCrossHeapFieldFast", _t1_f21_01),
        TestCase("T1-F21-02", 1, "F21", "[SimCommand] -> GameplayHost::publish/enqueueDirect tick dispatch", _t1_f21_02),
        TestCase("T1-F21-03", 1, "F21", "Track-B 100-entity ECS zero-alloc fast path (FlushTrackB)", _t1_f21_03),
        TestCase("T1-F21-04", 1, "F21", "ResourceRegistry / AssetGuid, AbiContractManifest & hotReload", _t1_f21_04),
        TestCase("T1-F21-05", 1, "F21", "GamePack captureRollbackFrame().frameHash 100% invariance", _t1_f21_05),

        TestCase("T1-F22-01", 1, "F22", "Samples/GameEngineIntegration builds & runs headless/3D backend", _t1_f22_01, backends=("d3d11", "d3d12", "vk")),
        TestCase("T1-F22-02", 1, "F22", "Sandbox main-pass HUD + GPU BackdropBlur pause menu", _t1_f22_02, backends=("d3d11",)),
        TestCase("T1-F22-03", 1, "F22", "Sandbox 100+ Track-B world-projected entity markers", _t1_f22_03),
        TestCase("T1-F22-04", 1, "F22", "Sandbox 3D diegetic RT screen (InjectWorldRayUv) + XYFocus", _t1_f22_04),
        TestCase("T1-F22-05", 1, "F22", "Workspace dirty-file preservation & Realscript-Gamepack clean tree", _t1_f22_05),
    ]
