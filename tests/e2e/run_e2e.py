from __future__ import annotations

import argparse
import concurrent.futures
import importlib
import json
import os
import re
import shutil
import sys
import time
from pathlib import Path
from typing import Any, Dict, List, Optional, Sequence, Tuple

E2E_DIR = Path(__file__).resolve().parent
if str(E2E_DIR) not in sys.path:
    sys.path.insert(0, str(E2E_DIR))

from e2e_common import (  # noqa: E402
    AeroPaths,
    REPO_ROOT,
    load_baseline_manifest,
    probe_runtime_capabilities,
    resolve_aero_paths,
)
from test_catalog import (  # noqa: E402
    VALID_STATUSES,
    TestCase,
    TestResult,
    validate_catalog,
)

VALID_BACKENDS: Tuple[str, ...] = (
    "sw",
    "gl",
    "webgl2",
    "wgpu",
    "d3d11",
    "d3d12",
    "vk",
    "mtl",
)


def _write_error_json(
    json_out_path: Optional[Path],
    err_msg: str,
    tier_arg: str = "",
    loaded_tiers: Optional[List[int]] = None,
) -> None:
    if json_out_path is None:
        return
    try:
        json_out_path.parent.mkdir(parents=True, exist_ok=True)
        payload: Dict[str, Any] = {
            "error": err_msg,
            "tier": tier_arg,
            "loaded_tiers": loaded_tiers or [],
            "summary": {"total": 0, "passed": 0, "failed": 1, "skipped_unavailable_sdk": 0},
            "results": [],
        }
        json_out_path.write_text(json.dumps(payload, indent=2), encoding="utf-8")
    except Exception:
        pass


def _default_out_dir(build_dir: Path) -> Path:
    app_scratch = Path.home() / ".gemini" / "antigravity" / "scratch" / "teamwork_tmp" / "aero_e2e_out"
    if (Path.home() / ".gemini" / "antigravity").is_dir():
        return app_scratch
    broot = build_dir.parent if build_dir.name in ("Release", "Debug", "RelWithDebInfo", "MinSizeRel") else build_dir
    return broot / "e2e_out"


def _load_tier_tests(
    tier_arg: str,
) -> Tuple[List[TestCase], List[int], List[str], Optional[str]]:
    tier_modules = {
        1: ("tier1_feature_coverage", True),
        2: ("tier2_boundary_negative", True),
        3: ("tier3_pairwise", False),
        4: ("tier4_workloads", False),
    }

    if tier_arg == "all":
        requested = [1, 2, 3, 4]
    else:
        requested = [int(tier_arg)]

    all_tests: List[TestCase] = []
    loaded_tiers: List[int] = []
    info_notes: List[str] = []

    for tier_num in requested:
        mod_name, _mandatory = tier_modules[tier_num]
        try:
            mod = importlib.import_module(mod_name)
        except ModuleNotFoundError as exc:
            if exc.name == mod_name:
                if tier_arg != "all":
                    return (
                        [],
                        [],
                        info_notes,
                        f"Requested --tier {tier_num} but module '{mod_name}.py' is not implemented yet.",
                    )
                info_notes.append(f"[INFO] Optional {mod_name}.py not present yet; skipping Tier {tier_num}.")
                continue
            return ([], [], info_notes, f"Failed importing {mod_name}: {exc}")
        except Exception as exc:
            return ([], [], info_notes, f"Error loading {mod_name}: {exc}")

        get_fn = getattr(mod, "get_tests", None)
        if get_fn is None:
            return ([], [], info_notes, f"Module {mod_name} missing get_tests()")
        tier_cases = list(get_fn())
        all_tests.extend(tier_cases)
        loaded_tiers.append(tier_num)

    return (all_tests, loaded_tiers, info_notes, None)


