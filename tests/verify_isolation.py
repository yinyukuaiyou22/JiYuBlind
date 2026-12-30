#!/usr/bin/env python3
"""Verify that regression harnesses never modify a simulated caller directory.

Creates a fresh isolated caller directory containing sentinel INI files with
unique contents plus other sentinel files, records their paths and SHA-256,
then runs the relevant test binaries under four scenarios:
  normal, failure, timeout, dual-arch concurrency (plus direct standalone launch).
Every scenario must leave every sentinel path and hash unchanged and must not
create extra entries in the caller directory.  All files are synthetic; no real
user configuration or installation directory is ever touched.
"""
import argparse
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import run_tests  # noqa: E402


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def snapshot_entries(root):
    entries = {}
    for dirpath, dirnames, filenames in os.walk(root):
        rel_dir = os.path.relpath(dirpath, root)
        for name in sorted(dirnames):
            rel = os.path.normpath(os.path.join(rel_dir, name))
            entries["D:" + rel.replace("\\", "/")] = "dir"
        for name in sorted(filenames):
            p = os.path.join(dirpath, name)
            rel = os.path.normpath(os.path.join(rel_dir, name)).replace("\\", "/")
            entries["F:" + rel] = sha256_file(p)
    return entries


def make_sentinels(root):
    os.makedirs(root, exist_ok=True)
    # Unique synthetic content; both INI names are the ones the old bug deleted.
    files = {
        "JiYuBlind.ini": (
            "; synthetic sentinel - do not use\r\n"
            "[Config]\r\nSentinel=JYB-SENTINEL-NEW-7f3a91\r\nScale=123\r\n"
            "[Telemetry]\r\nKey=FAKE-SENTINEL-KEY-NEW\r\n"
        ).encode("utf-8"),
        "NoMoreCapture.ini": (
            "; synthetic legacy sentinel - do not use\r\n"
            "[Config]\r\nSentinel=JYB-SENTINEL-OLD-4c2b88\r\nScale=77\r\n"
            "[Guard]\r\nLastArmed=0\r\n"
        ).encode("utf-8"),
        "sentinel-note.txt": b"SENTINEL OTHER FILE 5e1d0c - synthetic only\n",
        "sentinel-data.bin": bytes(range(256)) * 4,
    }
    for name, data in files.items():
        with open(os.path.join(root, name), "wb") as f:
            f.write(data)
    return snapshot_entries(root)


