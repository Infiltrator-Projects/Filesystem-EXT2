#!/usr/bin/env python3
"""Standalone one-filesystem build adapter, matching the FAT/OFS Python release API."""
import argparse
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
CONFIG = json.loads((ROOT / "standalone/config.json").read_text())
REPO, NAME, PDF, ABI = (CONFIG[k] for k in ("repository", "module", "pdf", "abi"))
PDF = Path(PDF)
KIND = CONFIG["build_system"]
REQUIRED_ABIS = [ABI, *CONFIG.get("required_abis", [])]
SLUG = REPO.lower()
PACKAGE = SLUG
if (not re.fullmatch(r"Filesystem-[A-Za-z0-9]+", REPO) or
    not re.fullmatch(r"[A-Z0-9]+\.so", NAME) or
    not re.fullmatch(r"docs/[A-Za-z0-9]+\.pdf", PDF.as_posix()) or
    not re.fullmatch(r"infiltrator_filesystem_[a-z0-9_]+", ABI) or
    any(not isinstance(symbol, str) or not re.fullmatch(r"infiltrator_filesystem_[a-z0-9_]+", symbol)
        for symbol in REQUIRED_ABIS) or
    KIND != "cmake"):
    raise RuntimeError("Invalid filesystem build identity")

def run(args):
    subprocess.run([str(x) for x in args], check=True)

def check_tools():
    for tool in ("cc", "c++", "make", "cmake", "ctest", "nm", "readelf"):
        if not shutil.which(tool):
            raise RuntimeError("Build tool missing: " + tool)

def dependencies(module):
    """Reject external imports in either build profile before packaging."""
    dynamic = subprocess.check_output(["readelf", "-dW", str(module)], text=True)
    imports = subprocess.check_output(["nm", "-D", "--undefined-only", str(module)], text=True)
    if "(NEEDED)" in dynamic or imports.strip():
        raise RuntimeError(f"External runtime dependencies in {module}")
    return ""

def inspect(module):
    if module.name not in (NAME, "ext2.so") or not module.is_file() or module.is_symlink():
        raise RuntimeError("Missing correctly named filesystem SO")
    header = subprocess.check_output(["readelf", "-h", str(module)], text=True)
    if "DYN (Shared object file)" not in header or "Advanced Micro Devices X86-64" not in header:
        raise RuntimeError("Not an x86-64 shared object")
    symbols = subprocess.check_output(["nm", "-D", str(module)], text=True)
    exported = {row.split()[-1] for row in symbols.splitlines() if row.split()}
    for symbol in REQUIRED_ABIS:
        if symbol not in exported:
            raise RuntimeError("Missing required filesystem ABI " + symbol)
    dependencies(module)

def test(module, workspace=None):
    # CTest / make test are run for every pass by build(); this rechecks the installed bytes.
    inspect(module)

def build(profile, module):
    if profile not in ("portable", "aggressive"):
        raise RuntimeError("Invalid filesystem build profile")
    flags = (["-O2", "-march=x86-64", "-mtune=generic"] if profile == "portable"
             else ["-O3", "-march=native", "-mtune=native", "-flto", "-fprofile-use"])
    module.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=SLUG + "-build-") as temporary:
        dest = Path(temporary) / "build"
        dest.mkdir()
        root = ROOT
        def configure(cflags, ldflags=""):
            run(["cmake", "-S", root, "-B", dest, "-DBUILD_TESTING=ON",
                 "-DCMAKE_BUILD_TYPE=Release", "-DCMAKE_C_FLAGS_RELEASE=" + cflags,
                 "-DCMAKE_CXX_FLAGS_RELEASE=" + cflags,
                 "-DCMAKE_SHARED_LINKER_FLAGS=" + ldflags])
        if profile == "portable":
            configure("-O2 -march=x86-64 -mtune=generic -DNDEBUG")
            run(["cmake", "--build", dest, "--parallel", "2"])
            run(["ctest", "--test-dir", dest, "--output-on-failure"])
        else:
            pg = dest / "profiles"
            pg.mkdir()
            base = "-O3 -march=native -mtune=native -flto -DNDEBUG"
            gen = "-fprofile-generate=" + str(pg)
            use = "-fprofile-use=" + str(pg) + " -fprofile-correction -Wno-missing-profile"
            configure(base + " " + gen, gen)
            run(["cmake", "--build", dest, "--parallel", "2"])
            run(["ctest", "--test-dir", dest, "--output-on-failure"])
            if not any(p.is_file() and p.stat().st_size for p in pg.rglob("*.gcda")):
                raise RuntimeError("No measured PGO data for native filesystem")
            configure(base + " " + use, "-fprofile-use=" + str(pg))
            run(["cmake", "--build", dest, "--clean-first", "--parallel", "2"])
            run(["ctest", "--test-dir", dest, "--output-on-failure"])
        inspect(dest / NAME)
        shutil.copyfile(dest / NAME, module)
        inspect(module)
    return flags

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--profile", choices=("portable", "aggressive"), default="portable")
    parser.add_argument("--output", type=Path, default=ROOT / "build" / NAME)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    check_tools()
    flags = build(args.profile, args.output.resolve())
    if args.check:
        test(args.output.resolve())
    print("QUALIFIED", NAME, args.profile, " ".join(flags))

if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.CalledProcessError) as exc:
        sys.exit(f"Build failed: {exc}")