def _execute_one(
    tc: TestCase,
    ctx: Dict[str, Any],
) -> TestResult:
    t0 = time.perf_counter()
    try:
        res = tc.fn(ctx)
        if not isinstance(res, TestResult):
            raise TypeError(f"{tc.id} returned {type(res).__name__}, expected TestResult")
        if res.status not in VALID_STATUSES:
            raise ValueError(f"{tc.id} returned invalid status '{res.status}'")
        if res.duration_ms <= 0.0:
            res.duration_ms = (time.perf_counter() - t0) * 1000.0
        return res
    except Exception as exc:
        dt_ms = (time.perf_counter() - t0) * 1000.0
        return TestResult(
            id=tc.id,
            tier=tc.tier,
            feature=tc.feature,
            name=tc.name,
            status="FAIL",
            duration_ms=dt_ms,
            detail=f"Unhandled test exception ({type(exc).__name__}): {exc}",
            command="",
        )


def _parse_args(argv: Optional[Sequence[str]] = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        prog="run_e2e.py",
        description="AeroGUI2 Multi-GPU & Game Engine Integration E2E Test Runner",
    )
    parser.add_argument(
        "--tier",
        choices=("1", "2", "3", "4", "all"),
        default="all",
        help="Test tier to run (1, 2, 3, 4, or all)",
    )
    parser.add_argument(
        "--build-dir",
        type=Path,
        default=REPO_ROOT / "build" / "Release",
        help="Path to AeroGUI2 build configuration output directory (default: build/Release)",
    )
    parser.add_argument(
        "--manifest",
        type=Path,
        default=None,
        help="Path to golden baseline_manifest.json",
    )
    parser.add_argument(
        "--backends",
        type=str,
        default=None,
        help=(
            "Comma-separated backend filter for backend-tagged checks "
            f"(valid: {','.join(VALID_BACKENDS)}). Backend-agnostic tests remain included."
        ),
    )
    parser.add_argument(
        "--filter",
        type=str,
        default=None,
        help="Regex filter applied to test id, feature, or name",
    )
    parser.add_argument(
        "--jobs",
        type=int,
        default=4,
        help="Parallel worker threads (default: 4)",
    )
    parser.add_argument(
        "--out-dir",
        type=Path,
        default=None,
        help="Isolated output directory for compiled probes, PPMs, and logs",
    )
    parser.add_argument(
        "--json",
        type=Path,
        default=None,
        help="Write structured JSON test report to this path",
    )
    parser.add_argument(
        "--list",
        action="store_true",
        help="List matching test cases and exit 0",
    )
    return parser.parse_args(argv)


