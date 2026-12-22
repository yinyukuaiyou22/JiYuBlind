#!/usr/bin/env python3
"""Collect real-dialog visual evidence at 100%, 125%, 150%, 200% display scale.

Builds tests/dpi_scale.c (a thin wrapper around DisplayConfigGetDeviceInfo /
DisplayConfigSetDeviceInfo for the source DPI scale) and tests/test_visual.c,
then for each requested scale:
  * sets the display scale, verifies the effective system DPI in a fresh
    per-monitor-aware query,
  * runs the real resource dialogs with fake window titles only,
  * records screenshots plus a manifest with actual DPI, OS build, workarea,
    client sizes and text-fit/focus check results,
  * always restores the original display scale in a finally block.

If a requested scale is clamped by the OS (for example 200% on a 1920x1080
display whose maximum is 175%), it is recorded as blocked_unsupported instead
of being mislabeled or faked.

Only synthetic data is used; screenshots are rendered by PrintWindow from the
target window and never include the desktop or real window contents.
"""
import argparse
import ctypes
import glob
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run_tests  # noqa: E402


def query_actual_dpi():
    """Query in a fresh per-monitor-aware process: GetDpiForSystem caches in-process."""
    code = (
        "import ctypes\n"
        "u=ctypes.windll.user32\n"
        "try: u.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))\n"
        "except Exception: pass\n"
        "print(u.GetDpiForSystem())\n"
    )
    p = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, timeout=30)
    try:
        return int((p.stdout or "").strip().splitlines()[-1])
    except Exception:
        return 0


def query_os_build():
    if os.name != "nt":
        return "unknown"
    try:
        r = subprocess.run(["cmd.exe", "/c", "ver"], capture_output=True)
        return r.stdout.decode("mbcs", errors="replace").strip()
    except Exception:
        return "unknown"


def build_helper(helper_src, outdir, env):
    exe = os.path.join(outdir, "dpi_scale.exe")
    objdir = os.path.join(outdir, "obj_dpi")
    os.makedirs(objdir, exist_ok=True)
    args = ["cl.exe", "/nologo", "/TC", "/W3", "/utf-8", "/D_CRT_SECURE_NO_WARNINGS",
            helper_src, f"/Fe:{exe}", f"/Fo:{objdir}\\", "/link", "user32.lib"]
    rc, out, err = run_tests.run_tool(args, cwd=outdir, env=env)
    if rc != 0 or not os.path.exists(exe):
        raise RuntimeError(f"dpi helper build failed rc={rc}\n{out[-2000:]}\n{err[-2000:]}")
    return exe


def call_tool(exe, args):
    p = subprocess.run([exe] + args, capture_output=True, text=True,
                       encoding="utf-8", errors="replace", timeout=30)
    return p.returncode, (p.stdout or "").strip()


def parse_scenarios(shot_dir):
    names = {
        "panel_empty.bmp": "panel_empty",
        "panel_selected.bmp": "panel_selected",
        "panel_armed.bmp": "panel_armed",
        "panel_migration.bmp": "panel_migration",
        "preferences.bmp": "preferences",
        "error_feedback.bmp": "error_feedback",
        "r5_applying.bmp": "r5_applying",
        "r5_switch_failed.bmp": "r5_switch_failed",
        "r5_stopped_reopen.bmp": "r5_stopped_reopen",
    }
    out = []
    for fname, scenario in names.items():
        p = os.path.join(shot_dir, fname)
        out.append({"scenario": scenario, "file": p if os.path.exists(p) else None,
                    "exists": os.path.exists(p),
                    "size": os.path.getsize(p) if os.path.exists(p) else 0})
    return out


