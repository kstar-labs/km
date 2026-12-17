#!/usr/bin/env python3
"""在 QEMU/KVM 下运行 mem-lab 内核，并根据串口和退出码判定结果。

内核通过 isa-debug-exit 终止：向 0xf4 写入 V，QEMU 以 (V << 1) | 1 退出。
因此 PASS（V=0）的 QEMU 状态为 1，FAIL（V=1）的状态为 3。
挂死、超时、panic 或缺少期望输出都判定为测试失败。
"""

import argparse
import pathlib
import subprocess
import sys


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--qemu", default="qemu-system-x86_64")
    ap.add_argument("--kernel", required=True)
    ap.add_argument("--accel", default="kvm")
    ap.add_argument("--cpu", default="host")
    ap.add_argument("--smp", type=int, default=1)
    ap.add_argument("--timeout", type=float, default=10.0)
    ap.add_argument("--append", default="")
    ap.add_argument("--log", required=True)
    ap.add_argument("--expect", action="append", default=[])
    ap.add_argument("--forbid", action="append", default=[])
    ap.add_argument("--expect-exit", type=int, default=1)
    args = ap.parse_args()

    kernel = pathlib.Path(args.kernel).resolve()
    log = pathlib.Path(args.log).resolve()
    log.parent.mkdir(parents=True, exist_ok=True)
    if log.exists():
        log.unlink()

    cmd = [
        args.qemu,
        "-machine", "q35",
        "-accel", args.accel,
        "-cpu", args.cpu,
        "-smp", str(args.smp),
        "-m", "256M",
        "-display", "none",
        "-monitor", "none",
        "-no-reboot",
        "-device", "isa-debug-exit,iobase=0xf4,iosize=0x04",
        "-serial", f"file:{log}",
        "-kernel", str(kernel),
    ]
    if args.append:
        cmd += ["-append", args.append]

    timed_out = False
    rc = None
    stderr = ""
    try:
        proc = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            timeout=args.timeout,
            check=False,
        )
        rc = proc.returncode
        stderr = proc.stderr.decode("utf-8", errors="replace")
    except subprocess.TimeoutExpired as exc:
        timed_out = True
        if exc.stderr:
            stderr = exc.stderr.decode("utf-8", errors="replace")
    except FileNotFoundError:
        print(f"FAIL: QEMU executable not found: {args.qemu}")
        return 1

    text = log.read_text(errors="replace") if log.exists() else ""
    print(text, end="" if text.endswith("\n") else "\n")

    errors = []
    if timed_out:
        errors.append(f"timed out after {args.timeout:g}s")
    if rc != args.expect_exit:
        got = "no exit status" if rc is None else str(rc)
        errors.append(f"QEMU exit status {got}, expected {args.expect_exit}")

    for marker in args.forbid:
        if marker in text:
            errors.append(f"forbidden marker {marker!r} found in serial log")
    for expected in args.expect:
        if expected not in text:
            errors.append(f"missing expected marker: {expected!r}")

    if errors:
        print("\nRESULT: FAIL")
        for err in errors:
            print(f"  - {err}")
        if stderr.strip():
            print("QEMU stderr:")
            print(stderr.rstrip())
        print(f"serial log: {log}")
        return 1

    print("\nRESULT: PASS")
    print(f"serial log: {log}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
