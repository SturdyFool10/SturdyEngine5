#!/usr/bin/env python3
"""Runs every language's Value codec against the shared vector list (value_vectors.txt).

    check_values.py --repo <repo root>

The C++ reference codec is checked by Foundation's ValueTest; this runs Python, Rust, Go, Zig, C# and Java, each only when its toolchain is installed (and
says which were skipped). Also fails when value_vectors.txt is not what make_value_vectors.py writes (the vectors must be regenerated with the codecs).
"""
import argparse
import os
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path


def run(command, **kwargs):
    return subprocess.run(command, capture_output=True, text=True, **kwargs)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--repo", required=True, type=Path)
    repo = parser.parse_args().repo.resolve()
    ffi = repo / "FFI"
    vectors = ffi / "tests" / "bindings" / "value_vectors.txt"
    failures = 0
    ran = []

    def report(name, result, note=""):
        nonlocal failures
        if result.returncode != 0:
            print(f"{name}: FAILED\n{(result.stdout + result.stderr)[-3000:]}")
            failures += 1
        else:
            ran.append(name)
            print(f"{name}: ok{note}")

    with tempfile.TemporaryDirectory(prefix="sturdy_value_") as tmp_name:
        tmp = Path(tmp_name)

        # The committed vectors are what the generator writes.
        fresh = tmp / "value_vectors.txt"
        result = run([sys.executable, "-I", str(ffi / "tests" / "bindings" / "make_value_vectors.py"), "--output", str(fresh)])
        if result.returncode != 0 or fresh.read_text() != vectors.read_text():
            print("value_vectors.txt is stale (or the generator failed): run python3 FFI/tests/bindings/make_value_vectors.py\n" + result.stderr[-1500:])
            return 1

        # Python
        sys.path.insert(0, str(ffi / "bindings" / "python"))
        import sturdy_value as sv  # noqa: E402

        ok = bad = 0
        problems = []
        for line in vectors.read_text().splitlines():
            if not line or line.startswith("#"):
                continue
            parts = line.split(" ")
            data = bytes.fromhex(parts[2])
            if parts[0] == "ok":
                value = sv.decode(data)
                if sv.canonical_text(value) != parts[3] or sv.encode(value) != data:
                    problems.append(parts[1])
                ok += 1
            else:
                try:
                    sv.decode(data)
                    problems.append(parts[1] + " (accepted)")
                except sv.ValueFormatError:
                    pass
                bad += 1
        if problems:
            print("python: FAILED " + ", ".join(problems))
            failures += 1
        else:
            ran.append("python")
            print(f"python: ok ({ok} ok vectors, {bad} bad vectors)")

        # Rust: the unit tests in sturdy-script's value.rs (rustc directly: no cargo, no dependencies).
        rustc = shutil.which("rustc")
        if rustc:
            source = repo / "Rust" / "sturdy-script" / "src" / "value.rs"
            built = run([rustc, "--edition", "2024", "--test", str(source), "-o", str(tmp / "rust_value_test")])
            report("rust", built if built.returncode != 0 else run([str(tmp / "rust_value_test"), "--quiet"]))
        else:
            print("rust: SKIPPED (rustc not found)")

        # Go
        go = shutil.which("go") or os.environ.get("STURDY_GO")
        if go:
            report("go", run([go, "test", "./..."], cwd=ffi / "bindings" / "go"))
        else:
            print("go: SKIPPED (go not found; set STURDY_GO)")

        # Zig
        zig = shutil.which("zig")
        if zig:
            report("zig", run([zig, "test", "--dep", "vectors", "-Mroot=value_test.zig", f"-Mvectors={vectors}"], cwd=ffi / "bindings" / "zig"))
        else:
            print("zig: SKIPPED (zig not found)")

        # C#
        dotnet = shutil.which("dotnet") or os.environ.get("STURDY_DOTNET")
        if dotnet:
            cdir = tmp / "cs"
            cdir.mkdir()
            shutil.copyfile(ffi / "bindings" / "csharp" / "SturdyValue.cs", cdir / "SturdyValue.cs")
            shutil.copyfile(ffi / "tests" / "bindings" / "CsValueCheck.cs", cdir / "CsValueCheck.cs")
            (cdir / "check.csproj").write_text('<Project Sdk="Microsoft.NET.Sdk"><PropertyGroup><OutputType>Exe</OutputType><TargetFramework>net10.0</TargetFramework>'
                                               "<StartupObject>CsValueCheck</StartupObject></PropertyGroup></Project>\n")
            env = dict(os.environ, DOTNET_CLI_TELEMETRY_OPTOUT="1", DOTNET_NOLOGO="1")
            built = run([dotnet, "build", "-c", "Release", "-o", str(cdir / "out")], cwd=cdir, env=env)
            report("csharp", built if built.returncode != 0 else run([dotnet, str(cdir / "out" / "check.dll"), str(vectors)], env=env))
        else:
            print("csharp: SKIPPED (no .NET SDK; set STURDY_DOTNET)")

        # Java
        java, javac = shutil.which("java"), shutil.which("javac")
        if java and javac:
            classes = tmp / "classes"
            classes.mkdir()
            built = run([javac, "-d", str(classes), str(ffi / "bindings" / "java" / "dev" / "sturdy" / "Value.java"), str(ffi / "tests" / "bindings" / "ValueCheck.java")])
            report("java", built if built.returncode != 0 else run([java, "-cp", str(classes), "ValueCheck", str(vectors)]))
        else:
            print("java: SKIPPED (no JDK)")

    if failures:
        print(f"FAILED: {failures} codec(s)")
        return 1
    print(f"value codecs verified against the shared vectors: {', '.join(ran)}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
