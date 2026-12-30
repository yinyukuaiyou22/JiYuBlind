#!/usr/bin/env python3
"""Build and run the JiYuBlind regression harnesses in isolated temporary directories.

Each harness includes production C sources directly so that Win32 calls can be
fault-injected without modifying production files.  Every harness gets its own
fresh temporary working directory (cwd/TEMP/TMP/LOCALAPPDATA) so tests can
never delete or modify files in the caller's directory.

The runner resolves Visual Studio itself (vcvars), normalises the environment
key case (Windows environment names are case-insensitive), reports missing
tools before starting, and continues with the remaining harnesses when one
fails to build, fails to start, or times out.  Four result states are reported:
passed, failed, blocked, not_run.
"""
import argparse
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(REPO, "NoMoreCapture-main", "NoMoreCapture")
VCVARS_KNOWN = {
    "x64": r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars64.bat",
    "x86": r"C:\Program Files\Microsoft Visual Studio\2022\Community\VC\Auxiliary\Build\vcvars32.bat",
}

TESTS = {
    "config": {
        "source": "test_config.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
    },
    "ui": {
        "source": "test_ui.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib",
                 "comdlg32.lib", "comctl32.lib", "ole32.lib", "uuid.lib"],
        "resource": "NoMoreCapture.rc",
    },
    "update": {
        "source": "test_update.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib", "bcrypt.lib"],
        "test_vectors": True,
        "needs_node": True,
    },
    "diag": {
        "source": "test_diag.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
    },
    "rotation": {
        "source": "test_rotation.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib",
                 "winhttp.lib", "dbghelp.lib"],
    },
    "tray": {
        "source": "test_tray.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
        "resource": "NoMoreCapture.rc",
    },
    "safety": {
        "source": "test_safety.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
    },
    "init": {
        "source": "test_init.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
        "resource": "NoMoreCapture.rc",
        "extra_sources": ["stbi_imp.c", "stbir_imp.c"],
    },
    "main": {
        "source": "test_main.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib"],
    },
    "net": {
        "source": "test_net.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib",
                 "winhttp.lib", "ws2_32.lib"],
        "extra_sources": ["net_http.c"],
    },
    "visual": {
        "source": "test_visual.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib",
                 "comdlg32.lib", "comctl32.lib", "ole32.lib", "uuid.lib"],
        "resource": "NoMoreCapture.rc",
    },
    "payload": {
        "source": "test_payload.c",
        "libs": ["user32.lib", "gdi32.lib"],
    },
    "guard": {
        "source": "test_guard.c",
        "libs": ["user32.lib", "gdi32.lib", "advapi32.lib", "shell32.lib", "dwmapi.lib"],
    },
}

_ENV_CACHE = {}


class ToolError(Exception):
    """Missing tool or environment failure, reported without dumping the environment."""


def _upper_env(env):
    return {str(k).upper(): str(v) for k, v in env.items()}


def _find_exe(name, env):
    if os.path.isabs(name):
        return name if os.path.exists(name) else None
    path = env.get("PATH", "")
    for d in path.split(";"):
        d = d.strip('"').strip()
        if not d:
            continue
        for cand_name in (name, name + ".exe", name + ".bat", name + ".cmd"):
            cand = os.path.join(d, cand_name)
            if os.path.exists(cand):
                return cand
    return None


