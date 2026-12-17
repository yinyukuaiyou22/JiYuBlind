#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""JiYuBlind 诊断报告拉取工具（只用标准库）

用法:
  py -3 tools/jyb-report.py                 # 最近 24 小时汇总
  py -3 tools/jyb-report.py --hours 72      # 最近 3 天
  py -3 tools/jyb-report.py timeline --sid <sid>   # 单个会话时间线
  py -3 tools/jyb-report.py json            # 原始 JSON（给脚本/模型读）
  py -3 tools/jyb-report.py diag-list [--sid <sid>] [--limit 20]
  py -3 tools/jyb-report.py diag --sid <sid> --out bundle.ndjson   # 下载最新诊断包

配置（按优先级）:
  1. 环境变量 JYB_REPORT_BASE / JYB_REPORT_KEY
  2. %LOCALAPPDATA%\\JiYuBlind\\report.json  {"base":"https://...","key":"..."}（key 为报告专用密钥）
  3. exe 同目录 JiYuBlind.ini 的 [Telemetry] Url / ReportKey（旧版回退 Key，自动去掉 /ingest）

退出码: 0 成功, 1 网络/服务错误, 2 配置缺失
"""
import argparse
import json
import os
import sys
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path


def load_config() -> tuple[str, str]:
    base = os.environ.get("JYB_REPORT_BASE", "").strip()
    key = os.environ.get("JYB_REPORT_KEY", "").strip()

    if not (base and key):
        cfg = Path(os.environ.get("LOCALAPPDATA", "")) / "JiYuBlind" / "report.json"
        if cfg.is_file():
            try:
                data = json.loads(cfg.read_text(encoding="utf-8"))
                base = base or str(data.get("base", "")).strip()
                key = key or str(data.get("report_key") or data.get("key", "")).strip()
            except (OSError, ValueError):
                pass

    if not (base and key):
        # 兜底：从分发版 ini 里取 base；slot 里的 ReportKey 优先
        here = Path(__file__).resolve().parent.parent
        for ini in (here / "dist" / "JiYuBlind-friends-x64" / "JiYuBlind.ini",
                    here / "NoMoreCapture-main" / "x64" / "Release" / "JiYuBlind.ini"):
            if not ini.is_file():
                continue
            section = ""
            for line in ini.read_text(encoding="utf-8", errors="ignore").splitlines():
                line = line.strip()
                if line.startswith("[") and line.endswith("]"):
                    section = line[1:-1].lower()
                elif section == "telemetry" and "=" in line:
                    k, v = line.split("=", 1)
                    if k.strip().lower() == "url" and not base:
                        base = v.strip()
                    elif k.strip().lower() == "reportkey" and not key:
                        key = v.strip()
                    elif k.strip().lower() == "key" and not key:
                        key = v.strip()
            if base and key:
                break

    base = base.rstrip("/")
    if base.endswith("/ingest"):
        base = base[: -len("/ingest")]
    if not (base and key):
        sys.stderr.write(
            "缺少配置。设置环境变量 JYB_REPORT_BASE/JYB_REPORT_KEY，"
            "或写入 %LOCALAPPDATA%\\JiYuBlind\\report.json（key 使用服务端 JYB_REPORT_KEY）\n"
        )
        sys.exit(2)
    return base, key


def fetch_raw(base: str, path: str, params: dict | None, key: str, accept: str = "application/json") -> bytes:
    q = ("?" + urllib.parse.urlencode(params)) if params else ""
    url = f"{base}{path}{q}"
    req = urllib.request.Request(url, headers={
        "Accept": accept,
        # 默认的 Python-urllib UA 会被 Cloudflare 1010 拦掉
        "User-Agent": "JiYuBlind-Report/1.0",
        "X-JYB-Report-Key": key,
    })
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            return resp.read()
    except urllib.error.HTTPError as e:
        body = e.read().decode("utf-8", "replace")[:300]
        sys.stderr.write(f"HTTP {e.code}: {body}\n")
        sys.exit(1)
    except Exception as e:  # 网络 / 超时
        sys.stderr.write(f"请求失败: {e}\n")
        sys.exit(1)


def fetch(base: str, path: str, params: dict | None, key: str) -> dict:
    raw = fetch_raw(base, path, params, key)
    try:
        return json.loads(raw.decode("utf-8", "replace"))
    except ValueError:
        sys.stderr.write("响应不是合法 JSON\n")
        sys.exit(1)


def print_summary(d: dict) -> None:
    print(f"JiYuBlind 诊断报告  最近 {d.get('window_hours')} 小时")
    total = sum(x.get("n", 0) for x in d.get("by_ev", []))
    print(f"会话 {d.get('sessions')} | 事件 {total} | 错误种类 {len(d.get('failures', []))}")

    fails = d.get("failures") or []
    print("\n[失败/告警]")
    if not fails:
        print("  无")
    else:
        print("  n    lvl事件            程序              细节                    错误码")
        for f in fails:
            print(f"  {f.get('n',0):<4} {str(f.get('ev',''))[:16]:<16} "
                  f"{str(f.get('img',''))[:17]:<17} {str(f.get('msg',''))[:23]:<23} {f.get('a','')}")

    evs = d.get("by_ev") or []
    print("\n[事件分布]")
    for e in evs[:15]:
        print(f"  {e.get('n',0):<5} {e.get('ev')}  (last recv {e.get('last')}, event {e.get('last_event') or '-'})")

    builds = d.get("builds") or []
    print("\n[版本 / 系统]")
    for b in builds:
        print(f"  {b.get('ver')}  {b.get('os')}  sessions={b.get('sessions')} n={b.get('n')}")

    sessions = d.get("recent_sessions") or []
    print("\n[最近会话]  (py -3 tools/jyb-report.py timeline --sid <sid>)")
    if not sessions:
        print("  无")
    for s in sessions[:15]:
        print(f"  {s.get('sid')}  {s.get('ver')}  {s.get('os')}  "
              f"n={s.get('n')} err={s.get('errors')}  recv_last={s.get('last')} "
              f"event_last={s.get('last_event') or '-'}")


def print_timeline(d: dict) -> None:
    sid = d.get("sid")
    events = d.get("events") or []
    print(f"会话 {sid}  事件 {len(events)}")
    if not events:
        return
    print("事件时间                      接收时间                      事件                  lvl 程序               细节                 a b c")
    for e in events:
        r = e.get("raw") or {}
        print(f"{str(e.get('event_time') or '-')[:24]:<29} {str(e.get('received_at',''))[:24]:<29} "
              f"{str(r.get('ev',''))[:21]:<21} {r.get('lvl',''):<3} {str(r.get('img',''))[:18]:<18} "
              f"{str(r.get('msg',''))[:20]:<20} {r.get('a','')} {r.get('b','')} {r.get('c','')}")


def print_diag_list(d: dict) -> None:
    items = d.get("bundles") or []
    print(f"诊断包 {len(items)} 个")
    for b in items:
        print(f"  id={b.get('id')} sid={b.get('sid')} recv={b.get('received_at')} "
              f"raw={b.get('raw_bytes')}B gz={b.get('gz_bytes')}B "
              f"event={b.get('first_t') or '-'}..{b.get('last_t') or '-'}")


def main() -> None:
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("command", nargs="?", default="summary",
                    choices=["summary", "timeline", "json", "diag-list", "diag"])
    ap.add_argument("--hours", type=int, default=24)
    ap.add_argument("--sid", default="")
    ap.add_argument("--id", type=int, default=0)
    ap.add_argument("--limit", type=int, default=20)
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    base, key = load_config()
    if args.command == "timeline":
        if not args.sid:
            sys.stderr.write("timeline 需要 --sid\n")
            sys.exit(2)
        print_timeline(fetch(base, "/timeline", {"sid": args.sid}, key))
        return
    if args.command == "json":
        print(json.dumps(fetch(base, "/report", {"hours": args.hours}, key),
                         ensure_ascii=False, indent=2))
        return
    if args.command == "diag-list":
        params = {"limit": args.limit}
        if args.sid:
            params["sid"] = args.sid
        print_diag_list(fetch(base, "/diag/list", params, key))
        return
    if args.command == "diag":
        bid = args.id
        if not bid:
            if not args.sid:
                sys.stderr.write("diag 需要 --sid 或 --id\n")
                sys.exit(2)
            lst = fetch(base, "/diag/list", {"sid": args.sid, "limit": 1}, key)
            items = lst.get("bundles") or []
            if not items:
                sys.stderr.write("该会话还没有诊断包\n")
                sys.exit(1)
            bid = items[0]["id"]
        data = fetch_raw(base, "/diag/get", {"id": bid}, key, "application/x-ndjson")
        if args.out:
            Path(args.out).write_bytes(data)
            print(f"已写入 {args.out} ({len(data)} 字节)")
        else:
            sys.stdout.buffer.write(data)
        return
    print_summary(fetch(base, "/report", {"hours": args.hours}, key))


if __name__ == "__main__":
    main()