def run_exe(exe, cwd, temp_dir, timeout=None):
    env = {}
    for k, v in os.environ.items():
        env[k.upper()] = str(v)
    env["TEMP"] = temp_dir
    env["TMP"] = temp_dir
    env["TMPDIR"] = temp_dir
    # Always give the child a private LOCALAPPDATA.  In the failure scenario
    # temp_dir is a regular file (so TEMP creation fails); use a sibling
    # directory instead of inheriting the real user LOCALAPPDATA.
    if os.path.isdir(temp_dir):
        local = os.path.join(temp_dir, "localappdata")
    else:
        local = temp_dir + "_localappdata"
    os.makedirs(local, exist_ok=True)
    env["LOCALAPPDATA"] = local
    t0 = time.monotonic()
    proc = None
    try:
        proc = subprocess.Popen([exe], cwd=cwd, env=env,
                                stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out_b, err_b = proc.communicate(timeout=timeout)
        return {
            "returncode": proc.returncode,
            "timed_out": False,
            "stdout": out_b.decode("utf-8", errors="replace")[-2000:],
            "stderr": err_b.decode("utf-8", errors="replace")[-2000:],
            "elapsed": round(time.monotonic() - t0, 2),
        }
    except subprocess.TimeoutExpired:
        run_tests.kill_process_tree(proc)
        try:
            out_b, err_b = proc.communicate(timeout=5)
        except Exception:
            out_b, err_b = b"", b""
        return {
            "returncode": None,
            "timed_out": True,
            "stdout": out_b.decode("utf-8", errors="replace")[-2000:],
            "stderr": err_b.decode("utf-8", errors="replace")[-2000:],
            "elapsed": round(time.monotonic() - t0, 2),
        }


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=None, help="directory for report and logs")
    ap.add_argument("--keep", action="store_true")
    args = ap.parse_args()
    evidence_dir = args.out or tempfile.mkdtemp(prefix="jyb_isolation_evidence_")
    os.makedirs(evidence_dir, exist_ok=True)
    work = tempfile.mkdtemp(prefix="jyb_isolation_work_")
    caller = os.path.join(work, "simulated_caller")
    build_dir = os.path.join(work, "built")
    os.makedirs(build_dir)
    sentinel_before = make_sentinels(caller)
    report = {
        "started": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "caller_dir": caller,
        "sentinel_before": sentinel_before,
        "scenarios": [],
    }
    log_lines = []

    def log(s):
        print(s)
        log_lines.append(s)

    def check_sentinels():
        return snapshot_entries(caller) == sentinel_before

    def add_scenario(name, detail, ok_expected_rc, timed_out_expected=False):
        after_ok = check_sentinels()
        ok = after_ok
        if timed_out_expected:
            ok = ok and detail["timed_out"]
        elif ok_expected_rc == "zero":
            ok = ok and (not detail["timed_out"]) and detail["returncode"] == 0
        elif ok_expected_rc == "nonzero":
            ok = ok and (not detail["timed_out"]) and detail["returncode"] not in (0, None)
        report["scenarios"].append({
            "name": name,
            "ok": bool(ok),
            "sentinels_unchanged": bool(after_ok),
            "detail": detail,
        })
        log(f"{'PASS' if ok else 'FAIL'} scenario={name} rc={detail['returncode']} "
            f"timeout={detail['timed_out']} elapsed={detail['elapsed']}s sentinels_unchanged={after_ok}")
        if not after_ok:
            log("  expected: " + json.dumps(sentinel_before, ensure_ascii=False, sort_keys=True))
            log("  actual:   " + json.dumps(snapshot_entries(caller), ensure_ascii=False, sort_keys=True))
        return ok

    all_ok = True
    try:
        # Build the test binaries used by the sentinel scenarios.
        need = [("config", "x64"), ("config", "x86"), ("diag", "x64"), ("diag", "x86"),
                ("update", "x64")]
        exes = {}
        for name, arch in need:
            try:
                pre = run_tests.preflight(arch, [name])
                exes[(name, arch)] = run_tests.build_test(name, arch, build_dir, pre)
                log(f"BUILT {name} {arch} -> {exes[(name, arch)]}")
            except run_tests.ToolError as e:
                log(f"BUILD_BLOCKED {name} {arch}: {e}")
                report["scenarios"].append({
                    "name": f"build_{name}_{arch}",
                    "ok": False,
                    "sentinels_unchanged": check_sentinels(),
                    "detail": {"error": str(e)},
                })
                all_ok = False

        # 1) Normal completion: config/diag/update run from the simulated caller
        #    directory (cwd) with isolated TEMP/TMP per program.
        for name, arch in [("config", "x64"), ("diag", "x64"), ("update", "x64"),
                           ("config", "x86"), ("diag", "x86")]:
            exe = exes.get((name, arch))
            if not exe:
                continue
            temp = os.path.join(work, f"normal_{name}_{arch}_temp")
            os.makedirs(temp, exist_ok=True)
            d = run_exe(exe, caller, temp)
            all_ok = add_scenario(f"normal_{name}_{arch}", d, "zero") and all_ok

        # 2) Failure: TEMP points at a regular file so the test cannot create its
        #    own temp dir; it must exit non-zero and still not touch the caller.
        exe = exes.get(("config", "x64"))
        if exe:
            bad_temp = os.path.join(work, "blocked_temp_file")
            with open(bad_temp, "wb") as f:
                f.write(b"not a directory")
            d = run_exe(exe, caller, bad_temp)
            all_ok = add_scenario("failure_config_x64", d, "nonzero") and all_ok

        # 3) Timeout: kill diag test while its worker threads are running.
        exe = exes.get(("diag", "x64"))
        if exe:
            temp = os.path.join(work, "timeout_diag_temp")
            os.makedirs(temp, exist_ok=True)
            d = run_exe(exe, caller, temp, timeout=0.2)
            all_ok = add_scenario("timeout_diag_x64", d, None, timed_out_expected=True) and all_ok

        # 4) Dual-arch concurrency: x64 and x86 run simultaneously from the same
        #    simulated caller directory with separate temp dirs.
        c64, c86 = exes.get(("config", "x64")), exes.get(("config", "x86"))
        if c64 and c86:
            t64 = os.path.join(work, "concurrent_config_x64_temp")
            t86 = os.path.join(work, "concurrent_config_x86_temp")
            os.makedirs(t64, exist_ok=True)
            os.makedirs(t86, exist_ok=True)
            env64 = {k.upper(): str(v) for k, v in os.environ.items()}
            env86 = dict(env64)
            env64.update({"TEMP": t64, "TMP": t64, "TMPDIR": t64,
                          "LOCALAPPDATA": os.path.join(t64, "localappdata")})
            env86.update({"TEMP": t86, "TMP": t86, "TMPDIR": t86,
                          "LOCALAPPDATA": os.path.join(t86, "localappdata")})
            os.makedirs(env64["LOCALAPPDATA"], exist_ok=True)
            os.makedirs(env86["LOCALAPPDATA"], exist_ok=True)
            p64 = subprocess.Popen([c64], cwd=caller, env=env64, stdout=subprocess.PIPE,
                                    stderr=subprocess.PIPE)
            p86 = subprocess.Popen([c86], cwd=caller, env=env86, stdout=subprocess.PIPE,
                                   stderr=subprocess.PIPE)
            conc_timeout = False
            o64 = e64 = o86 = e86 = b""
            try:
                o64, e64 = p64.communicate(timeout=120)
                o86, e86 = p86.communicate(timeout=120)
            except subprocess.TimeoutExpired:
                conc_timeout = True
                run_tests.kill_process_tree(p64)
                run_tests.kill_process_tree(p86)
                try:
                    o64, e64 = p64.communicate(timeout=5)
                except Exception:
                    o64, e64 = b"", b""
                try:
                    o86, e86 = p86.communicate(timeout=5)
                except Exception:
                    o86, e86 = b"", b""
            after_ok = check_sentinels()
            ok = (after_ok and not conc_timeout
                  and p64.returncode == 0 and p86.returncode == 0)
            report["scenarios"].append({
                "name": "concurrent_config_x64_x86",
                "ok": bool(ok),
                "sentinels_unchanged": bool(after_ok),
                "detail": {
                    "timed_out": conc_timeout,
                    "returncode_x64": p64.returncode,
                    "returncode_x86": p86.returncode,
                    "stdout_x64": o64.decode("utf-8", errors="replace")[-1000:],
                    "stdout_x86": o86.decode("utf-8", errors="replace")[-1000:],
                },
            })
            log(f"{'PASS' if ok else 'FAIL'} scenario=concurrent_config_x64_x86 "
                f"timeout={conc_timeout} rc64={p64.returncode} rc86={p86.returncode} "
                f"sentinels_unchanged={after_ok}")
            all_ok = all_ok and ok

        # 5) Direct standalone launch (no runner): invoke each exe directly with
        #    the simulated caller directory as cwd and isolated TEMP/TMP.
        for name, arch in [("config", "x64"), ("config", "x86")]:
            exe = exes.get((name, arch))
            if not exe:
                continue
            temp = os.path.join(work, f"standalone_{name}_{arch}_temp")
            os.makedirs(temp, exist_ok=True)
            d = run_exe(exe, caller, temp)
            all_ok = add_scenario(f"standalone_{name}_{arch}", d, "zero") and all_ok
    finally:
        report["finished"] = time.strftime("%Y-%m-%dT%H:%M:%S")
        report["all_ok"] = bool(all_ok)
        report["sentinel_after"] = snapshot_entries(caller) if os.path.isdir(caller) else {}
        with open(os.path.join(evidence_dir, "isolation_report.json"), "w", encoding="utf-8") as f:
            json.dump(report, f, ensure_ascii=False, indent=2)
        with open(os.path.join(evidence_dir, "isolation.log"), "w", encoding="utf-8") as f:
            f.write("\n".join(log_lines) + "\n")
        log(f"report: {os.path.join(evidence_dir, 'isolation_report.json')}")
        if not args.keep:
            run_tests.safe_rmtree(work)
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
