from __future__ import annotations

import ctypes
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import threading
import time
from dataclasses import dataclass, field
from pathlib import Path
from typing import Any, Dict, Iterable, List, Optional, Sequence, Tuple


REPO_ROOT = Path(__file__).resolve().parents[2]
E2E_DIR = Path(__file__).resolve().parent
PROBES_DIR = E2E_DIR / "probes"
DEFAULT_MANIFEST_PATH = Path(
    r"C:\Users\macx\.gemini\antigravity\scratch\teamwork\350d17e3-336b-4b90-8d11-a09a6b6e58bc\golden_baseline\baseline_manifest.json"
)
DEFAULT_GAMEPACK_DIR = Path(r"C:\Projects\Realscript-Gamepack")
DEFAULT_REALSCRIPT_DIR = Path(r"C:\Projects\RealScript")

FORBIDDEN_COMPILER_DLLS = (
    "d3dcompiler",
    "dxcompiler",
    "shaderc",
    "spirv-cross",
)

_STALE_VS_ENV_KEYS = {
    "VSINSTALLDIR",
    "VCINSTALLDIR",
    "VCTOOLSINSTALLDIR",
    "VCTOOLSVERSION",
    "WINDOWSSDKDIR",
    "WINDOWSSDKVERSION",
    "WINDOWSLIBPATH",
    "WINDOWSSDKBINPATH",
    "WINDOWSSDKVERBINPATH",
    "INCLUDE",
    "LIB",
    "LIBPATH",
    "PLATFORM",
    "PREFERREDTOOLARCHITECTURE",
    "COMMANDPROMPTTYPE",
    "DEVENVDIR",
    "EXTENSIONSDKDIR",
    "FRAMEWORK40VERSION",
    "FRAMEWORKVERSION",
    "FRAMEWORKVERSION64",
    "FRAMEWORKDIR",
    "FRAMEWORKDIR64",
    "UCRTVERSION",
    "UNIVERSALCRTSDKDIR",
    "EXTERNAL_INCLUDE",
}

_MSVC_LOCK = threading.Lock()
_CACHED_MSVC_TOOLCHAIN: Optional["MsvcToolchain"] = None


@dataclass(frozen=True)
class MsvcToolchain:
    vs_install_dir: str
    vcvars64: Path
    env: Dict[str, str]
    cl_exe: str
    link_exe: Optional[str]
    dumpbin_exe: Optional[str]
    cmake_exe: Optional[str]
    ctest_exe: Optional[str]


@dataclass(frozen=True)
class AeroPaths:
    repo_dir: Path
    build_dir: Path
    build_root: Path
    realscript_include_dir: Path
    realscript_build_dir: Path
    gamepack_include_dir: Path
    gamepack_build_dir: Path
    aero_viewer: Path
    aero_compiler: Path
    aero_shader_baker: Path
    aero_sample_launcher: Path
    sample_buttons: Path
    sample_gallery: Path
    sample_inventory: Path
    game_engine_integration: Path


@dataclass
class ProbeCompileResult:
    ok: bool
    compiled: bool
    linked: bool
    exe_path: Optional[Path]
    obj_path: Optional[Path]
    returncode: int
    stdout: str
    stderr: str
    detail: str
    command: str


@dataclass
class ProbeRunResult:
    ok: bool
    compiled: bool
    linked: bool
    ran: bool
    exit_code: int
    stdout: str
    stderr: str
    detail: str
    command: str


@dataclass
class PpmImage:
    width: int
    height: int
    header_len: int
    file_bytes: int
    pixels: bytes
    sha256: str
    fnv1a64: str
    non_blank_pct: float
    non_zero_pct: float
    non_horiz_px: int
    distinct_colors: int


@dataclass
class PpmDiffResult:
    same_dimensions: bool
    actual_width: int
    actual_height: int
    golden_width: int
    golden_height: int
    exact_match: bool
    mae_per_channel: float
    max_channel_diff: int
    changed_pixels: int
    total_pixels: int
    changed_pixel_pct: float


def sanitize_base_env(base_env: Optional[Dict[str, str]] = None) -> Dict[str, str]:
    src = os.environ if base_env is None else base_env
    cleaned: Dict[str, str] = {}
    for k, v in src.items():
        ku = k.upper()
        if ku in _STALE_VS_ENV_KEYS or ku.startswith("VSCMD_"):
            continue
        cleaned[k] = v
    return cleaned


