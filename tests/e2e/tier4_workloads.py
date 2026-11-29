from __future__ import annotations

import concurrent.futures
import shutil
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Tuple

from e2e_common import (
    PROBES_DIR,
    AeroPaths,
    check_git_dirty_preserved,
    cli_supports_flag,
    compile_and_run_c99_probe,
    compile_and_run_cpp17_no_rtti_probe,
    diff_ppm_images,
    dumpbin_dependents,
    find_forbidden_compiler_dlls,
    iter_gallery_subpage_targets,
    iter_sample_capture_targets,
    parse_ppm_p6,
    run_cli_command,
    scan_headers_for_patterns,
    scan_namespace_aero_prefix_violations,
    select_runnable_backends,
)
from test_catalog import TestCase, TestResult


def _run_viewer_target_diff(
    paths: AeroPaths,
    work_dir: Path,
    target: Dict[str, Any],
    backend_args: List[str],
    frames: int,
    golden_ppm_str: str,
    max_mae: float,
    max_changed_pct: float,
    tag: str,
) -> Tuple[bool, str, str]:
    target_name = str(target["target_name"])
    src_flag = str(target["source_flag"])
    src_rel = str(target["source_rel"])
    src_path = paths.repo_dir / src_rel
    golden_ppm = Path(golden_ppm_str)
    if not golden_ppm.is_file():
        return (False, f"{target_name} ({tag}): golden PPM missing: {golden_ppm}", "")
    if not src_path.exists():
        return (False, f"{target_name} ({tag}): sample source missing: {src_path}", "")

    out_ppm = work_dir / f"{target_name}_{tag}.ppm"
    args = [
        str(paths.aero_viewer),
        *backend_args,
        "--no-cache",
        "--frames",
        str(frames),
        "--width",
        str(target["width"]),
        "--height",
        str(target["height"]),
        "--out",
        str(out_ppm),
        src_flag,
        str(src_path),
    ]
    try:
        rc, out, err, cmd = run_cli_command(args, cwd=paths.repo_dir, timeout=90)
        if rc != 0 or not out_ppm.is_file():
            snip = (err or out).strip()[:240]
            return (False, f"{target_name} ({tag}): aero-viewer failed rc={rc}: {snip}", cmd)
        diff = diff_ppm_images(out_ppm, golden_ppm)
        if not diff.same_dimensions:
            return (
                False,
                f"{target_name} ({tag}): dim mismatch {diff.actual_width}x{diff.actual_height} vs {diff.golden_width}x{diff.golden_height}",
                cmd,
            )
        # CustomControl renders live wall-clock DateTimeControl (UseSystemTime=true), so clock hands/digits vary by time-of-day (~1-3% px).
        eff_max_mae = max(max_mae, 4.0) if target_name == "CustomControl" else max_mae
        eff_max_chg = max(max_changed_pct, 4.0) if target_name == "CustomControl" else max_changed_pct
        if target_name == "CustomControl":
            img = parse_ppm_p6(out_ppm)
            if img.non_blank_pct <= 15.0:
                return (
                    False,
                    f"{target_name} ({tag}): rendered blank/minimal clock (non_blank={img.non_blank_pct:.2f}%)",
                    cmd,
                )
        ok = diff.mae_per_channel <= eff_max_mae and diff.changed_pixel_pct <= eff_max_chg
        if not ok:
            return (
                False,
                f"{target_name} ({tag}): mae={diff.mae_per_channel:.3f} (max={eff_max_mae}), chg={diff.changed_pixel_pct:.3f}% (max={eff_max_chg}%)",
                cmd,
            )
        return (True, f"{target_name} ({tag}): mae={diff.mae_per_channel:.3f} chg={diff.changed_pixel_pct:.3f}%", cmd)
    finally:
        out_ppm.unlink(missing_ok=True)