def _vswhere_paths():
    vswhere = r"C:\Program Files (x86)\Microsoft Visual Studio\Installer\vswhere.exe"
    if os.path.exists(vswhere):
        try:
            out = subprocess.check_output(
                [vswhere, "-latest", "-products", "*",
                 "-requires", "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                 "-property", "installationPath"],
                text=True, timeout=30).strip()
            if out:
                yield out
        except Exception:
            pass
        try:
            out = subprocess.check_output(
                [vswhere, "-latest", "-products", "*", "-property", "installationPath"],
                text=True, timeout=30).strip()
            if out:
                yield out
        except Exception:
            pass


def _vcvars_candidates(arch):
    script = "vcvars64.bat" if arch == "x64" else "vcvars32.bat"
    env_override = os.environ.get("JYB_VCVARS_" + ("64" if arch == "x64" else "32"))
    if env_override:
        yield env_override
    for base_var in ("VSINSTALLDIR", "VCINSTALLDIR"):
        base = os.environ.get(base_var)
        if base:
            if base_var == "VCINSTALLDIR":
                cand = os.path.join(base, "Auxiliary", "Build", script)
            else:
                cand = os.path.join(base, "VC", "Auxiliary", "Build", script)
            yield cand
    for install in _vswhere_paths():
        yield os.path.join(install, "VC", "Auxiliary", "Build", script)
    for ed in ("Community", "Professional", "Enterprise", "BuildTools"):
        root = r"C:\Program Files\Microsoft Visual Studio\2022" + "\\" + ed
        yield os.path.join(root, "VC", "Auxiliary", "Build", script)
        root86 = r"C:\Program Files (x86)\Microsoft Visual Studio\2022" + "\\" + ed
        yield os.path.join(root86, "VC", "Auxiliary", "Build", script)
    yield VCVARS_KNOWN[arch]


def find_vcvars(arch):
    for cand in _vcvars_candidates(arch):
        if cand and os.path.exists(cand):
            return cand
    raise ToolError("cannot locate Visual Studio vcvars script for " + arch)


def _decode_console(raw):
    for enc in ("mbcs", "gbk", "utf-8"):
        try:
            return raw.decode(enc)
        except Exception:
            continue
    return raw.decode("latin-1", errors="replace")


def _toolset_label(msvc_version):
    if not msvc_version:
        return "unknown"
    try:
        parts = msvc_version.split(".")
        major = int(parts[0])
        minor = int(parts[1])
    except Exception:
        return "unknown"
    if major == 14 and minor >= 50:
        return "v145"
    if major == 14 and minor >= 30:
        return "v143"
    return "unknown"


def vcvars_env(arch):
    if arch in _ENV_CACHE:
        return _ENV_CACHE[arch]
    # First try the current environment (a developer terminal may already have cl.exe).
    current = _upper_env(os.environ)
    cl_now = _find_exe("cl.exe", current)
    bat = None
    try:
        bat = find_vcvars(arch)
    except ToolError:
        if cl_now:
            env = current
        else:
            raise
    else:
        fd, wrapper = tempfile.mkstemp(suffix=".bat", prefix="jyb_vcvars_")
        os.close(fd)
        try:
            with open(wrapper, "w", encoding="ascii") as f:
                f.write(
                    "@echo off\r\n"
                    f'call "{bat}" >nul 2>&1\r\n'
                    "if errorlevel 1 exit /b 1\r\n"
                    "set\r\n"
                )
            try:
                p = subprocess.run(["cmd.exe", "/c", wrapper],
                                   capture_output=True, timeout=120)
            except Exception as e:
                raise ToolError(f"failed to run vcvars rc=launch_error ({e.__class__.__name__})")
        finally:
            try:
                os.remove(wrapper)
            except OSError:
                pass
        if p.returncode != 0:
            raise ToolError(f"vcvars failed rc={p.returncode} script={bat}")
        text = _decode_console(p.stdout)
        env = current
        for line in text.splitlines():
            if "=" not in line or line.startswith("="):
                continue
            k, v = line.split("=", 1)
            k = k.strip().upper()
            if not k:
                continue
            env[k] = v
    msvc = env.get("VCTOOLSVERSION", "")
    _ENV_CACHE[arch] = {
        "env": env,
        "vcvars": bat or "(current developer environment)",
        "msvc": msvc,
        "toolset": _toolset_label(msvc),
    }
    return _ENV_CACHE[arch]


def _which_in_env(name, env):
    found = _find_exe(name, env)
    return found or name


def kill_process_tree(proc):
    """Best-effort termination of a child process and its descendants.

    subprocess.run(timeout=...) only terminates the direct child; compilers and
    test harnesses may spawn helpers (e.g. link.exe) that would otherwise be
    orphaned.  taskkill /T removes the whole tree on Windows.
    """
    if proc is None or proc.poll() is not None:
        return
    try:
        subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                       capture_output=True, timeout=10)
    except Exception:
        try:
            proc.kill()
        except OSError:
            pass