def _find_vs_install_dir() -> Optional[Path]:
    vswhere = Path(r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe")
    if vswhere.is_file():
        try:
            proc = subprocess.run(
                [str(vswhere), "-latest", "-products", "*", "-format", "json", "-utf8"],
                capture_output=True,
                text=True,
                encoding="utf-8",
                errors="replace",
                timeout=15,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                entries = json.loads(proc.stdout)
                for entry in entries:
                    inst = entry.get("installationPath")
                    if inst:
                        p = Path(inst)
                        if (p / "VC" / "Auxiliary" / "Build" / "vcvars64.bat").is_file():
                            return p
        except Exception:
            pass

    fallback_candidates = [
        Path(r"C:\Program Files\Microsoft Visual Studio\18\Community"),
        Path(r"C:\Program Files\Microsoft Visual Studio\18\Professional"),
        Path(r"C:\Program Files\Microsoft Visual Studio\18\Enterprise"),
        Path(r"C:\Program Files\Microsoft Visual Studio\18\BuildTools"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Community"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Professional"),
        Path(r"C:\Program Files\Microsoft Visual Studio\2022\Enterprise"),
        Path(r"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools"),
    ]
    for cand in fallback_candidates:
        if (cand / "VC" / "Auxiliary" / "Build" / "vcvars64.bat").is_file():
            return cand
    return None


def discover_msvc_toolchain() -> MsvcToolchain:
    global _CACHED_MSVC_TOOLCHAIN
    if _CACHED_MSVC_TOOLCHAIN is not None:
        return _CACHED_MSVC_TOOLCHAIN

    with _MSVC_LOCK:
        if _CACHED_MSVC_TOOLCHAIN is not None:
            return _CACHED_MSVC_TOOLCHAIN

        vs_dir = _find_vs_install_dir()
        if vs_dir is None:
            raise FileNotFoundError(
                "Could not locate Visual Studio installation with VC\\Auxiliary\\Build\\vcvars64.bat"
            )
        vcvars64 = vs_dir / "VC" / "Auxiliary" / "Build" / "vcvars64.bat"
        if not vcvars64.is_file():
            raise FileNotFoundError(f"vcvars64.bat not found at {vcvars64}")

        base_env = sanitize_base_env()
        # Trap 1 fix: pass raw cmd.exe string with shell=False so list2cmdline never corrupts quotes.
        cmd_str = f'cmd.exe /d /s /c "call "{vcvars64}" >nul && set"'
        proc = subprocess.run(
            cmd_str,
            shell=False,
            env=base_env,
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=60,
        )
        if proc.returncode != 0:
            raise RuntimeError(
                f"vcvars64.bat failed (rc={proc.returncode}): {proc.stderr.strip() or proc.stdout.strip()}"
            )

        captured_env: Dict[str, str] = {}
        for line in proc.stdout.splitlines():
            if "=" not in line:
                continue
            k, v = line.split("=", 1)
            if k:
                captured_env[k] = v

        path_str = captured_env.get("PATH") or captured_env.get("Path") or ""
        cl_exe = shutil.which("cl.exe", path=path_str)
        if not cl_exe:
            raise FileNotFoundError("cl.exe not found in PATH after running vcvars64.bat")

        tc = MsvcToolchain(
            vs_install_dir=str(vs_dir),
            vcvars64=vcvars64,
            env=captured_env,
            cl_exe=cl_exe,
            link_exe=shutil.which("link.exe", path=path_str),
            dumpbin_exe=shutil.which("dumpbin.exe", path=path_str),
            cmake_exe=shutil.which("cmake.exe", path=path_str),
            ctest_exe=shutil.which("ctest.exe", path=path_str),
        )
        _CACHED_MSVC_TOOLCHAIN = tc
        return tc


def _parse_cmake_cache_var(cache_path: Path, key: str) -> Optional[str]:
    if not cache_path.is_file():
        return None
    prefix = f"{key}:"
    try:
        for line in cache_path.read_text(encoding="utf-8", errors="replace").splitlines():
            if line.startswith(prefix) and "=" in line:
                return line.split("=", 1)[1].strip()
    except OSError:
        return None
    return None


def resolve_aero_paths(build_dir: Optional[Path] = None, repo_dir: Optional[Path] = None) -> AeroPaths:
    repo = Path(repo_dir) if repo_dir is not None else REPO_ROOT
    bdir = Path(build_dir) if build_dir is not None else (repo / "build" / "Release")
    if not bdir.is_absolute():
        bdir = (repo / bdir).resolve()
    broot = bdir.parent if bdir.name in ("Release", "Debug", "RelWithDebInfo", "MinSizeRel") else bdir

    rs_build_str = _parse_cmake_cache_var(broot / "CMakeCache.txt", "REALSCRIPT_BUILD_DIR")
    rs_build = Path(rs_build_str) if rs_build_str else (DEFAULT_REALSCRIPT_DIR / "build")
    rs_root = rs_build.parent if rs_build.name.lower().startswith("build") else DEFAULT_REALSCRIPT_DIR
    rs_inc = rs_root / "include"
    if not rs_inc.is_dir():
        rs_inc = DEFAULT_REALSCRIPT_DIR / "include"

    gp_root = DEFAULT_GAMEPACK_DIR
    gp_inc = gp_root / "include"
    gp_build = gp_root / "build"

    def _exe(p: Path) -> Path:
        return p

    ge_candidates = [
        bdir / "aero_sample_game_engine_integration.exe",
        bdir / "GameEngineIntegration.exe",
        broot / "samples" / "aero_sample_game_engine_integration" / "Release" / "aero_sample_game_engine_integration.exe",
        broot / "samples" / "GameEngineIntegration" / "Release" / "GameEngineIntegration.exe",
        broot / "samples" / "game_engine_integration" / "Release" / "GameEngineIntegration.exe",
    ]
    ge_exe = next((c for c in ge_candidates if c.is_file()), ge_candidates[0])

    return AeroPaths(
        repo_dir=repo,
        build_dir=bdir,
        build_root=broot,
        realscript_include_dir=rs_inc,
        realscript_build_dir=rs_build,
        gamepack_include_dir=gp_inc,
        gamepack_build_dir=gp_build,
        aero_viewer=_exe(bdir / "aero-viewer.exe"),
        aero_compiler=_exe(bdir / "aero-compiler.exe"),
        aero_shader_baker=_exe(bdir / "aero-shader-baker.exe"),
        aero_sample_launcher=_exe(bdir / "aero-sample-launcher.exe"),
        sample_buttons=broot / "samples" / "aero_sample_buttons" / "Release" / "aero_sample_buttons.exe",
        sample_gallery=broot / "samples" / "aero_sample_gallery" / "Release" / "aero_sample_gallery.exe",
        sample_inventory=broot / "samples" / "aero_sample_inventory" / "Release" / "aero_sample_inventory.exe",
        game_engine_integration=ge_exe,
    )


def resolve_lib_closure(paths: AeroPaths, profile: str) -> Tuple[bool, List[str], List[str]]:
    bdir = paths.build_dir
    rs_rel = paths.realscript_build_dir / "Release"
    gp_rel = paths.gamepack_build_dir / "Release"

    slim_libs = [
        rs_rel / "realscript_slice_aot_runtime.lib",
        rs_rel / "realscript_slice_runtime_core.lib",
        rs_rel / "realscript_slice_bytecode_core.lib",
        rs_rel / "realscript_slice_foundation_core.lib",
    ]
    win32_host_sys = ["user32.lib", "gdi32.lib", "winmm.lib", "mfplat.lib", "mfreadwrite.lib", "mfuuid.lib", "ole32.lib"]
    foundation_libs = [bdir / "aerogui_foundation.lib", *slim_libs]
    render_libs = [bdir / "aerogui_render.lib", *foundation_libs]
    visual_libs = [bdir / "aerogui_visual.lib", *render_libs]
    host_libs = [bdir / "aerogui_host.lib", *visual_libs]

    required_files: List[Path] = []
    sys_libs: List[str] = ["kernel32.lib"]

    if profile == "foundation":
        required_files = list(foundation_libs)
    elif profile == "render":
        required_files = list(render_libs)
    elif profile == "visual":
        required_files = list(visual_libs)
    elif profile == "host":
        required_files = list(host_libs)
        sys_libs.extend(win32_host_sys)
    elif profile == "rhi_gl":
        required_files = [bdir / "aerogui_rhi_gl.lib", *host_libs]
        sys_libs.extend(["opengl32.lib", *win32_host_sys])
    elif profile == "rhi_d3d11":
        required_files = [bdir / "aerogui_rhi_d3d11.lib", *host_libs]
        sys_libs.extend(["d3d11.lib", "dxgi.lib", *win32_host_sys])
    elif profile == "rhi_d3d12":
        required_files = [bdir / "aerogui_rhi_d3d12.lib", *host_libs]
        sys_libs.extend(["d3d12.lib", "dxgi.lib", *win32_host_sys])
    elif profile == "rhi_vk":
        required_files = [bdir / "aerogui_rhi_vulkan.lib", *host_libs]
        sys_libs.extend(win32_host_sys)
    elif profile == "rhi_wgpu":
        required_files = [bdir / "aerogui_rhi_webgpu.lib", *host_libs]
        sys_libs.extend(win32_host_sys)
    elif profile == "c_api":
        required_files = [bdir / "aerogui_c_api.lib", *visual_libs]
        sys_libs.extend(win32_host_sys)
    elif profile in ("gamepack", "gamepack_modhost"):
        gp_runtime_closure = [
            gp_rel / "realscript_game_runtime.lib",
            rs_rel / "realscript_slice_aot_runtime.lib",
            rs_rel / "realscript_slice_stencil_jit.lib",
            rs_rel / "realscript_slice_hot_reload.lib",
            rs_rel / "realscript_slice_bindgen_runtime.lib",
            rs_rel / "realscript_slice_runtime_core.lib",
            rs_rel / "realscript_slice_bytecode_core.lib",
            rs_rel / "realscript_slice_foundation_core.lib",
        ]
        if profile == "gamepack_modhost":
            gp_runtime_closure.extend([
                rs_rel / "realscript_app_extensibility.lib",
                rs_rel / "realscript_slice_compiler_core.lib",
            ])
        required_files = [bdir / "aerogui_gamepack_bridge.lib", *visual_libs, *gp_runtime_closure]
        sys_libs.extend(["user32.lib", "gdi32.lib"])
    elif profile == "existing_dual_domain":
        gp_runtime_closure = [
            gp_rel / "realscript_game_runtime.lib",
            rs_rel / "realscript_slice_aot_runtime.lib",
            rs_rel / "realscript_slice_stencil_jit.lib",
            rs_rel / "realscript_slice_hot_reload.lib",
            rs_rel / "realscript_slice_bindgen_runtime.lib",
            rs_rel / "realscript_slice_runtime_core.lib",
            rs_rel / "realscript_slice_bytecode_core.lib",
            rs_rel / "realscript_slice_foundation_core.lib",
        ]
        required_files = [*visual_libs, *gp_runtime_closure]
        sys_libs.extend(["user32.lib", "gdi32.lib"])
    else:
        raise ValueError(f"Unknown library profile: {profile}")

    missing = [str(p) for p in required_files if not p.is_file()]
    libs = [str(p) for p in required_files if p.is_file()] + sys_libs
    return (len(missing) == 0, libs, missing)


def _extract_compiler_diagnostic(stdout: str, stderr: str) -> str:
    combined = "\n".join(part for part in (stdout, stderr) if part).splitlines()
    priority: List[str] = []
    for line in combined:
        s = line.strip()
        if not s:
            continue
        if any(
            tok in s
            for tok in (
                "MISSING_M",
                "fatal error",
                "error C",
                "error LNK",
                "LNK2019",
                "LNK2001",
                "LNK1120",
                "Cannot open include file",
            )
        ):
            priority.append(s)
    if priority:
        return " | ".join(priority[:4])[:600]
    tail = [ln.strip() for ln in combined if ln.strip()]
    return (" | ".join(tail[-4:]) if tail else "unknown compiler/linker error")[:600]


def _format_cmd(args: Sequence[str]) -> str:
    return subprocess.list2cmdline([str(a) for a in args])


class CompileOnceRegistry:
    def __init__(self) -> None:
        self._guard = threading.Lock()
        self._locks: Dict[Tuple[Any, ...], threading.Lock] = {}
        self._cache: Dict[Tuple[Any, ...], ProbeCompileResult] = {}

    def compile_once(
        self,
        probe_src: Path,
        mode: str,
        out_dir: Path,
        paths: AeroPaths,
        lib_profile: str,
        is_c99: bool = False,
        extra_defines: Sequence[str] = (),
        extra_include_dirs: Sequence[Path] = (),
        force_rtti_on: bool = False,
        compile_only: bool = False,
        timeout: int = 60,
    ) -> ProbeCompileResult:
        src_resolved = probe_src.resolve()
        key = (
            str(src_resolved),
            mode,
            lib_profile,
            bool(is_c99),
            tuple(sorted(extra_defines)),
            tuple(str(p) for p in extra_include_dirs),
            bool(force_rtti_on),
            bool(compile_only),
            str(paths.build_dir),
        )
        with self._guard:
            cached = self._cache.get(key)
            if cached is not None:
                return cached
            lock = self._locks.setdefault(key, threading.Lock())

        with lock:
            with self._guard:
                cached = self._cache.get(key)
                if cached is not None:
                    return cached

            res = self._do_compile(
                src_resolved,
                mode,
                out_dir,
                paths,
                lib_profile,
                is_c99=is_c99,
                extra_defines=extra_defines,
                extra_include_dirs=extra_include_dirs,
                force_rtti_on=force_rtti_on,
                compile_only=compile_only,
                timeout=timeout,
            )
            with self._guard:
                self._cache[key] = res
            return res

    def _do_compile(
        self,
        probe_src: Path,
        mode: str,
        out_dir: Path,
        paths: AeroPaths,
        lib_profile: str,
        is_c99: bool,
        extra_defines: Sequence[str],
        extra_include_dirs: Sequence[Path],
        force_rtti_on: bool,
        compile_only: bool,
        timeout: int,
    ) -> ProbeCompileResult:
        tc = discover_msvc_toolchain()
        probe_out = out_dir / "probes" / mode
        probe_out.mkdir(parents=True, exist_ok=True)
        obj_path = probe_out / f"probe_{mode}.obj"
        exe_path = probe_out / f"probe_{mode}.exe"

        inc_dirs: List[Path] = [
            paths.repo_dir / "include",
            paths.realscript_include_dir,
            paths.gamepack_include_dir,
            *extra_include_dirs,
        ]

        compile_args: List[str] = [tc.cl_exe, "/nologo", "/utf-8", "/c"]
        if is_c99:
            compile_args.extend(["/TC", "/std:c11", "/W4", "/WX", "/MD", "/DNDEBUG"])
        else:
            rtti_flag = "/GR" if force_rtti_on else "/GR-"
            compile_args.extend(
                ["/std:c++17", rtti_flag, "/EHsc", "/MD", "/DNDEBUG", "/W4", "/wd4324", "/WX"]
            )

        for inc in inc_dirs:
            compile_args.append(f"/I{inc}")

        compile_args.append(f"/DAERO_PROBE_MODE_{mode}=1")
        for d in extra_defines:
            compile_args.append(f"/D{d}")

        compile_args.append(f"/Fo{obj_path}")
        compile_args.append(str(probe_src))

        comp_proc = subprocess.run(
            compile_args,
            env=tc.env,
            cwd=str(probe_out),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        comp_cmd = _format_cmd(compile_args)
        if comp_proc.returncode != 0:
            diag = _extract_compiler_diagnostic(comp_proc.stdout, comp_proc.stderr)
            return ProbeCompileResult(
                ok=False,
                compiled=False,
                linked=False,
                exe_path=None,
                obj_path=obj_path if obj_path.is_file() else None,
                returncode=comp_proc.returncode,
                stdout=comp_proc.stdout,
                stderr=comp_proc.stderr,
                detail=f"compile failed ({mode}): {diag}",
                command=comp_cmd,
            )

        if compile_only:
            return ProbeCompileResult(
                ok=True,
                compiled=True,
                linked=False,
                exe_path=None,
                obj_path=obj_path,
                returncode=0,
                stdout=comp_proc.stdout,
                stderr=comp_proc.stderr,
                detail="compiled cleanly",
                command=comp_cmd,
            )

        libs_ok, libs, missing_libs = resolve_lib_closure(paths, lib_profile)
        if not libs_ok:
            return ProbeCompileResult(
                ok=False,
                compiled=True,
                linked=False,
                exe_path=None,
                obj_path=obj_path,
                returncode=1,
                stdout=comp_proc.stdout,
                stderr=comp_proc.stderr,
                detail=f"MISSING_TARGET_LIB ({lib_profile}): {', '.join(missing_libs)}",
                command=comp_cmd,
            )

        link_exe = tc.link_exe or tc.cl_exe
        if tc.link_exe:
            link_args = [
                link_exe,
                "/nologo",
                f"/OUT:{exe_path}",
                str(obj_path),
                *libs,
            ]
        else:
            link_args = [
                tc.cl_exe,
                "/nologo",
                f"/Fe:{exe_path}",
                str(obj_path),
                "/link",
                *libs,
            ]

        link_proc = subprocess.run(
            link_args,
            env=tc.env,
            cwd=str(probe_out),
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout,
        )
        link_cmd = _format_cmd(link_args)
        if link_proc.returncode != 0 or not exe_path.is_file():
            diag = _extract_compiler_diagnostic(link_proc.stdout, link_proc.stderr)
            return ProbeCompileResult(
                ok=False,
                compiled=True,
                linked=False,
                exe_path=None,
                obj_path=obj_path,
                returncode=link_proc.returncode,
                stdout=link_proc.stdout,
                stderr=link_proc.stderr,
                detail=f"link failed ({mode}): {diag}",
                command=f"{comp_cmd} && {link_cmd}",
            )

        return ProbeCompileResult(
            ok=True,
            compiled=True,
            linked=True,
            exe_path=exe_path,
            obj_path=obj_path,
            returncode=0,
            stdout=link_proc.stdout,
            stderr=link_proc.stderr,
            detail="compiled and linked cleanly",
            command=f"{comp_cmd} && {link_cmd}",
        )


DEFAULT_PROBE_REGISTRY = CompileOnceRegistry()


def _run_compiled_probe(
    comp: ProbeCompileResult,
    case_id: str,
    out_dir: Path,
    paths: AeroPaths,
    extra_args: Sequence[str] = (),
    timeout: int = 30,
) -> ProbeRunResult:
    if not comp.ok or comp.exe_path is None:
        return ProbeRunResult(
            ok=False,
            compiled=comp.compiled,
            linked=comp.linked,
            ran=False,
            exit_code=comp.returncode,
            stdout=comp.stdout,
            stderr=comp.stderr,
            detail=comp.detail,
            command=comp.command,
        )

    work_dir = out_dir / "work" / case_id
    work_dir.mkdir(parents=True, exist_ok=True)
    tc = discover_msvc_toolchain()
    run_env = dict(tc.env)
    extra_path = os.pathsep.join(
        [
            str(paths.build_dir),
            str(paths.realscript_build_dir / "Release"),
            str(paths.gamepack_build_dir / "Release"),
        ]
    )
    run_env["PATH"] = extra_path + os.pathsep + run_env.get("PATH", "")

    cmd = [str(comp.exe_path), "--case", case_id, *extra_args]
    cmd_str = _format_cmd(cmd)
    proc = subprocess.run(
        cmd,
        env=run_env,
        cwd=str(work_dir),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    combined = "\n".join(p for p in (proc.stdout.strip(), proc.stderr.strip()) if p)
    return ProbeRunResult(
        ok=(proc.returncode == 0),
        compiled=True,
        linked=True,
        ran=True,
        exit_code=proc.returncode,
        stdout=proc.stdout,
        stderr=proc.stderr,
        detail=(combined[:600] if combined else f"exit_code={proc.returncode}"),
        command=cmd_str,
    )


def compile_and_run_c99_probe(
    probe_src: Path,
    mode: str,
    case_id: str,
    out_dir: Path,
    paths: AeroPaths,
    lib_profile: str = "c_api",
    extra_defines: Sequence[str] = (),
    extra_args: Sequence[str] = (),
    timeout: int = 30,
    registry: CompileOnceRegistry = DEFAULT_PROBE_REGISTRY,
) -> ProbeRunResult:
    comp = registry.compile_once(
        probe_src=probe_src,
        mode=mode,
        out_dir=out_dir,
        paths=paths,
        lib_profile=lib_profile,
        is_c99=True,
        extra_defines=extra_defines,
    )
    return _run_compiled_probe(comp, case_id, out_dir, paths, extra_args=extra_args, timeout=timeout)


def compile_and_run_cpp17_no_rtti_probe(
    probe_src: Path,
    mode: str,
    case_id: str,
    out_dir: Path,
    paths: AeroPaths,
    lib_profile: str,
    extra_defines: Sequence[str] = (),
    extra_args: Sequence[str] = (),
    timeout: int = 30,
    registry: CompileOnceRegistry = DEFAULT_PROBE_REGISTRY,
) -> ProbeRunResult:
    comp = registry.compile_once(
        probe_src=probe_src,
        mode=mode,
        out_dir=out_dir,
        paths=paths,
        lib_profile=lib_profile,
        is_c99=False,
        extra_defines=extra_defines,
    )
    return _run_compiled_probe(comp, case_id, out_dir, paths, extra_args=extra_args, timeout=timeout)


def compile_snippet_check(
    code: str,
    out_dir: Path,
    case_id: str,
    paths: AeroPaths,
    is_c99: bool = False,
    force_rtti_on: bool = False,
    extra_include_dirs: Sequence[Path] = (),
    timeout: int = 30,
) -> ProbeCompileResult:
    work_dir = out_dir / "work" / case_id
    work_dir.mkdir(parents=True, exist_ok=True)
    ext = ".c" if is_c99 else ".cpp"
    src_path = work_dir / f"snippet_{case_id}{ext}"
    src_path.write_text(code, encoding="utf-8")
    reg = CompileOnceRegistry()
    return reg.compile_once(
        probe_src=src_path,
        mode=case_id,
        out_dir=work_dir,
        paths=paths,
        lib_profile="foundation",
        is_c99=is_c99,
        extra_include_dirs=extra_include_dirs,
        force_rtti_on=force_rtti_on,
        compile_only=True,
        timeout=timeout,
    )


def dumpbin_dependents(bin_path: Path) -> Tuple[bool, List[str], str]:
    tc = discover_msvc_toolchain()
    if not tc.dumpbin_exe:
        return (False, [], "dumpbin.exe not found in MSVC toolchain")
    if not bin_path.is_file():
        return (False, [], f"Binary not found: {bin_path}")

    proc = subprocess.run(
        [tc.dumpbin_exe, "/nologo", "/dependents", str(bin_path)],
        env=tc.env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=30,
    )
    if proc.returncode != 0:
        return (False, [], f"dumpbin /dependents failed (rc={proc.returncode}): {proc.stderr.strip()}")

    deps: List[str] = []
    in_section = False
    for line in proc.stdout.splitlines():
        s = line.strip()
        if "Image has the following dependencies:" in s or "Image has the following delay load dependencies:" in s:
            in_section = True
            continue
        if in_section:
            if not s:
                continue
            if s.startswith("Summary"):
                in_section = False
                continue
            if s.lower().endswith(".dll"):
                deps.append(s)
    return (True, deps, _format_cmd([tc.dumpbin_exe, "/nologo", "/dependents", str(bin_path)]))


def find_forbidden_compiler_dlls(deps: Sequence[str]) -> List[str]:
    bad: List[str] = []
    for dll in deps:
        low = dll.lower()
        if any(tok in low for tok in FORBIDDEN_COMPILER_DLLS):
            bad.append(dll)
    return bad


def dumpbin_symbols(lib_or_obj_path: Path, filter_tokens: Sequence[str] = ()) -> Tuple[bool, List[str], str]:
    tc = discover_msvc_toolchain()
    if not tc.dumpbin_exe:
        return (False, [], "dumpbin.exe not found in MSVC toolchain")
    if not lib_or_obj_path.is_file():
        return (False, [], f"Binary/lib not found: {lib_or_obj_path}")

    proc = subprocess.run(
        [tc.dumpbin_exe, "/nologo", "/symbols", str(lib_or_obj_path)],
        env=tc.env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=45,
    )
    if proc.returncode != 0:
        return (False, [], f"dumpbin /symbols failed (rc={proc.returncode})")

    matches: List[str] = []
    for line in proc.stdout.splitlines():
        if not filter_tokens or any(tok in line for tok in filter_tokens):
            matches.append(line.strip())
    return (True, matches, _format_cmd([tc.dumpbin_exe, "/nologo", "/symbols", str(lib_or_obj_path)]))


def fnv1a64(data: bytes) -> int:
    h = 14695981039346656037
    prime = 1099511628211
    mask = 0xFFFFFFFFFFFFFFFF
    for b in data:
        h ^= b
        h = (h * prime) & mask
    return h


_GOLDEN_PPM_CACHE_LOCK = threading.Lock()
_GOLDEN_PPM_CACHE: Dict[Path, Tuple[int, int, bytes]] = {}


def _read_ppm_p6_raw(path: Path) -> Tuple[int, int, int, int, bytes]:
    raw = path.read_bytes()
    n = len(raw)
    pos = 0

    def _skip_ws_and_comments() -> None:
        nonlocal pos
        while pos < n:
            ch = raw[pos]
            if ch in (9, 10, 11, 12, 13, 32):
                pos += 1
            elif ch == 35:  # '#'
                while pos < n and raw[pos] != 10:
                    pos += 1
            else:
                break

    def _next_token() -> bytes:
        nonlocal pos
        _skip_ws_and_comments()
        start = pos
        while pos < n and raw[pos] not in (9, 10, 11, 12, 13, 32, 35):
            pos += 1
        return raw[start:pos]

    magic = _next_token()
    if magic != b"P6":
        raise ValueError(f"{path}: invalid PPM magic {magic!r} (expected b'P6')")
    width = int(_next_token())
    height = int(_next_token())
    maxval = int(_next_token())
    if width <= 0 or height <= 0 or maxval != 255:
        raise ValueError(f"{path}: unsupported P6 header ({width}x{height}, maxval={maxval})")
    if pos >= n or raw[pos] not in (9, 10, 11, 12, 13, 32):
        raise ValueError(f"{path}: missing single whitespace delimiter after maxval")
    pos += 1

    expected_bytes = width * height * 3
    pixels = raw[pos:]
    if len(pixels) != expected_bytes:
        raise ValueError(
            f"{path}: pixel byte count mismatch (got {len(pixels)}, expected {expected_bytes})"
        )
    return (width, height, pos, n, pixels)


def _get_golden_ppm_cached(golden_path: Path) -> Tuple[int, int, bytes]:
    key = golden_path.resolve()
    with _GOLDEN_PPM_CACHE_LOCK:
        cached = _GOLDEN_PPM_CACHE.get(key)
        if cached is not None:
            return cached
    w, h, _, _, pixels = _read_ppm_p6_raw(key)
    entry = (w, h, pixels)
    with _GOLDEN_PPM_CACHE_LOCK:
        _GOLDEN_PPM_CACHE[key] = entry
    return entry


def parse_ppm_p6(path: Path) -> PpmImage:
    width, height, pos, n, pixels = _read_ppm_p6_raw(path)
    raw = path.read_bytes()

    total_px = width * height
    bg_r, bg_g, bg_b = pixels[0], pixels[1], pixels[2]

    mv = memoryview(pixels)
    rs = mv[0::3]
    gs = mv[1::3]
    bs = mv[2::3]

    non_blank = 0
    non_zero = 0
    unique_rgb = set()
    for r, g, b in zip(rs, gs, bs):
        if r != bg_r or g != bg_g or b != bg_b:
            non_blank += 1
        if r or g or b:
            non_zero += 1
        unique_rgb.add((r << 16) | (g << 8) | b)

    non_horiz = 0
    row_stride = width * 3
    for y in range(height):
        row_off = y * row_stride
        left_r, left_g, left_b = pixels[row_off], pixels[row_off + 1], pixels[row_off + 2]
        for x in range(1, width):
            off = row_off + x * 3
            if pixels[off] != left_r or pixels[off + 1] != left_g or pixels[off + 2] != left_b:
                non_horiz += 1

    return PpmImage(
        width=width,
        height=height,
        header_len=pos,
        file_bytes=n,
        pixels=pixels,
        sha256=hashlib.sha256(raw).hexdigest(),
        fnv1a64=f"0x{fnv1a64(pixels):016x}",
        non_blank_pct=round((non_blank * 100.0) / total_px, 4),
        non_zero_pct=round((non_zero * 100.0) / total_px, 4),
        non_horiz_px=non_horiz,
        distinct_colors=len(unique_rgb),
    )


def diff_ppm_fast(
    actual_path: Path,
    golden_path: Path,
    channel_sum_threshold: int = 6,
) -> PpmDiffResult:
    aw, ah, _, _, a = _read_ppm_p6_raw(actual_path)
    gw, gh, g = _get_golden_ppm_cached(golden_path)
    if aw != gw or ah != gh:
        return PpmDiffResult(
            same_dimensions=False,
            actual_width=aw,
            actual_height=ah,
            golden_width=gw,
            golden_height=gh,
            exact_match=False,
            mae_per_channel=255.0,
            max_channel_diff=255,
            changed_pixels=aw * ah,
            total_pixels=aw * ah,
            changed_pixel_pct=100.0,
        )

    total_px = aw * ah
    if a == g:
        return PpmDiffResult(
            same_dimensions=True,
            actual_width=aw,
            actual_height=ah,
            golden_width=gw,
            golden_height=gh,
            exact_match=True,
            mae_per_channel=0.0,
            max_channel_diff=0,
            changed_pixels=0,
            total_pixels=total_px,
            changed_pixel_pct=0.0,
        )

    total_abs = 0
    max_diff = 0
    changed = 0
    mv_a = memoryview(a)
    mv_g = memoryview(g)
    for ar, ag, ab, gr, gg, gb in zip(
        mv_a[0::3], mv_a[1::3], mv_a[2::3],
        mv_g[0::3], mv_g[1::3], mv_g[2::3],
    ):
        dr = ar - gr if ar >= gr else gr - ar
        dg = ag - gg if ag >= gg else gg - ag
        db = ab - gb if ab >= gb else gb - ab
        s = dr + dg + db
        total_abs += s
        m = dr if dr >= dg and dr >= db else (dg if dg >= db else db)
        if m > max_diff:
            max_diff = m
        if s > channel_sum_threshold:
            changed += 1

    return PpmDiffResult(
        same_dimensions=True,
        actual_width=aw,
        actual_height=ah,
        golden_width=gw,
        golden_height=gh,
        exact_match=False,
        mae_per_channel=total_abs / (total_px * 3.0),
        max_channel_diff=max_diff,
        changed_pixels=changed,
        total_pixels=total_px,
        changed_pixel_pct=(changed * 100.0) / total_px,
    )


def diff_ppm_images(
    actual_path: Path,
    golden_path: Path,
    channel_sum_threshold: int = 6,
) -> PpmDiffResult:
    return diff_ppm_fast(actual_path, golden_path, channel_sum_threshold=channel_sum_threshold)


def load_baseline_manifest(manifest_path: Optional[Path] = None) -> Tuple[Path, Dict[str, Any]]:
    if manifest_path is not None:
        explicit = Path(manifest_path)
        if not explicit.is_file():
            raise FileNotFoundError(f"Explicit baseline manifest not found: {explicit}")
        data = json.loads(explicit.read_text(encoding="utf-8"))
        return (explicit, data)

    candidates: List[Path] = []
    env_m = os.environ.get("AERO_E2E_MANIFEST")
    if env_m:
        candidates.append(Path(env_m))
    candidates.append(DEFAULT_MANIFEST_PATH)

    for cand in candidates:
        if cand.is_file():
            data = json.loads(cand.read_text(encoding="utf-8"))
            return (cand, data)

    searched = ", ".join(str(c) for c in candidates)
    raise FileNotFoundError(f"Baseline manifest not found; searched: {searched}")


def find_capture_entry(
    manifest: Dict[str, Any],
    target_name: str,
    backend: str = "software",
) -> Optional[Dict[str, Any]]:
    for entry in manifest.get("captures", []):
        if entry.get("target_name") == target_name and entry.get("backend") == backend:
            return entry
    return None


def _parse_capture_frames(command: str, default_frames: int = 15) -> int:
    m = re.search(r"(?:^|\s)--frames\s+(\d+)(?:\s|$)", command)
    if m:
        return int(m.group(1))
    return default_frames


def _parse_capture_source_arg(command: str, fallback_rel: str) -> Tuple[str, str]:
    m_xaml = re.search(r'--xaml\s+("([^"]+)"|(\S+))', command)
    if m_xaml:
        val = (m_xaml.group(2) or m_xaml.group(3) or "").strip()
        low = val.replace("\\", "/").lower()
        idx = low.find("samples/")
        if idx >= 0:
            return ("--xaml", val[idx:].replace("\\", "/"))
        return ("--xaml", val.replace("\\", "/"))
    m_dir = re.search(r'--dir\s+("([^"]+)"|(\S+))', command)
    if m_dir:
        val = (m_dir.group(2) or m_dir.group(3) or "").strip()
        low = val.replace("\\", "/").lower()
        idx = low.find("samples/")
        if idx >= 0:
            return ("--dir", val[idx:].replace("\\", "/"))
        return ("--dir", val.replace("\\", "/"))
    return ("--dir", fallback_rel.replace("\\", "/"))


def iter_sample_capture_targets(manifest: Dict[str, Any]) -> List[Dict[str, Any]]:
    gpu_by_target: Dict[str, Dict[str, Any]] = {}
    for entry in manifest.get("captures", []):
        if entry.get("backend") == "gpu":
            tname = str(entry.get("target_name", ""))
            if tname and not tname.startswith("Gallery_SubPage_"):
                gpu_by_target[tname] = entry

    targets: List[Dict[str, Any]] = []
    seen: set[str] = set()
    for entry in manifest.get("captures", []):
        if entry.get("backend") != "software":
            continue
        tname = str(entry.get("target_name", ""))
        if not tname or tname.startswith("Gallery_SubPage_") or tname in seen:
            continue
        seen.add(tname)
        sample_dir = str(entry.get("sample_dir", tname))
        sw_cmd = str(entry.get("command", ""))
        gpu_entry = gpu_by_target.get(tname)
        gpu_cmd = str(gpu_entry.get("command", "")) if gpu_entry else ""
        src_flag, src_rel = _parse_capture_source_arg(sw_cmd, f"Samples/{sample_dir}")
        targets.append(
            {
                "target_name": tname,
                "sample_dir": sample_dir,
                "source_flag": src_flag,
                "source_rel": src_rel,
                "width": int(entry.get("width", 1280)),
                "height": int(entry.get("height", 720)),
                "sw_frames": _parse_capture_frames(sw_cmd, 15),
                "gpu_frames": _parse_capture_frames(gpu_cmd, _parse_capture_frames(sw_cmd, 15)),
                "sw_ppm_path": str(entry.get("ppm_path", "")),
                "gpu_ppm_path": str(gpu_entry.get("ppm_path", "")) if gpu_entry else "",
            }
        )
    return targets


def iter_gallery_subpage_targets(manifest: Dict[str, Any]) -> List[Dict[str, Any]]:
    gpu_by_target: Dict[str, Dict[str, Any]] = {}
    for entry in manifest.get("captures", []):
        if entry.get("backend") == "gpu":
            tname = str(entry.get("target_name", ""))
            if tname.startswith("Gallery_SubPage_"):
                gpu_by_target[tname] = entry

    targets: List[Dict[str, Any]] = []
    seen: set[str] = set()
    for entry in manifest.get("captures", []):
        if entry.get("backend") != "software":
            continue
        tname = str(entry.get("target_name", ""))
        if not tname.startswith("Gallery_SubPage_") or tname in seen:
            continue
        seen.add(tname)
        page = tname[len("Gallery_SubPage_"):]
        sw_cmd = str(entry.get("command", ""))
        gpu_entry = gpu_by_target.get(tname)
        gpu_cmd = str(gpu_entry.get("command", "")) if gpu_entry else ""
        src_flag, src_rel = _parse_capture_source_arg(
            sw_cmd, f"Samples/Gallery/Data/Samples/{page}.xaml"
        )
        targets.append(
            {
                "page": page,
                "target_name": tname,
                "source_flag": src_flag,
                "source_rel": src_rel,
                "width": int(entry.get("width", 1280)),
                "height": int(entry.get("height", 720)),
                "sw_frames": _parse_capture_frames(sw_cmd, 15),
                "gpu_frames": _parse_capture_frames(gpu_cmd, _parse_capture_frames(sw_cmd, 15)),
                "sw_ppm_path": str(entry.get("ppm_path", "")),
                "gpu_ppm_path": str(gpu_entry.get("ppm_path", "")) if gpu_entry else "",
            }
        )
    return targets


def select_runnable_backends(
    ctx: Dict[str, Any],
    supported: Sequence[str],
) -> Tuple[List[str], List[str]]:
    requested = [str(b).strip().lower() for b in ctx.get("requested_backends", supported)]
    req_set = set(requested)
    caps: Dict[str, Any] = ctx.get("caps", {})

    runnable: List[str] = []
    unavailable_sdk: List[str] = []
    for raw_b in supported:
        b = raw_b.strip().lower()
        if b not in req_set:
            continue
        if b == "sw":
            runnable.append(b)
        elif b == "gl":
            if caps.get("opengl32_dll", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "d3d11":
            if caps.get("d3d11_dll", False) and caps.get("dxgi_dll", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "d3d12":
            if caps.get("d3d12_dll", False) and caps.get("dxgi_dll", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "vk":
            if caps.get("vulkan_dll", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "mtl":
            if caps.get("is_apple", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "webgl2":
            if caps.get("emsdk", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        elif b == "wgpu":
            if caps.get("webgpu_sdk", False) or caps.get("emsdk", False):
                runnable.append(b)
            else:
                unavailable_sdk.append(b)
        else:
            unavailable_sdk.append(b)
    return (runnable, unavailable_sdk)


def _extract_git_status_path(status_line: str) -> str:
    # Format: "XY path" or "XY old -> new"
    body = status_line[3:].strip() if len(status_line) > 3 else status_line.strip()
    if " -> " in body:
        body = body.split(" -> ", 1)[1].strip()
    return body.strip('"').replace("\\", "/")


def check_git_dirty_preserved(
    repo_dir: Path,
    manifest: Dict[str, Any],
    gamepack_dir: Optional[Path] = DEFAULT_GAMEPACK_DIR,
) -> Tuple[bool, str]:
    proc = subprocess.run(
        ["git", "-C", str(repo_dir), "status", "--short", "--untracked-files=normal"],
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=20,
    )
    if proc.returncode != 0:
        return (False, f"git status failed on {repo_dir}: {proc.stderr.strip()}")

    current_paths = {_extract_git_status_path(ln) for ln in proc.stdout.splitlines() if ln.strip()}
    baseline_entries = manifest.get("git_status_before", [])
    missing_dirty: List[str] = []
    for line in baseline_entries:
        rel = _extract_git_status_path(line)
        # Note: if a directory was modified/untracked, check exact or prefix match
        if rel not in current_paths and not any(cp.startswith(rel) for cp in current_paths):
            missing_dirty.append(rel)

    if missing_dirty:
        return (False, f"Baseline pre-existing dirty files missing/reverted: {', '.join(missing_dirty)}")

    if gamepack_dir is not None and gamepack_dir.is_dir():
        gp_proc = subprocess.run(
            ["git", "-C", str(gamepack_dir), "status", "--short"],
            capture_output=True,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=20,
        )
        if gp_proc.returncode != 0:
            return (False, f"git status failed on {gamepack_dir}: {gp_proc.stderr.strip()}")
        gp_dirty = [ln.strip() for ln in gp_proc.stdout.splitlines() if ln.strip()]
        if gp_dirty:
            return (False, f"Realscript-Gamepack has unexpected modifications: {', '.join(gp_dirty[:5])}")

    return (
        True,
        f"all {len(baseline_entries)} baseline dirty entries preserved; Realscript-Gamepack clean",
    )


def _try_load_windll(name: str) -> bool:
    if sys.platform != "win32":
        return False
    try:
        ctypes.WinDLL(name)
        return True
    except OSError:
        return False


def _probe_vulkan_version() -> Optional[str]:
    if sys.platform != "win32":
        return None
    try:
        vk = ctypes.WinDLL("vulkan-1.dll")
        fn = getattr(vk, "vkEnumerateInstanceVersion", None)
        if fn is None:
            return "1.0.x"
        fn.argtypes = [ctypes.POINTER(ctypes.c_uint32)]
        fn.restype = ctypes.c_int32
        ver = ctypes.c_uint32(0)
        rc = fn(ctypes.byref(ver))
        if rc == 0:
            v = ver.value
            major = (v >> 22) & 0x7F
            minor = (v >> 12) & 0x3FF
            patch = v & 0xFFF
            return f"{major}.{minor}.{patch}"
        return "present"
    except OSError:
        return None


def probe_runtime_capabilities() -> Dict[str, Any]:
    vk_ver = _probe_vulkan_version()
    emsdk_env = bool(os.environ.get("EMSDK"))
    emcc_path = shutil.which("emcc") or shutil.which("emcc.bat")
    emsdk_ok = emsdk_env or bool(emcc_path)

    webgpu_env = bool(os.environ.get("WEBGPU_SDK") or os.environ.get("DAWN_DIR"))
    wgpu_dll = _try_load_windll("wgpu_native.dll") or _try_load_windll("webgpu_dawn.dll")
    webgpu_header = any(
        p.is_file()
        for p in (
            REPO_ROOT / "include" / "webgpu" / "webgpu.h",
            REPO_ROOT / "third_party" / "webgpu" / "webgpu.h",
        )
    )
    webgpu_ok = webgpu_env or wgpu_dll or webgpu_header

    return {
        "platform": sys.platform,
        "is_apple": sys.platform == "darwin",
        "d3d11_dll": _try_load_windll("d3d11.dll"),
        "d3d12_dll": _try_load_windll("d3d12.dll"),
        "d3d12_debug_layer": _try_load_windll("d3d12SDKLayers.dll"),
        "dxgi_dll": _try_load_windll("dxgi.dll"),
        "opengl32_dll": _try_load_windll("opengl32.dll"),
        "vulkan_dll": vk_ver is not None,
        "vulkan_version": vk_ver,
        "emsdk": emsdk_ok,
        "webgpu_sdk": webgpu_ok,
    }


def run_cli_command(
    args: Sequence[str],
    cwd: Optional[Path] = None,
    env: Optional[Dict[str, str]] = None,
    timeout: int = 60,
) -> Tuple[int, str, str, str]:
    cmd_str = _format_cmd(args)
    run_env = os.environ.copy() if env is None else dict(env)
    proc = subprocess.run(
        [str(a) for a in args],
        cwd=str(cwd) if cwd is not None else None,
        env=run_env,
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
        timeout=timeout,
    )
    return (proc.returncode, proc.stdout, proc.stderr, cmd_str)


def cli_supports_flag(exe_path: Path, flag: str, timeout: int = 15) -> Tuple[bool, str, str]:
    if not exe_path.is_file():
        return (False, f"Binary not found: {exe_path}", str(exe_path))
    rc, stdout, stderr, cmd = run_cli_command([str(exe_path), "--help"], timeout=timeout)
    text = f"{stdout}\n{stderr}"
    if rc != 0:
        return (False, f"--help exited {rc}: {text.strip()[:300]}", cmd)
    if flag not in text:
        return (False, f"{exe_path.name} --help does not advertise '{flag}'", cmd)
    return (True, f"{exe_path.name} supports {flag}", cmd)


def scan_headers_for_patterns(
    root_dir: Path,
    patterns: Sequence[str],
    extensions: Tuple[str, ...] = (".h", ".hpp", ".hxx"),
) -> List[str]:
    hits: List[str] = []
    if not root_dir.is_dir():
        return hits
    regexes = [re.compile(p) for p in patterns]
    for p in sorted(root_dir.rglob("*")):
        if not p.is_file() or p.suffix.lower() not in extensions:
            continue
        text = p.read_text(encoding="utf-8", errors="replace")
        for idx, line in enumerate(text.splitlines(), 1):
            stripped = line.strip()
            if stripped.startswith("//") or stripped.startswith("/*") or stripped.startswith("*"):
                continue
            for rx in regexes:
                if rx.search(line):
                    hits.append(f"{p.relative_to(REPO_ROOT)}:{idx}: {stripped[:120]}")
    return hits


_CPP_COMMENT_OR_STRING_RX = re.compile(
    r'(?:u8|u|U|L)?R"(?P<delim>[A-Za-z0-9_]{0,16})\([\s\S]*?\)(?P=delim)"'
    r'|(?:u8|u|U|L)?"(?:\\.|[^"\\])*"'
    r'|(?:u8|u|U|L)?\'(?:\\.|[^\'\\])*\''
    r'|/\*[\s\S]*?\*/'
    r'|//[^\n]*'
)


def _strip_cpp_comments_preserve_lines(text: str) -> str:
    def _repl(m: re.Match[str]) -> str:
        return "".join("\n" if ch == "\n" else " " for ch in m.group(0))
    return _CPP_COMMENT_OR_STRING_RX.sub(_repl, text)


def scan_namespace_aero_prefix_violations(include_aero_dir: Path) -> List[str]:
    # Per R2: C++ interfaces/types inside namespace aero must NOT carry redundant Aero prefix
    # (except legacy AeroAppHost / AeroCompilerV3 / AeroV3* / AeroStdlib* / AeroGL* / AeroVertex / AeroPrimType / AeroSdfPrimMode).
    forbidden_decl = re.compile(
        r"\b(?:class|struct|enum(?:\s+class)?|using)\s+Aero(?:"
        r"IRenderDevice|IView|IRenderer|IStreamProvider|ITextureProvider|"
        r"IFontProvider|IAudioProvider|IAllocator|IDisplaySurface|IRenderContext|GamePackBridge|"
        r"RenderDevice|View|Renderer|TextureProvider|StreamProvider|FontProvider|AudioProvider|"
        r"Allocator|DisplaySurface|RenderContext|UiDataBus|BackendKind|TextureFormat|"
        r"DeviceCaps|NativeTextureHandle|NativeCommandContext|RenderFramePacket|UploadRing|"
        r"D3D11RenderDevice|D3D12RenderDevice|VulkanRenderDevice|GlRenderDevice|"
        r"WebGl2RenderDevice|WebGpuRenderDevice|MetalRenderDevice|SoftwareRenderDevice"
        r")\b"
    )
    ns_aero_rx = re.compile(r"\bnamespace\s+aero\b")
    hits: List[str] = []
    if not include_aero_dir.is_dir():
        return hits
    for p in sorted(include_aero_dir.rglob("*.hpp")):
        raw = p.read_text(encoding="utf-8", errors="replace")
        cleaned = _strip_cpp_comments_preserve_lines(raw)
        if not ns_aero_rx.search(cleaned):
            continue
        for idx, line in enumerate(cleaned.splitlines(), 1):
            if forbidden_decl.search(line):
                try:
                    disp = str(p.relative_to(REPO_ROOT))
                except ValueError:
                    disp = str(p)
                hits.append(f"{disp}:{idx}: {line.strip()[:120]}")
    return hits