def main(argv: Optional[Sequence[str]] = None) -> int:
    t_start = time.perf_counter()
    json_out_path: Optional[Path] = None
    try:
        args = _parse_args(argv)
        json_out_path = args.json
        jobs = max(1, int(args.jobs))
        paths: AeroPaths = resolve_aero_paths(build_dir=args.build_dir)
        out_dir: Path = (args.out_dir if args.out_dir is not None else _default_out_dir(paths.build_dir)).resolve()

        tests, loaded_tiers, info_notes, load_err = _load_tier_tests(args.tier)
        for note in info_notes:
            print(note, file=sys.stderr)
        if load_err is not None:
            print(f"[ERROR] {load_err}", file=sys.stderr)
            _write_error_json(json_out_path, load_err, tier_arg=args.tier, loaded_tiers=loaded_tiers)
            return 1

        if loaded_tiers:
            cat_ok, cat_errs = validate_catalog(tests, check_tiers=loaded_tiers)
            if not cat_ok:
                for err in cat_errs:
                    print(f"[CATALOG ERROR] {err}", file=sys.stderr)
                _write_error_json(
                    json_out_path,
                    "Catalog validation failed: " + "; ".join(cat_errs),
                    tier_arg=args.tier,
                    loaded_tiers=loaded_tiers,
                )
                return 1

        explicit_backend_filter = args.backends is not None
        if explicit_backend_filter:
            requested_backends = [b.strip().lower() for b in args.backends.split(",") if b.strip()]
            if not requested_backends:
                raise ValueError("--backends cannot be empty")
            invalid_backends = [b for b in requested_backends if b not in VALID_BACKENDS]
            if invalid_backends:
                raise ValueError(
                    f"Unknown backend(s) in --backends: {', '.join(invalid_backends)} "
                    f"(valid: {', '.join(VALID_BACKENDS)})"
                )
            req_set = set(requested_backends)
            tests = [
                tc
                for tc in tests
                if not tc.backends or any(b.lower() in req_set for b in tc.backends)
            ]
        else:
            requested_backends = list(VALID_BACKENDS)

        if args.filter:
            rx = re.compile(args.filter, re.IGNORECASE)
            tests = [
                tc
                for tc in tests
                if rx.search(tc.id) or rx.search(tc.feature) or rx.search(tc.name)
            ]

        if args.list:
            for tc in tests:
                btag = f" [{tc.boundary}]" if tc.boundary else ""
                bktag = f" [backends={','.join(tc.backends)}]" if tc.backends else ""
                print(f"{tc.id}\tT{tc.tier}\t{tc.feature}\t{tc.name}{btag}{bktag}")
            print(f"Total listed: {len(tests)}")
            return 0

        manifest_path, manifest = load_baseline_manifest(args.manifest)
        caps = probe_runtime_capabilities()

        for sub in ("probes", "ppms", "logs", "work"):
            (out_dir / sub).mkdir(parents=True, exist_ok=True)

        ctx: Dict[str, Any] = {
            "paths": paths,
            "out_dir": out_dir,
            "manifest_path": manifest_path,
            "manifest": manifest,
            "caps": caps,
            "requested_backends": requested_backends,
            "explicit_backend_filter": explicit_backend_filter,
        }

        try:
            results_by_idx: List[Optional[TestResult]] = [None] * len(tests)
            if jobs == 1 or len(tests) <= 1:
                for idx, tc in enumerate(tests):
                    results_by_idx[idx] = _execute_one(tc, ctx)
            else:
                with concurrent.futures.ThreadPoolExecutor(max_workers=jobs) as pool:
                    fut_map = {
                        pool.submit(_execute_one, tc, ctx): idx
                        for idx, tc in enumerate(tests)
                    }
                    for fut in concurrent.futures.as_completed(fut_map):
                        idx = fut_map[fut]
                        results_by_idx[idx] = fut.result()
        finally:
            work_root = out_dir / "work"
            if work_root.is_dir():
                shutil.rmtree(work_root, ignore_errors=True)
            ppms_root = out_dir / "ppms"
            if ppms_root.is_dir():
                shutil.rmtree(ppms_root, ignore_errors=True)

        results: List[TestResult] = [r for r in results_by_idx if r is not None]
        passed = sum(1 for r in results if r.status == "PASS")
        failed = sum(1 for r in results if r.status == "FAIL")
        skipped = sum(1 for r in results if r.status == "SKIP_UNAVAILABLE_SDK")
        total_ms = (time.perf_counter() - t_start) * 1000.0

        for r in results:
            if r.status != "PASS":
                print(f"[{r.status}] {r.id} ({r.feature}) {r.name}: {r.detail}")
            else:
                print(f"[PASS] {r.id} ({r.feature}) {r.name} ({r.duration_ms:.1f} ms)")

        print(
            f"\nSummary: total={len(results)} passed={passed} failed={failed} "
            f"skipped_unavailable_sdk={skipped} elapsed_ms={total_ms:.1f}"
        )

        report = {
            "tier": args.tier,
            "loaded_tiers": loaded_tiers,
            "build_dir": str(paths.build_dir),
            "manifest_path": str(manifest_path),
            "out_dir": str(out_dir),
            "requested_backends": requested_backends,
            "capabilities": caps,
            "summary": {
                "total": len(results),
                "passed": passed,
                "failed": failed,
                "skipped_unavailable_sdk": skipped,
                "elapsed_ms": round(total_ms, 2),
            },
            "results": [r.to_dict() for r in results],
        }
        if json_out_path is not None:
            json_out_path.parent.mkdir(parents=True, exist_ok=True)
            json_out_path.write_text(json.dumps(report, indent=2), encoding="utf-8")

        return 0 if failed == 0 else 1
    except Exception as exc:
        err_msg = f"Runner fatal error ({type(exc).__name__}): {exc}"
        print(f"[ERROR] {err_msg}", file=sys.stderr)
        _write_error_json(json_out_path, err_msg)
        return 1


if __name__ == "__main__":
    sys.exit(main())
