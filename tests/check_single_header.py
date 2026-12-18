#!/usr/bin/env python3
"""Compile and link the generated km single header in STB mode.

One translation unit defines KM_IMPLEMENTATION and includes the generated
build/single-header/km.h. A second declaration-only TU includes the header
twice. A minimal host stub provides the four memory host-port functions.
The combined objects are linked with -nostdlib so unresolved references
cannot be hidden by libc.
"""

from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
HEADER = ROOT / "build" / "single-header" / "km.h"


def ktypes_include() -> Path:
    raw = os.environ.get("KTYPES_INCLUDE")
    path = Path(raw) if raw else ROOT.parent / "ktypes" / "include"
    if not path.is_absolute():
        path = ROOT / path
    return path.resolve()


KTYPES_INCLUDE = ktypes_include()
STUB = ROOT / "tests" / "minimal_host_stub.c"
ENTRY = ROOT / "tests" / "link_entry.c"

COMPILE_FLAGS = [
    "-std=gnu11",
    "-O2",
    "-Wall",
    "-Wextra",
    "-Werror",
    "-ffreestanding",
    "-fno-builtin",
    "-fno-tree-loop-distribute-patterns",
    "-fno-stack-protector",
    "-fno-pic",
    "-fno-pie",
    "-nostdinc",
]


def compiler() -> str:
    return os.environ.get("CC", "gcc")


def run(cmd: list[str]) -> None:
    result = subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True)
    if result.returncode != 0:
        print("single-header check: command failed:", " ".join(cmd), file=sys.stderr)
        if result.stdout:
            print(result.stdout, file=sys.stderr)
        if result.stderr:
            print(result.stderr, file=sys.stderr)
        raise SystemExit(1)


def main() -> int:
    if not HEADER.is_file():
        print(
            "single-header check: generated header is missing; run 'make single-header' first",
            file=sys.stderr,
        )
        return 1

    with tempfile.TemporaryDirectory(prefix="km-single-header-") as tmp:
        tmp_path = Path(tmp)
        impl_source = tmp_path / "impl.c"
        impl_source.write_text('#define KM_IMPLEMENTATION\n#include "km.h"\n')
        decl_source = tmp_path / "decl_probe.c"
        decl_source.write_text(
            '#include "km.h"\n'
            '#include "km.h"\n'
            "int km_single_header_decl_probe(void)\n"
            "{\n"
            "    return (int)KM_PAGE_SIZE;\n"
            "}\n"
        )

        include = f"-I{HEADER.parent}"
        ktypes = f"-I{KTYPES_INCLUDE}"
        common = [*COMPILE_FLAGS, include, ktypes]
        impl_object = tmp_path / "impl.o"
        run([compiler(), *common, "-c", str(impl_source), "-o", str(impl_object)])

        stub_object = tmp_path / "stub.o"
        run([compiler(), *common, "-c", str(STUB), "-o", str(stub_object)])

        decl_object = tmp_path / "decl.o"
        run([compiler(), *common, "-c", str(decl_source), "-o", str(decl_object)])

        entry_object = tmp_path / "entry.o"
        run([compiler(), *common, "-c", str(ENTRY), "-o", str(entry_object)])

        run(
            [
                compiler(),
                "-nostdlib",
                "-nostartfiles",
                "-nodefaultlibs",
                "-no-pie",
                "-Wl,-e,km_link_entry",
                "-o",
                str(tmp_path / "check-link"),
                str(impl_object),
                str(stub_object),
                str(decl_object),
                str(entry_object),
            ]
        )

    print(f"single-header check: OK ({HEADER.relative_to(ROOT)})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
