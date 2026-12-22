#!/usr/bin/env python3
"""Build JiYuBlind from an isolated copy of the working tree with a chosen toolset.

Never touches the working copy and never signs or publishes anything.
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_ROOT = os.path.join(REPO, "NoMoreCapture-main")
VCVARS = r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat"
MSBUILD = r"C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe"


import run_tests

# Resolve vcvars and normalise environment key case through the shared runner
# helper; Windows environment names are case-insensitive.
def vcvars_env():
    return run_tests.vcvars_env("x64")["env"]


def find_msbuild():
    candidates = [MSBUILD]
    try:
        bat = run_tests.find_vcvars("x64")
        root = os.path.abspath(os.path.join(os.path.dirname(bat), "..", "..", ".."))
        candidates.append(os.path.join(root, "MSBuild", "Current", "Bin", "MSBuild.exe"))
    except run_tests.ToolError:
        pass
    for cand in candidates:
        if cand and os.path.exists(cand):
            return cand
    raise run_tests.ToolError("cannot locate MSBuild.exe")


def copy_tree(dst):
    if os.path.exists(dst):
        shutil.rmtree(dst)
    ignore = shutil.ignore_patterns(
        "Release", "Debug", "x64", "x86", ".vs", "*.obj", "*.pdb", "*.ilk",
        "*.idb", "*.iobj", "*.ipdb", "*.aps", "*.log", "payload_out",
        "payload32.bin", "payload64.bin")
    shutil.copytree(SRC_ROOT, dst, ignore=ignore)


def build(platform, workdir, toolset, logdir):
    proj = os.path.join(workdir, "NoMoreCapture", "NoMoreCapture.vcxproj")
    env = vcvars_env()
    msbuild = find_msbuild()
    os.makedirs(logdir, exist_ok=True)
    logpath = os.path.join(logdir, f"build_{platform}_{toolset}.log")
    cmd = [
        msbuild, proj, "/nologo", "/m", "/v:minimal",
        f"/p:Configuration=Release", f"/p:Platform={platform}",
        f"/p:PlatformToolset={toolset}",
    ]
    p = subprocess.run(cmd, env=env, capture_output=True)
    try:
        out_text = p.stdout.decode("utf-8")
        err_text = p.stderr.decode("utf-8")
    except UnicodeDecodeError:
        out_text = p.stdout.decode("mbcs", errors="replace")
        err_text = p.stderr.decode("mbcs", errors="replace")
    text = out_text + "\n" + err_text
    with open(logpath, "w", encoding="utf-8") as f:
        f.write(text)
    exe = os.path.join(workdir, "NoMoreCapture", "x64" if platform == "x64" else "", "Release", "JiYuBlind.exe")
    print(f"=== {platform} toolset={toolset} rc={p.returncode} log={logpath}")
    if p.returncode != 0:
        print(text[-4000:])
        return False, logpath, None
    if not os.path.exists(exe):
        print("exe missing:", exe)
        print(text[-2000:])
        return False, logpath, None
    print(f"exe: {exe} ({os.path.getsize(exe)} bytes)")
    return True, logpath, exe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--platform", default="both", choices=["Win32", "x64", "both"])
    ap.add_argument("--toolset", default="v143")
    ap.add_argument("--workdir", default=None)
    ap.add_argument("--logdir", default=None)
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    workdir = args.workdir or tempfile.mkdtemp(prefix="jyb_build_")
    logdir = args.logdir or os.path.join(workdir, "logs")
    # Copy into a clean subdirectory if workdir itself is user-supplied.
    src_copy = os.path.join(workdir, "NoMoreCapture-main")
    if not os.path.exists(src_copy):
        copy_tree(src_copy)
    platforms = ["Win32", "x64"] if args.platform == "both" else [args.platform]
    ok_all = True
    for platform in platforms:
        ok, logpath, exe = build(platform, src_copy, args.toolset, logdir)
        ok_all = ok_all and ok
    print(f"workdir: {src_copy}")
    if not args.keep and not args.workdir:
        # Keep logs if requested? default remove build tree to keep workspace clean.
        pass
    return 0 if ok_all else 1


if __name__ == "__main__":
    sys.exit(main())