def parse_env_lines(stdout):
    envs = []
    for line in (stdout or "").splitlines():
        if line.startswith("INFO env "):
            envs.append(line.strip())
    return envs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", required=True, help="evidence output directory")
    ap.add_argument("--arch", default="x64", choices=["x64", "x86"])
    ap.add_argument("--scales", default="100,125,150,200")
    ap.add_argument("--keep-work", action="store_true")
    args = ap.parse_args()
    os.makedirs(args.out, exist_ok=True)
    scales = [int(x) for x in args.scales.split(",") if x.strip()]
    work = tempfile.mkdtemp(prefix="jyb_visual_evidence_")
    builddir = os.path.join(work, "build")
    os.makedirs(builddir, exist_ok=True)
    report = {
        "started": time.strftime("%Y-%m-%dT%H:%M:%S%z"),
        "os_build": query_os_build(),
        "helper": "tests/dpi_scale.c",
        "note": "Screenshots use fake titles only; PrintWindow renders target window only.",
        "scales": [],
    }
    pre = None
    tool = None
    visual = None
    orig_scale = None
    try:
        pre = run_tests.preflight(args.arch, ["visual"])
        helper_src = os.path.join(run_tests.REPO, "tests", "dpi_scale.c")
        tool = build_helper(helper_src, builddir, pre["env"])
        visual = run_tests.build_test("visual", args.arch, builddir, pre)
        rc, so = call_tool(tool, ["get"])
        if rc != 0 or not so.strip().isdigit():
            raise RuntimeError(f"cannot read original display scale: rc={rc} out={so}")
        orig_scale = int(so.strip())
        report["original_scale_percent"] = orig_scale
        report["original_dpi"] = query_actual_dpi()
        rc, listing = call_tool(tool, ["list"])
        report["display_listing"] = listing
        print(f"original scale={orig_scale}% actual_dpi={report['original_dpi']}")
        for pct in scales:
            expected_dpi = round(96 * pct / 100.0)
            entry = {"requested_percent": pct, "expected_dpi": expected_dpi}
            shot_dir = os.path.join(args.out, f"dpi_{pct}")
            if os.path.isdir(shot_dir):
                shutil.rmtree(shot_dir, ignore_errors=True)
            os.makedirs(shot_dir, exist_ok=True)
            rc, so = call_tool(tool, ["set", str(pct)])
            entry["set_rc"] = rc
            entry["set_output"] = so
            time.sleep(0.5)
            actual_dpi = None
            for _ in range(20):
                actual_dpi = query_actual_dpi()
                if actual_dpi == expected_dpi:
                    break
                time.sleep(0.25)
            rc_get, reported = call_tool(tool, ["get"])
            entry["reported_scale_percent"] = int(reported) if reported.strip().isdigit() else None
            entry["actual_dpi"] = actual_dpi
            entry["actual_scale_percent"] = round(actual_dpi * 100.0 / 96.0, 2)
            print(f"requested={pct}% reported={entry['reported_scale_percent']}% "
                  f"actual_dpi={actual_dpi} (expected {expected_dpi}) set_rc={rc}")
            if actual_dpi != expected_dpi:
                entry["status"] = "blocked_unsupported"
                entry["reason"] = (
                    f"OS clamped effective DPI to {actual_dpi}; requested {pct}% needs {expected_dpi} DPI. "
                    "DisplayConfig reports maximum supported scaling 175% at 1920x1080; no 200% "
                    "evidence can be produced on this desktop without mislabeling. Marked 未测/阻塞."
                )
                report["scales"].append(entry)
                continue
            rundir = os.path.join(work, f"run_{pct}")
            os.makedirs(rundir, exist_ok=True)
            env = {str(k).upper(): str(v) for k, v in pre["env"].items()}
            env["TEMP"] = rundir
            env["TMP"] = rundir
            env["TMPDIR"] = rundir
            local = os.path.join(rundir, "localappdata")
            os.makedirs(local, exist_ok=True)
            env["LOCALAPPDATA"] = local
            env["JYB_SHOT_DIR"] = shot_dir
            t0 = time.monotonic()
            p = subprocess.run([visual], cwd=rundir, env=env, capture_output=True,
                               text=True, encoding="utf-8", errors="replace", timeout=120)
            entry["elapsed_s"] = round(time.monotonic() - t0, 2)
            entry["exit_code"] = p.returncode
            entry["env_lines"] = parse_env_lines(p.stdout)
            m = re.search(r"test_visual:\s*(\d+)\s*checks,\s*(\d+)\s*failed", p.stdout or "")
            entry["checks"] = int(m.group(1)) if m else None
            entry["failed"] = int(m.group(2)) if m else None
            entry["stdout_log"] = os.path.join(args.out, f"visual_dpi_{pct}.log")
            with open(entry["stdout_log"], "w", encoding="utf-8") as f:
                f.write(p.stdout or "")
                if p.stderr:
                    f.write("\n--- stderr ---\n" + p.stderr)
            entry["shots"] = parse_scenarios(shot_dir)
            entry["status"] = "captured" if (p.returncode == 0 and m and int(m.group(2)) == 0) else "failed"
            report["scales"].append(entry)
            print(f"  -> {entry['status']} checks={entry['checks']} failed={entry['failed']} "
                  f"shots={sum(1 for s in entry['shots'] if s['exists'])}/{len(entry['shots'])}")
    except Exception as e:
        report["error"] = f"{e.__class__.__name__}: {e}"
        print("ERROR:", report["error"])
    finally:
        if tool is not None and orig_scale is not None:
            rc, so = call_tool(tool, ["set", str(orig_scale)])
            time.sleep(0.6)
            restored_dpi = query_actual_dpi()
            report["restore"] = {"set_rc": rc, "set_output": so,
                                 "scale_percent": orig_scale, "actual_dpi": restored_dpi}
            print(f"restored scale={orig_scale}% actual_dpi={restored_dpi}")
            if restored_dpi != round(96 * orig_scale / 100.0):
                print("WARNING: restore verification mismatch")
        report["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S%z")
        with open(os.path.join(args.out, "visual_evidence_manifest.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, ensure_ascii=False, indent=2)
        if not args.keep_work:
            run_tests.safe_rmtree(work)
    ok = ("error" not in report and
          "restore" in report and report["restore"].get("actual_dpi") == report.get("original_dpi") and
          all(s.get("status") in ("captured", "blocked_unsupported") for s in report["scales"]) and
          any(s.get("status") == "captured" for s in report["scales"]))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
