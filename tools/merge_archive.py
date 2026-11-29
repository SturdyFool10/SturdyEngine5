#!/usr/bin/env python3
"""Merges the static archives of one link into a single archive.

The input is the statistics file lld writes for a link (`-Wl,--print-archive-stats=`): every archive the link read, i.e. the engine's package archives and
all the third-party archives beneath them, in link order. The output is `libSturdyEngine.a` holding all of their members, plus a text file with the
system libraries the merged archive still needs on a link line.

The C++ runtime archives (libc++, libc++abi, libunwind, compiler-rt) are left out: they belong to whoever links the final program.
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile

RUNTIME = re.compile(r"(^|/)(libc\+\+|libc\+\+abi|libunwind|libclang_rt[^/]*|libgcc|libgcc_eh|libstdc\+\+)\.a$")


def parse_depfile(path):
    """The files of the link, from lld's --print-archive-stats output ("<members> <extracted> <archive path>"), skipping the header line."""
    files = []
    with open(path) as handle:
        for line in handle:
            parts = line.split(None, 2)
            if len(parts) == 3 and parts[0].isdigit():
                files.append(os.path.normpath(parts[2].strip()))
    return files


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--depfile", required=True)
    parser.add_argument("--output", required=True)
    parser.add_argument("--link-libs-out", required=True)
    parser.add_argument("--runtime-libs-out", default="", help="where to list the C++ runtime archives the link used (left out of the merged archive)")
    parser.add_argument("--ar", default="ar")
    args = parser.parse_args()

    archives, system, runtime = [], [], []
    for path in parse_depfile(args.depfile):
        if path.endswith(".a") and RUNTIME.search(path):
            if path not in runtime:
                runtime.append(path)  # not merged, but a consumer must link them: the archive was built against this runtime
        elif path.endswith(".a"):
            if path not in archives:
                archives.append(path)
        elif re.search(r"\.so(\.\d+)*$", path):
            name = re.sub(r"^lib|\.so(\.\d+)*$", "", os.path.basename(path))
            if name not in system and name not in ("c", "m", "gcc_s", "stdc++", "c++"):
                system.append(name)
    if not archives:
        sys.exit(f"merge_archive: no static archives found in {args.depfile}")

    script = ["CREATE " + os.path.abspath(args.output)] + [f"ADDLIB {a}" for a in archives] + ["SAVE", "END"]
    if os.path.exists(args.output):
        os.remove(args.output)
    result = subprocess.run([args.ar, "-M"], input="\n".join(script) + "\n", capture_output=True, text=True)
    if result.returncode != 0:
        sys.exit(f"merge_archive: {args.ar} -M failed:\n{result.stderr}")
    with open(args.link_libs_out, "w") as handle:
        handle.write(";".join(system) + "\n")
    if args.runtime_libs_out:
        with open(args.runtime_libs_out, "w") as handle:
            handle.write(";".join(runtime) + "\n")
    print(f"merge_archive: {len(archives)} archives -> {args.output}")


if __name__ == "__main__":
    main()
