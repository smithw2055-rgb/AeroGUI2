#!/usr/bin/env python3
"""
Precompile AeroGUI2 Samples into self-contained .arbc (ARB2 + embedded ARPK) bundles
for the Emscripten WebGL2 Wasm Sample Runner, generate manifest.json, and optionally serve locally.
"""

from __future__ import annotations

import argparse
import concurrent.futures
import functools
import http.server
import json
import os
import shutil
import socketserver
import subprocess
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

REPO_ROOT = Path(__file__).resolve().parents[2]
SAMPLES_ROOT = REPO_ROOT / "Samples"
RUNNER_HTML = Path(__file__).resolve().parent / "index.html"

DEFAULT_SHOWCASE_SAMPLES: List[str] = [
    "HelloWorld",
    "Buttons",
    "Gallery",
    "Inventory",
    "DataBinding",
    "Login",
    "QuestLog",
    "Scoreboard",
    "TicTacToe",
    "BackgroundBlur",
    "BrushShaders",
    "CustomAnimation",
    "CustomControl",
    "CustomRender",
    "Localization",
    "Menu3D",
    "Rive",
    "UserControl",
    "VideoEffect",
    "WpfQuickStart",
]

SAMPLE_VIEWPORTS: Dict[str, Tuple[int, int]] = {
    "HelloWorld": (960, 600),
    "Buttons": (1000, 640),
    "Gallery": (1280, 760),
    "Inventory": (1280, 720),
    "DataBinding": (1000, 680),
    "Login": (1000, 640),
    "QuestLog": (1280, 720),
    "Scoreboard": (1280, 720),
    "TicTacToe": (900, 680),
    "BackgroundBlur": (1100, 700),
    "BrushShaders": (1100, 700),
    "CustomAnimation": (1000, 640),
    "CustomControl": (1000, 640),
    "CustomRender": (1000, 640),
    "Localization": (1000, 640),
    "Menu3D": (1280, 720),
    "Rive": (1280, 720),
    "UserControl": (1000, 640),
    "VideoEffect": (1100, 700),
    "WpfQuickStart": (1100, 700),
}

SKIP_DIRS = {"Packages", "Theme", "GameEngineIntegration", "Integration", "IntegrationGLUT", "V3"}


def find_compiler(explicit: Optional[str]) -> Path:
    if explicit:
        p = Path(explicit).resolve()
        if p.is_file():
            return p
        raise FileNotFoundError(f"aero-compiler not found at: {p}")

    candidates = [
        REPO_ROOT / "build" / "Release" / "aero-compiler.exe",
        REPO_ROOT / "build" / "RelWithDebInfo" / "aero-compiler.exe",
        REPO_ROOT / "build" / "Debug" / "aero-compiler.exe",
        REPO_ROOT / "build" / "aero-compiler",
        REPO_ROOT / "build" / "aero-compiler.exe",
    ]
    for c in candidates:
        if c.is_file():
            return c
    raise FileNotFoundError(
        "Unable to locate desktop aero-compiler binary. Build desktop AeroGUI2 first or pass --compiler."
    )


def find_stdlib_dll(compiler_path: Path) -> Optional[Path]:
    for name in ("aerogui_stdlib.dll", "libaerogui_stdlib.so", "libaerogui_stdlib.dylib"):
        p = compiler_path.parent / name
        if p.is_file():
            return p
    return None


def find_package_dirs(compiler_path: Path) -> List[Path]:
    dirs: List[Path] = []
    for cand in (REPO_ROOT / "build" / "packages", compiler_path.parent.parent / "packages"):
        if cand.is_dir() and cand not in dirs:
            dirs.append(cand)
    return dirs


def discover_all_samples() -> List[str]:
    names: List[str] = []
    for child in sorted(SAMPLES_ROOT.iterdir()):
        if not child.is_dir() or child.name in SKIP_DIRS:
            continue
        if any(child.rglob("*.xaml")):
            names.append(child.name)
    return names


def compile_sample(
    compiler: Path,
    sample_name: str,
    out_arbc: Path,
    package_dirs: List[Path],
    cache_dir: Optional[Path] = None,
) -> Tuple[bool, str]:
    sample_dir = SAMPLES_ROOT / sample_name
    if not sample_dir.is_dir():
        return False, f"Sample directory not found: {sample_dir}"

    cmd: List[str] = [
        str(compiler),
        "--sample-dir",
        str(sample_dir),
        "--pack-baml",
        "--O2",
        "--no-cache",
        "--out-arbc",
        str(out_arbc),
    ]
    if cache_dir is not None:
        cmd.extend(["--cache-dir", str(cache_dir)])
    for pdir in package_dirs:
        cmd.extend(["--package-dir", str(pdir)])

    proc = subprocess.run(
        cmd,
        cwd=str(REPO_ROOT),
        capture_output=True,
        text=True,
        encoding="utf-8",
        errors="replace",
    )
    if proc.returncode != 0 or not out_arbc.is_file():
        err = (proc.stderr or proc.stdout or "").strip()
        return False, err or f"aero-compiler exited with code {proc.returncode}"
    return True, ""


class WasmStaticHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".wasm": "application/wasm",
        ".js": "application/javascript",
        ".mjs": "application/javascript",
        ".arbc": "application/octet-stream",
        ".arpk": "application/octet-stream",
        ".json": "application/json",
    }

    def end_headers(self) -> None:
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


def serve_directory(root_dir: Path, host: str, port: int) -> None:
    handler = functools.partial(WasmStaticHandler, directory=str(root_dir))
    socketserver.TCPServer.allow_reuse_address = True
    with socketserver.TCPServer((host, port), handler) as httpd:
        print(f"Serving AeroGUI2 WebGL2 Samples at http://{host}:{port}/")
        print("Press Ctrl+C to stop.")
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nServer stopped.")


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Precompile AeroGUI2 samples for WebGL2/Wasm runner")
    parser.add_argument("--out-dir", default=str(REPO_ROOT / "build-wasm"), help="Wasm build/output directory")
    parser.add_argument("--compiler", default=None, help="Path to desktop aero-compiler binary")
    parser.add_argument("--samples", nargs="*", default=None, help="Specific sample names to compile")
    parser.add_argument("--all", action="store_true", help="Compile all XAML samples under Samples/")
    parser.add_argument("--skip-existing", action="store_true", help="Skip samples that already have a .arbc output")
    parser.add_argument("--jobs", type=int, default=4, help="Parallel compile workers (default: 4)")
    parser.add_argument("--skip-compile", action="store_true", help="Skip .arbc compilation (e.g. serve only)")
    parser.add_argument("--serve", action="store_true", help="Start local HTTP server after compiling")
    parser.add_argument("--host", default="127.0.0.1", help="HTTP bind host (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8080, help="HTTP bind port (default: 8080)")
    args = parser.parse_args(argv)

    out_dir = Path(args.out_dir).resolve()
    samples_out_dir = out_dir / "samples"
    samples_out_dir.mkdir(parents=True, exist_ok=True)

    if RUNNER_HTML.is_file():
        shutil.copy2(RUNNER_HTML, out_dir / "index.html")

    if not args.skip_compile:
        compiler = find_compiler(args.compiler)
        package_dirs = find_package_dirs(compiler)
        cache_dir = None

        if args.samples:
            targets = list(args.samples)
        elif args.all:
            targets = discover_all_samples()
        else:
            targets = [s for s in DEFAULT_SHOWCASE_SAMPLES if (SAMPLES_ROOT / s).is_dir()]

        to_compile = []
        skipped_count = 0
        for name in targets:
            out_arbc = samples_out_dir / f"{name}.arbc"
            if args.skip_existing and out_arbc.is_file() and out_arbc.stat().st_size > 0:
                skipped_count += 1
                print(f"  [SKIP] {name:<20s} -> {out_arbc.name} ({out_arbc.stat().st_size / 1024.0:.1f} KB)")
            else:
                to_compile.append(name)

        ok_count = 0
        fail_count = 0
        workers = max(1, int(args.jobs))
        with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
            futs = {
                pool.submit(compile_sample, compiler, name, samples_out_dir / f"{name}.arbc", package_dirs, cache_dir): name
                for name in to_compile
            }
            for fut in concurrent.futures.as_completed(futs):
                name = futs[fut]
                out_arbc = samples_out_dir / f"{name}.arbc"
                ok, msg = fut.result()
                if ok:
                    size_bytes = out_arbc.stat().st_size
                    ok_count += 1
                    print(f"  [OK]   {name:<20s} -> {out_arbc.name} ({size_bytes / 1024.0:.1f} KB)", flush=True)
                else:
                    fail_count += 1
                    first_line = msg.splitlines()[0] if msg else "unknown error"
                    print(f"  [FAIL] {name:<20s} -> {first_line}", flush=True)

        # Build manifest from all available .arbc bundles in samples_out_dir
        ordered_names = [s for s in DEFAULT_SHOWCASE_SAMPLES if (samples_out_dir / f"{s}.arbc").is_file()]
        extra_names = sorted(
            p.stem for p in samples_out_dir.glob("*.arbc") if p.stem not in ordered_names
        )
        manifest_entries = []
        for name in ordered_names + extra_names:
            out_arbc = samples_out_dir / f"{name}.arbc"
            size_bytes = out_arbc.stat().st_size
            w, h = SAMPLE_VIEWPORTS.get(name, (1000, 640))
            manifest_entries.append(
                {
                    "name": name,
                    "title": f"AeroGUI {name}",
                    "url": f"samples/{name}.arbc",
                    "width": w,
                    "height": h,
                    "bytes": size_bytes,
                }
            )

        manifest_path = samples_out_dir / "manifest.json"
        manifest_path.write_text(
            json.dumps({"samples": manifest_entries}, indent=2, ensure_ascii=False) + "\n",
            encoding="utf-8",
        )
        print(
            f"Compiled {ok_count} sample(s), skipped {skipped_count}, failed {fail_count}. "
            f"Total in manifest: {len(manifest_entries)} ({manifest_path})"
        )
        if ok_count == 0 and skipped_count == 0 and fail_count > 0:
            return 1

    if args.serve:
        serve_directory(out_dir, args.host, args.port)

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