def run_tool(args, cwd=None, env=None, enc="gbk", timeout=180):
    if env is not None and args:
        args = [_which_in_env(args[0], env)] + list(args[1:])
    proc = None
    try:
        proc = subprocess.Popen(args, cwd=cwd, env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        out_b, err_b = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        kill_process_tree(proc)
        try:
            out_b, err_b = proc.communicate(timeout=5)
        except Exception:
            out_b, err_b = b"", b""
        raise ToolError(f"tool timeout after {timeout}s: {args[0]}")
    except (FileNotFoundError, PermissionError, OSError) as e:
        winerr = getattr(e, "winerror", None)
        raise ToolError(f"cannot start {args[0]}: {e.__class__.__name__} winerror={winerr} "
                        f"errno={getattr(e, 'errno', None)}")
    out = out_b.decode(enc, errors="replace")
    err = err_b.decode(enc, errors="replace")
    return proc.returncode, out, err


def find_tool(name, env=None):
    if env is not None:
        found = _find_exe(name, env)
        if found:
            return found
    p = shutil.which(name)
    if p:
        return p
    for cand in [os.path.join(r"E:\nodejs", name + ".exe"),
                 os.path.join(r"C:\Program Files\nodejs", name + ".exe"),
                 os.path.join(r"E:\nodejs", name),
                 os.path.join(r"C:\Program Files\nodejs", name)]:
        if os.path.exists(cand):
            return cand
    return name


def preflight(arch, selected):
    """Resolve toolchain and report missing tools before building anything."""
    info = vcvars_env(arch)
    env = info["env"]
    missing = []
    tool_paths = {}
    for tool in ("cl.exe", "link.exe", "rc.exe"):
        found = _find_exe(tool, env)
        tool_paths[tool] = found
        if not found:
            missing.append(tool)
    node = find_tool("node", env)
    node_ok = os.path.exists(node) if os.path.isabs(node) else bool(shutil.which(node))
    return {
        "arch": arch,
        "env": env,
        "vcvars": info["vcvars"],
        "msvc": info["msvc"],
        "toolset": info["toolset"],
        "missing": missing,
        "node_ok": node_ok,
        "node": node,
        "tool_paths": tool_paths,
    }


def build_test(name, arch, outdir, pre):
    spec = TESTS[name]
    env = pre["env"]
    if any(t not in pre["tool_paths"] or not pre["tool_paths"][t] for t in ("cl.exe", "link.exe")):
        raise ToolError("missing build tool: " + ",".join(
            t for t in ("cl.exe", "link.exe") if t not in pre["tool_paths"] or not pre["tool_paths"][t]))
    exe = os.path.join(outdir, f"test_{name}_{arch}.exe")
    objdir = os.path.join(outdir, f"obj_{name}_{arch}")
    os.makedirs(objdir, exist_ok=True)
    src = os.path.join(REPO, "tests", spec["source"])
    res = ""
    include_dirs = [SRC, os.path.join(REPO, "tests")]
    if spec.get("test_vectors"):
        if not pre["node_ok"]:
            raise ToolError("missing tool: node (required for update test vectors)")
        gen = os.path.join(REPO, "tests", "gen_update_vectors.js")
        rc, out, err = run_tool([find_tool("node"), gen, arch, objdir], cwd=REPO,
                                env=env, enc="utf-8")
        if rc != 0:
            raise ToolError(f"vector generation failed: {name} ({arch})\n{out[-2000:]}\n{err[-2000:]}")
        shutil.copy2(os.path.join(SRC, "update.c"), os.path.join(objdir, "update.c"))
        include_dirs.insert(0, objdir)
    if spec.get("resource"):
        if not pre["tool_paths"].get("rc.exe"):
            raise ToolError("missing tool: rc.exe (required for resource compile)")
        res = os.path.join(outdir, f"test_{name}_{arch}.res")
        rcfile = os.path.join(SRC, spec["resource"])
        # The dialog harnesses never consume the embedded release binaries.
        # Resolve their RCDATA names locally, even in a clean checkout.
        for bits in (32, 64):
            with open(os.path.join(objdir, f"payload{bits}.bin"), "wb") as stub:
                stub.write(b"test only")
        rc, out, err = run_tool(["rc.exe", "/nologo", "/i", SRC, "/fo", res, rcfile],
                                cwd=objdir, env=env)
        if rc != 0:
            raise ToolError(f"resource compile failed: {name} ({arch})\n{out[-2000:]}\n{err[-2000:]}")
    args = [
        "cl.exe", "/nologo", "/TC", "/W3", "/utf-8", "/std:c17",
        "/DUNICODE", "/D_UNICODE", "/D_CRT_SECURE_NO_WARNINGS",
    ] + [f"/I{d}" for d in include_dirs] + [
        src,
    ] + [os.path.join(SRC, s) for s in spec.get("extra_sources", [])] + [
        f"/Fe:{exe}", f"/Fo:{objdir}\\",
    ] + ["/link", "/MANIFEST:EMBED", "/MANIFESTUAC:level='asInvoker' uiAccess='false'"] + \
        ([res] if res else []) + spec.get("libs", [])
    rc, out, err = run_tool(args, cwd=REPO, env=env)
    if rc != 0:
        raise ToolError(f"build failed: {name} ({arch}) rc={rc}\n{out[-3000:]}\n{err[-3000:]}")
    if not os.path.exists(exe):
        raise ToolError(f"build produced no exe: {name} ({arch})")
    return exe


def safe_rmtree(path):
    """Remove only a directory tree created beneath the OS temp directory.

    Returns True when the path is absent afterwards (or was already absent),
    False when the ownership check refuses it or files could not be removed.
    """
    try:
        path = os.path.abspath(path)
        temp_root = os.path.abspath(tempfile.gettempdir())
        if os.path.commonpath([path, temp_root]) != temp_root or path == temp_root:
            return False
        if not os.path.lexists(path):
            return True
        if os.path.islink(path):
            try:
                os.rmdir(path)
            except OSError:
                try:
                    os.unlink(path)
                except OSError:
                    pass
            return not os.path.lexists(path)
        for root, dirs, files in os.walk(path, topdown=False):
            for name in files:
                p = os.path.join(root, name)
                try:
                    st = os.lstat(p)
                    if st.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                        try:
                            os.unlink(p)
                        except OSError:
                            pass
                    else:
                        os.chmod(p, stat.S_IWRITE)
                        os.unlink(p)
                except OSError:
                    pass
            for name in dirs:
                p = os.path.join(root, name)
                try:
                    st = os.lstat(p)
                    if st.st_file_attributes & stat.FILE_ATTRIBUTE_REPARSE_POINT:
                        os.rmdir(p)
                    else:
                        os.rmdir(p)
                except OSError:
                    pass
        try:
            os.rmdir(path)
        except OSError:
            pass
        return not os.path.lexists(path)
    except Exception:
        return False


def classify_result(name, rc, text):
    summaries = re.findall(r"^test_(\w+): (\d+) checks, (\d+) failed\r?$", text or "", re.M)
    if len(summaries) != 1 or summaries[0][0] != name:
        return "FAILED", None, None, f"exit={rc} missing or ambiguous summary"
    checks, failed = map(int, summaries[0][1:])
    if rc or not checks or failed:
        return "FAILED", checks, failed, f"exit={rc} checks={checks} failed={failed}"
    return "PASS", checks, failed, ""


def main():
    # Windows pipes can default to a legacy code page, including on Actions.
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8")
    ap = argparse.ArgumentParser()
    ap.add_argument("tests", nargs="*", default=list(TESTS.keys()))
    ap.add_argument("--arch", default="x64", choices=["x64", "x86"])
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--timeout", type=int, default=120)
    args = ap.parse_args()
    selected = list(args.tests) if args.tests else list(TESTS.keys())
    started = time.monotonic()
    lines = []

    def emit(s=""):
        print(s)
        lines.append(s)

    results = []
    try:
        pre = preflight(args.arch, selected)
    except ToolError as e:
        emit(f"PREFLIGHT FAIL arch={args.arch}: {e}")
        for name in selected:
            results.append({"name": name, "status": "BLOCKED", "checks": None, "failed": None,
                            "elapsed": 0.0, "detail": "preflight failed"})
        _print_summary(emit, args.arch, "unknown", "", results)
        return 1

    emit(f"PREFLIGHT arch={args.arch} toolset={pre['toolset']} msvc={pre['msvc'] or 'unknown'} "
         f"vcvars={pre['vcvars']}")
    if pre["missing"]:
        emit("MISSING TOOLS: " + ", ".join(pre["missing"]))
    else:
        emit("TOOLS: cl/link/rc ok; node=" + ("ok" if pre["node_ok"] else "MISSING"))

    outdir = tempfile.mkdtemp(prefix=f"jyb_tests_{args.arch}_")
    emit(f"build dir: {outdir}")
    try:
        for name in selected:
            t0 = time.monotonic()
            if name not in TESTS:
                emit(f"NOT_RUN {name}: unknown test")
                results.append({"name": name, "status": "NOT_RUN", "checks": None, "failed": None,
                                "elapsed": 0.0, "detail": "unknown test"})
                continue
            emit(f"=== building {name} ({args.arch}) ===")
            try:
                exe = build_test(name, args.arch, outdir, pre)
            except ToolError as e:
                emit(f"BLOCKED {name}: {e}")
                results.append({"name": name, "status": "BLOCKED", "checks": None, "failed": None,
                                "elapsed": round(time.monotonic() - t0, 2), "detail": str(e)})
                continue

            # Independent random working directory per test program.
            progdir = tempfile.mkdtemp(prefix=f"run_{name}_{args.arch}_", dir=outdir)
            run_env = dict(pre["env"])
            for key in ("TEMP", "TMP", "TMPDIR", "LOCALAPPDATA"):
                run_env[key.upper()] = progdir
            run_env["JYB_SHOT_DIR"] = os.path.join(progdir, "shots")
            emit(f"=== running {name} ({args.arch}) cwd={progdir} ===")
            status = "FAILED"
            checks = failed = None
            detail = ""
            proc = None
            try:
                proc = subprocess.Popen([exe], cwd=progdir, env=run_env,
                                        stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                out_b, err_b = proc.communicate(timeout=args.timeout)
                r_out = out_b.decode("utf-8", errors="replace")
                r_err = err_b.decode("utf-8", errors="replace")
                if r_out:
                    emit(r_out.rstrip("\n"))
                if r_err:
                    emit(r_err.rstrip("\n"))
                status, checks, failed, detail = classify_result(name, proc.returncode, r_out)
            except subprocess.TimeoutExpired:
                kill_process_tree(proc)
                try:
                    out_b, _ = proc.communicate(timeout=5)
                except Exception:
                    out_b = b""
                out = out_b.decode("utf-8", errors="replace") if isinstance(out_b, bytes) else ""
                if out:
                    emit(out.rstrip("\n"))
                status = "FAILED"
                detail = f"timeout={args.timeout}s"
                emit(f"TIMEOUT {name} ({args.arch}) after {args.timeout}s")
            except (PermissionError, OSError) as e:
                status = "BLOCKED"
                winerr = getattr(e, "winerror", None)
                detail = (f"launch failed {e.__class__.__name__} "
                          f"winerror={winerr} errno={getattr(e, 'errno', None)} "
                          f"path={exe}")
                emit(f"BLOCKED {name}: {detail}")
            except Exception as e:
                status = "BLOCKED"
                detail = f"runner error {e.__class__.__name__}: {e}"
                emit(f"BLOCKED {name}: {detail}")
            elapsed = round(time.monotonic() - t0, 2)
            emit(f"{status} {name} checks={checks} failed={failed} elapsed={elapsed}s {detail}".rstrip())
            results.append({"name": name, "status": status, "checks": checks,
                            "failed": failed, "elapsed": elapsed, "detail": detail})
    finally:
        logpath = os.path.join(outdir, f"run_{args.arch}.log")
        try:
            with open(logpath, "w", encoding="utf-8") as f:
                f.write("\n".join(lines) + "\n")
            emit(f"log: {logpath}")
        except OSError:
            pass
        if not args.keep:
            if not safe_rmtree(outdir):
                emit(f"WARN: temp dir not fully removed (locked file or ownership check): {outdir}")
        else:
            emit(f"kept: {outdir}")
    _print_summary(emit, args.arch, pre["toolset"], pre["msvc"], results)
    emit(f"total elapsed: {round(time.monotonic() - started, 2)}s")
    bad = any(r["status"] != "PASS" for r in results)
    return 1 if bad else 0


def _print_summary(emit, arch, toolset, msvc, results):
    emit("")
    emit(f"=== SUMMARY arch={arch} toolset={toolset} msvc={msvc or 'unknown'} ===")
    emit(f"{'test':<10} {'status':<8} {'checks':>7} {'failed':>7} {'elapsed':>8}  detail")
    counts = {"PASS": 0, "FAILED": 0, "BLOCKED": 0, "NOT_RUN": 0}
    for r in results:
        counts[r["status"]] = counts.get(r["status"], 0) + 1
        emit(f"{r['name']:<10} {r['status']:<8} "
             f"{'' if r['checks'] is None else r['checks']:>7} "
             f"{'' if r['failed'] is None else r['failed']:>7} "
             f"{r['elapsed']:>7.2f}s  {r['detail']}")
    emit(f"Totals: passed={counts['PASS']} failed={counts['FAILED']} "
         f"blocked={counts['BLOCKED']} not_run={counts['NOT_RUN']}")


if __name__ == "__main__":
    sys.exit(main())