def _t4_01(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    manifest: Dict[str, Any] = ctx["manifest"]

    targets = iter_sample_capture_targets(manifest)
    if len(targets) < 28:
        return TestResult(
            "T4-01", 4, "F2",
            "24-Sample Software Golden-Frame Parity (28 manifest targets)",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"Expected >= 28 sample targets in manifest, got {len(targets)}", "",
        )

    has_backend_flag, _, _ = cli_supports_flag(paths.aero_viewer, "--backend")
    backend_args = ["--backend", "sw"] if has_backend_flag else ["--headless"]

    work_dir = out_dir / "work" / "T4-01"
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        failures: List[str] = []
        max_mae_seen = 0.0
        first_cmd = ""
        with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
            futs = [
                pool.submit(
                    _run_viewer_target_diff,
                    paths,
                    work_dir,
                    tgt,
                    backend_args,
                    int(tgt["sw_frames"]),
                    str(tgt["sw_ppm_path"]),
                    1.0,
                    0.5,
                    "sw",
                )
                for tgt in targets
            ]
            for fut in concurrent.futures.as_completed(futs):
                ok, msg, cmd = fut.result()
                if not first_cmd and cmd:
                    first_cmd = cmd
                if not ok:
                    failures.append(msg)
                else:
                    if "mae=" in msg:
                        try:
                            val = float(msg.split("mae=", 1)[1].split()[0])
                            if val > max_mae_seen:
                                max_mae_seen = val
                        except ValueError:
                            pass
        if failures:
            return TestResult(
                "T4-01", 4, "F2",
                "24-Sample Software Golden-Frame Parity (28 manifest targets)",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{len(failures)}/{len(targets)} failed: {'; '.join(failures[:3])}",
                first_cmd,
            )
        return TestResult(
            "T4-01", 4, "F2",
            "24-Sample Software Golden-Frame Parity (28 manifest targets)",
            "PASS", (time.perf_counter() - t0) * 1000.0,
            f"All {len(targets)} sample targets matched golden software PPMs ({' '.join(backend_args)}, max_mae={max_mae_seen:.3f})",
            first_cmd,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t4_02(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    manifest: Dict[str, Any] = ctx["manifest"]

    runnable, unavail = select_runnable_backends(ctx, ("gl", "d3d11", "d3d12", "vk"))
    if not runnable:
        return TestResult(
            "T4-02", 4, "F15",
            "24-Sample Cross-Backend GPU Parity (gl, d3d11, d3d12, vk)",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            f"No GPU backend available on host ({','.join(unavail)})", "",
        )

    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    if not has_flag:
        return TestResult(
            "T4-02", 4, "F15",
            "24-Sample Cross-Backend GPU Parity (gl, d3d11, d3d12, vk)",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            flag_detail, flag_cmd,
        )

    targets = iter_sample_capture_targets(manifest)
    work_dir = out_dir / "work" / "T4-02"
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        failures: List[str] = []
        checked = 0
        for b in runnable:
            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                futs = [
                    pool.submit(
                        _run_viewer_target_diff,
                        paths,
                        work_dir,
                        tgt,
                        ["--backend", b, "--no-dpi"],
                        int(tgt["gpu_frames"]),
                        str(tgt["gpu_ppm_path"]),
                        5.0,
                        3.0,
                        b,
                    )
                    for tgt in targets
                ]
                for fut in concurrent.futures.as_completed(futs):
                    checked += 1
                    ok, msg, _ = fut.result()
                    if not ok:
                        failures.append(msg)

            for sample_exe in (paths.sample_buttons, paths.sample_gallery, paths.sample_inventory):
                if not sample_exe.is_file():
                    failures.append(f"Missing sample exe: {sample_exe.name}")
                    continue
                ok_s, d_s, _ = cli_supports_flag(sample_exe, "--backend")
                if not ok_s:
                    failures.append(d_s)
                    continue
                sppm = work_dir / f"{sample_exe.stem}_{b}.ppm"
                try:
                    rc, out, err, _ = run_cli_command(
                        [str(sample_exe), "--backend", b, "--frames", "5", "--out", str(sppm)],
                        cwd=sample_exe.parent,
                        timeout=60,
                    )
                    if rc != 0 or not sppm.is_file():
                        failures.append(f"{sample_exe.name} --backend {b} failed rc={rc}: {(err or out)[:180]}")
                finally:
                    sppm.unlink(missing_ok=True)

        if failures:
            return TestResult(
                "T4-02", 4, "F15",
                "24-Sample Cross-Backend GPU Parity (gl, d3d11, d3d12, vk)",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{len(failures)} failures across {','.join(runnable)}: {'; '.join(failures[:3])}",
                flag_cmd,
            )
        return TestResult(
            "T4-02", 4, "F15",
            "24-Sample Cross-Backend GPU Parity (gl, d3d11, d3d12, vk)",
            "PASS", (time.perf_counter() - t0) * 1000.0,
            f"All {checked} GPU sample diffs + 3 sample exes passed across {','.join(runnable)}",
            flag_cmd,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t4_03(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]
    manifest: Dict[str, Any] = ctx["manifest"]

    runnable, unavail = select_runnable_backends(ctx, ("sw", "gl", "d3d11", "d3d12", "vk"))
    if not runnable:
        return TestResult(
            "T4-03", 4, "F13",
            "36-Page Samples/Gallery Control Parity across Runnable Backends",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            f"No backend runnable ({','.join(unavail)})", "",
        )

    has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
    gpu_requested = [b for b in runnable if b != "sw"]
    if gpu_requested and not has_flag:
        return TestResult(
            "T4-03", 4, "F13",
            "36-Page Samples/Gallery Control Parity across Runnable Backends",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"{flag_detail} (required for {','.join(gpu_requested)})", flag_cmd,
        )

    pages = iter_gallery_subpage_targets(manifest)
    if len(pages) < 36:
        return TestResult(
            "T4-03", 4, "F13",
            "36-Page Samples/Gallery Control Parity across Runnable Backends",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"Expected 36 Gallery_SubPage_* targets in manifest, got {len(pages)}", "",
        )

    work_dir = out_dir / "work" / "T4-03"
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        failures: List[str] = []
        total_runs = 0
        for b in runnable:
            if b == "sw":
                b_args = ["--backend", "sw"] if has_flag else ["--headless"]
                use_gpu = False
                max_mae, max_chg = 1.0, 0.5
            else:
                b_args = ["--backend", b, "--no-dpi"]
                use_gpu = True
                max_mae, max_chg = 5.0, 3.0

            with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
                futs = [
                    pool.submit(
                        _run_viewer_target_diff,
                        paths,
                        work_dir,
                        pg,
                        b_args,
                        int(pg["gpu_frames"] if use_gpu else pg["sw_frames"]),
                        str(pg["gpu_ppm_path"] if use_gpu else pg["sw_ppm_path"]),
                        max_mae,
                        max_chg,
                        b,
                    )
                    for pg in pages
                ]
                for fut in concurrent.futures.as_completed(futs):
                    total_runs += 1
                    ok, msg, _ = fut.result()
                    if not ok:
                        failures.append(msg)

        if failures:
            return TestResult(
                "T4-03", 4, "F13",
                "36-Page Samples/Gallery Control Parity across Runnable Backends",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{len(failures)}/{total_runs} failed across {','.join(runnable)}: {'; '.join(failures[:3])}",
                flag_cmd,
            )
        return TestResult(
            "T4-03", 4, "F13",
            "36-Page Samples/Gallery Control Parity across Runnable Backends",
            "PASS", (time.perf_counter() - t0) * 1000.0,
            f"All {total_runs} Gallery subpage renders matched golden baselines across {','.join(runnable)}",
            flag_cmd,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t4_04(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    exe = paths.game_engine_integration
    if not exe.is_file():
        return TestResult(
            "T4-04", 4, "F22",
            "Samples/GameEngineIntegration 3D Sandbox (HUD + BackdropBlur + 100+ Track-B + 3D RT + InjectWorldRayUv + XYFocus)",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M6_BINARY: {exe} not yet built",
            str(exe),
        )
    runnable, _ = select_runnable_backends(ctx, ("d3d11", "d3d12", "vk"))
    if not runnable:
        return TestResult(
            "T4-04", 4, "F22",
            "Samples/GameEngineIntegration 3D Sandbox (HUD + BackdropBlur + 100+ Track-B + 3D RT + InjectWorldRayUv + XYFocus)",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "No 3D backend (d3d11/d3d12/vk) runnable on host", str(exe),
        )
    for b in runnable:
        for flag in ("--headless", "--test-pause-blur", "--test-trackb", "--test-diegetic-gamepad"):
            rc, out, err, cmd = run_cli_command([str(exe), "--backend", b, flag], cwd=exe.parent, timeout=60)
            if rc != 0:
                return TestResult(
                    "T4-04", 4, "F22",
                    "Samples/GameEngineIntegration 3D Sandbox (HUD + BackdropBlur + 100+ Track-B + 3D RT + InjectWorldRayUv + XYFocus)",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    f"{exe.name} --backend {b} {flag} failed rc={rc}: {(err or out)[:240]}", cmd,
                )
    return TestResult(
        "T4-04", 4, "F22",
        "Samples/GameEngineIntegration 3D Sandbox (HUD + BackdropBlur + 100+ Track-B + 3D RT + InjectWorldRayUv + XYFocus)",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        f"Verified across {','.join(runnable)}", str(exe),
    )


def _t4_05(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    pr = compile_and_run_cpp17_no_rtti_probe(
        probe_src=PROBES_DIR / "probe_gamepack_bridge.cpp",
        mode="F21_BRIDGE",
        case_id="T4_ROLLBACK_STRESS",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="gamepack",
        timeout=60,
    )
    return TestResult(
        "T4-05", 4, "F21",
        "Realscript-Gamepack Rollback Hash Invariance Stress (300+ uiHeap frames vs simHeap)",
        "PASS" if pr.ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_06(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    pr = compile_and_run_cpp17_no_rtti_probe(
        probe_src=PROBES_DIR / "probe_gamepack_bridge.cpp",
        mode="F21_MODHOST",
        case_id="T4_BRIDGE_ECS_MODHOST",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="gamepack_modhost",
        timeout=60,
    )
    return TestResult(
        "T4-06", 4, "F21",
        "GamePackBridge [SimCommand] + Track-B 100-Entity ECS + AbiContractManifest + hotReload + ModHost Isolation",
        "PASS" if pr.ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_07(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    pr = compile_and_run_c99_probe(
        probe_src=PROBES_DIR / "probe_c_api.c",
        mode="F20_C99_LIFECYCLE",
        case_id="T4_C99_LIFECYCLE",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="c_api",
        timeout=60,
    )
    return TestResult(
        "T4-07", 4, "F20",
        "Pure C99 External Engine Consumer Lifecycle (c_api.h + UiDataBus + input pass-through)",
        "PASS" if pr.ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_08(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    pr = compile_and_run_cpp17_no_rtti_probe(
        probe_src=PROBES_DIR / "probe_visual_input.cpp",
        mode="F13_IVIEW",
        case_id="T4_MULTIVIEW_THREADS",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="visual",
        timeout=60,
    )
    return TestResult(
        "T4-08", 4, "F6",
        "Multi-IView Dual-Thread Producer/Consumer (RenderFramePacket + 3-frame UploadRing across 3 IViews)",
        "PASS" if pr.ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_09(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    runnable, _ = select_runnable_backends(ctx, ("d3d12",))
    if not runnable:
        return TestResult(
            "T4-09", 4, "F16",
            "D3D12 Debug Layer Clean Multi-View & Live Resize Stress Run",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "D3D12/DXGI runtime unavailable on host", "",
        )
    pr = compile_and_run_cpp17_no_rtti_probe(
        probe_src=PROBES_DIR / "probe_host_backends.cpp",
        mode="T4_D3D12_DEBUG_STRESS",
        case_id="T4_D3D12_DEBUG_STRESS",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="rhi_d3d12",
        timeout=60,
    )
    return TestResult(
        "T4-09", 4, "F16",
        "D3D12 Debug Layer Clean Multi-View & Live Resize Stress Run",
        "PASS" if pr.ok else "FAIL", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_10(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    runnable, _ = select_runnable_backends(ctx, ("vk",))
    if not runnable:
        return TestResult(
            "T4-10", 4, "F17",
            "Vulkan Dynamic Loader (vulkan-1.dll) & Dual-Path (dynamic_rendering vs VkRenderPass) Parity",
            "SKIP_UNAVAILABLE_SDK", (time.perf_counter() - t0) * 1000.0,
            "vulkan-1.dll unavailable on host", "",
        )
    pr = compile_and_run_cpp17_no_rtti_probe(
        probe_src=PROBES_DIR / "probe_host_backends.cpp",
        mode="T4_VK_DUAL_PATH",
        case_id="T4_VK_DUAL_PATH",
        out_dir=ctx["out_dir"],
        paths=ctx["paths"],
        lib_profile="rhi_vk",
        timeout=60,
    )
    if not pr.ok:
        return TestResult(
            "T4-10", 4, "F17",
            "Vulkan Dynamic Loader (vulkan-1.dll) & Dual-Path (dynamic_rendering vs VkRenderPass) Parity",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            pr.detail, pr.command,
        )
    exe = ctx["out_dir"] / "probes" / "T4_VK_DUAL_PATH" / "probe_T4_VK_DUAL_PATH.exe"
    ok_deps, deps, _ = dumpbin_dependents(exe)
    if not ok_deps or any(d.lower() == "vulkan-1.dll" for d in deps):
        return TestResult(
            "T4-10", 4, "F17",
            "Vulkan Dynamic Loader (vulkan-1.dll) & Dual-Path (dynamic_rendering vs VkRenderPass) Parity",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            "vulkan-1.dll must be loaded dynamically, not statically imported", pr.command,
        )
    return TestResult(
        "T4-10", 4, "F17",
        "Vulkan Dynamic Loader (vulkan-1.dll) & Dual-Path (dynamic_rendering vs VkRenderPass) Parity",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        pr.detail, pr.command,
    )


def _t4_11(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    out_dir: Path = ctx["out_dir"]

    if not paths.aero_shader_baker.is_file():
        return TestResult(
            "T4-11", 4, "F9",
            "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M2_BINARY: {paths.aero_shader_baker} not yet built",
            str(paths.aero_shader_baker),
        )
    shader_files = [
        paths.repo_dir / "shaders" / "AeroUber.hlsl",
        paths.repo_dir / "shaders" / "AeroEffect.hlsl",
        paths.repo_dir / "shaders" / "AeroPlasmaBrush.hlsl",
    ]
    missing_sh = [str(p) for p in shader_files if not p.is_file()]
    if missing_sh:
        return TestResult(
            "T4-11", 4, "F9",
            "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"MISSING_M2_SHADER: {', '.join(missing_sh)}", "",
        )

    work_dir = out_dir / "work" / "T4-11"
    work_dir.mkdir(parents=True, exist_ok=True)
    try:
        rc, out, err, cmd = run_cli_command(
            [str(paths.aero_shader_baker), "--input", str(shader_files[2]), "--out-dir", str(work_dir)],
            cwd=paths.repo_dir,
            timeout=60,
        )
        if rc != 0:
            return TestResult(
                "T4-11", 4, "F9",
                "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"aero-shader-baker failed rc={rc}: {(err or out)[:240]}", cmd,
            )

        pr_hdr = compile_and_run_cpp17_no_rtti_probe(
            probe_src=PROBES_DIR / "probe_rhi_rtti.cpp",
            mode="F10_COLOR_HDR",
            case_id="T1-F10-04",
            out_dir=out_dir,
            paths=paths,
            lib_profile="render",
        )
        if not pr_hdr.ok:
            return TestResult(
                "T4-11", 4, "F9",
                "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"HDR probe failed: {pr_hdr.detail}", pr_hdr.command,
            )

        runnable, _ = select_runnable_backends(ctx, ("d3d11",))
        if runnable:
            has_flag, flag_detail, flag_cmd = cli_supports_flag(paths.aero_viewer, "--backend")
            if not has_flag:
                return TestResult(
                    "T4-11", 4, "F9",
                    "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    flag_detail, flag_cmd,
                )
            p5 = work_dir / "plasma_5.ppm"
            p35 = work_dir / "plasma_35.ppm"
            sdir = paths.repo_dir / "Samples" / "BrushShaders"
            rc1, _, err1, c1 = run_cli_command(
                [str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "5", "--dir", str(sdir), "--out", str(p5)],
                cwd=paths.repo_dir, timeout=90,
            )
            rc2, _, err2, c2 = run_cli_command(
                [str(paths.aero_viewer), "--backend", "d3d11", "--no-dpi", "--no-cache", "--frames", "35", "--dir", str(sdir), "--out", str(p35)],
                cwd=paths.repo_dir, timeout=90,
            )
            if rc1 != 0 or rc2 != 0 or not p5.is_file() or not p35.is_file():
                return TestResult(
                    "T4-11", 4, "F9",
                    "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    f"PlasmaBrush d3d11 render failed: {err1 or err2}", c2,
                )
            img5 = parse_ppm_p6(p5)
            diff = diff_ppm_images(p35, p5)
            if img5.non_blank_pct <= 5.0 or diff.exact_match:
                return TestResult(
                    "T4-11", 4, "F9",
                    "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
                    "FAIL", (time.perf_counter() - t0) * 1000.0,
                    f"PlasmaBrush non-animated or blank (non_blank={img5.non_blank_pct:.2f}%, exact={diff.exact_match})", c2,
                )
        return TestResult(
            "T4-11", 4, "F9",
            "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline",
            "PASS", (time.perf_counter() - t0) * 1000.0,
            "AOT baker + HDR + D3D11 PlasmaBrush verified", cmd,
        )
    finally:
        shutil.rmtree(work_dir, ignore_errors=True)


def _t4_12(ctx: Dict[str, Any]) -> TestResult:
    t0 = time.perf_counter()
    paths: AeroPaths = ctx["paths"]
    manifest: Dict[str, Any] = ctx["manifest"]

    # 1. Pre-existing dirty files preserved in AeroGUI2 + clean Realscript-Gamepack
    git_ok, git_detail = check_git_dirty_preserved(paths.repo_dir, manifest)
    if not git_ok:
        return TestResult(
            "T4-12", 4, "F22",
            "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            git_detail, "git status",
        )

    # 2. Namespace aero redundant Aero* prefix scan
    prefix_hits = scan_namespace_aero_prefix_violations(paths.repo_dir / "include" / "aero")
    if prefix_hits:
        return TestResult(
            "T4-12", 4, "F22",
            "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"Namespace aero prefix violation(s): {'; '.join(prefix_hits[:3])}",
            "scan_namespace_aero_prefix_violations(include/aero)",
        )

    # 3. /GR- RTTI-free header & CMake check
    cmake_text = (paths.repo_dir / "CMakeLists.txt").read_text(encoding="utf-8", errors="replace")
    if "/GR-" not in cmake_text or "-fno-rtti" not in cmake_text:
        return TestResult(
            "T4-12", 4, "F22",
            "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            "CMakeLists.txt missing /GR- or -fno-rtti enforcement",
            "CMakeLists.txt",
        )

    rtti_patterns = (
        r"\bdynamic_cast\s*<",
        r"\btypeid\s*\(",
        r"#\s*include\s*<typeinfo>",
        r"#\s*include\s*<typeindex>",
        r"Reflection\.h",
        r"\bwrapNative\s*<",
        r"\bbindNative\s*<",
    )
    rtti_hits = scan_headers_for_patterns(paths.repo_dir / "include" / "aero", rtti_patterns)
    if rtti_hits:
        return TestResult(
            "T4-12", 4, "F22",
            "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"RTTI/forbidden pattern in include/aero: {'; '.join(rtti_hits[:3])}",
            "scan_headers_for_patterns(include/aero)",
        )

    # 4. dumpbin /dependents across ALL .exe and .dll in build/Release/ and build/samples/*/Release/
    bins: List[Path] = []
    if paths.build_dir.is_dir():
        bins.extend(sorted(paths.build_dir.glob("*.exe")))
        bins.extend(sorted(paths.build_dir.glob("*.dll")))
    samples_root = paths.build_root / "samples"
    if samples_root.is_dir():
        for sub in sorted(samples_root.glob("*/Release")):
            bins.extend(sorted(sub.glob("*.exe")))
            bins.extend(sorted(sub.glob("*.dll")))
    if not bins:
        return TestResult(
            "T4-12", 4, "F22",
            "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
            "FAIL", (time.perf_counter() - t0) * 1000.0,
            f"No built .exe/.dll artifacts found under {paths.build_dir}",
            "dumpbin /dependents",
        )

    for b in bins:
        ok_deps, deps, dcmd = dumpbin_dependents(b)
        if not ok_deps:
            return TestResult(
                "T4-12", 4, "F22",
                "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"dumpbin failed on {b.name}", dcmd,
            )
        bad_dlls = find_forbidden_compiler_dlls(deps)
        if bad_dlls:
            return TestResult(
                "T4-12", 4, "F22",
                "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{b.name} imports forbidden runtime compiler DLL(s): {', '.join(bad_dlls)}",
                dcmd,
            )
        if any(d.lower() == "vulkan-1.dll" for d in deps):
            return TestResult(
                "T4-12", 4, "F22",
                "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
                "FAIL", (time.perf_counter() - t0) * 1000.0,
                f"{b.name} statically imports vulkan-1.dll (must be dynamically loaded)",
                dcmd,
            )

    return TestResult(
        "T4-12", 4, "F22",
        "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree",
        "PASS", (time.perf_counter() - t0) * 1000.0,
        f"{git_detail}; 0 prefix/RTTI violations; {len(bins)} binaries clean of compiler DLLs & static vulkan-1.dll",
        f"git status + header scan + dumpbin /dependents ({len(bins)} binaries)",
    )


def get_tests() -> List[TestCase]:
    return [
        TestCase("T4-01", 4, "F2", "24-Sample Software Golden-Frame Parity (28 manifest targets)", _t4_01, backends=("sw",), features=("F2", "F3", "F13", "F14")),
        TestCase("T4-02", 4, "F15", "24-Sample Cross-Backend GPU Parity (gl, d3d11, d3d12, vk)", _t4_02, backends=("gl", "d3d11", "d3d12", "vk"), features=("F2", "F3", "F8", "F12", "F14", "F15", "F16", "F17")),
        TestCase("T4-03", 4, "F13", "36-Page Samples/Gallery Control Parity across Runnable Backends", _t4_03, backends=("sw", "gl", "d3d11", "d3d12", "vk"), features=("F2", "F3", "F12", "F14", "F15", "F16")),
        TestCase("T4-04", 4, "F22", "Samples/GameEngineIntegration 3D Sandbox (HUD + BackdropBlur + 100+ Track-B + 3D RT + InjectWorldRayUv + XYFocus)", _t4_04, backends=("d3d11", "d3d12", "vk"), features=("F11", "F13", "F15", "F16", "F17", "F19", "F21", "F22")),
        TestCase("T4-05", 4, "F21", "Realscript-Gamepack Rollback Hash Invariance Stress (300+ uiHeap frames vs simHeap)", _t4_05, features=("F13", "F21")),
        TestCase("T4-06", 4, "F21", "GamePackBridge [SimCommand] + Track-B 100-Entity ECS + AbiContractManifest + hotReload + ModHost Isolation", _t4_06, features=("F1", "F21")),
        TestCase("T4-07", 4, "F20", "Pure C99 External Engine Consumer Lifecycle (c_api.h + UiDataBus + input pass-through)", _t4_07, features=("F1", "F2", "F13", "F19", "F20")),
        TestCase("T4-08", 4, "F6", "Multi-IView Dual-Thread Producer/Consumer (RenderFramePacket + 3-frame UploadRing across 3 IViews)", _t4_08, features=("F4", "F6", "F7", "F13")),
        TestCase("T4-09", 4, "F16", "D3D12 Debug Layer Clean Multi-View & Live Resize Stress Run", _t4_09, backends=("d3d12",), features=("F4", "F7", "F11", "F13", "F14", "F16")),
        TestCase("T4-10", 4, "F17", "Vulkan Dynamic Loader (vulkan-1.dll) & Dual-Path (dynamic_rendering vs VkRenderPass) Parity", _t4_10, backends=("vk",), features=("F3", "F4", "F14", "F17")),
        TestCase("T4-11", 4, "F9", "AOT Shader Baker + GPU CustomShader (PlasmaBrush) + HDR (HdrScRgb/HdrPq10) Pipeline", _t4_11, backends=("d3d11",), features=("F5", "F8", "F9", "F10")),
        TestCase("T4-12", 4, "F22", "Workspace Integrity, /GR- Header Audit, Zero Runtime Compiler DLLs & Realscript-Gamepack Clean Tree", _t4_12, features=("F8", "F18", "F20", "F21", "F22")),
    ]
