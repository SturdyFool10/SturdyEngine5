#!/usr/bin/env python3
"""The SturdyEngine store: where every build output of the engine and its dependencies lives, so each is built once per version and configuration.

    <root>/                                  Linux   $XDG_DATA_HOME/SturdyEngine   (default ~/.local/share/SturdyEngine)
                                             macOS   ~/Library/Application Support/SturdyEngine
                                             Windows %LOCALAPPDATA%\\SturdyEngine
                                             any     $STURDY_ENGINE_HOME overrides the root
      <version>/                             e.g. 0.0.1-alpha: nothing built for one version is ever mixed with another
        sources/                             third-party sources, shared by every configuration of this version
        include/                             the engine's headers, shared by every configuration
        <config>/                            e.g. linux-x86-64-clang-release-3f9a1c0b27d4: one compiler, one build type, one option set
          build/                             the CMake build tree: every dependency and engine object, compiled once
          lib/                               libSturdyEngine.a (or SturdyEngine.lib), its system-library list, the library version file
          SturdyEngineConfig.cmake           what `find_package(SturdyEngine)` reads; SturdyEngine.flags.json for other build systems
          complete.json                      written last: the version, the source fingerprint and the date of the last successful publish

Every other part of the build asks this one file where things are -- CMake (cmake/SturdyStore.cmake), the Rust build script (Rust/sturdy-sys/build.rs) and
anything else that wants the engine -- so they cannot disagree. Python 3 is already needed to build the engine.

Commands (all print their result on stdout):
    root                                            the store root for this machine
    version                                         the engine version, read from Foundation/Version.hpp
    sources [--repo R]                              where third-party sources live (the checkout's .cache/deps if it has one, else the store's)
    dir   [--create] <config options>               the directory of one configuration
    key   <config options>                          just the configuration's directory name
    fingerprint [--repo R]                          a hash of the engine's sources: same hash, same engine
    status <config options>                         JSON: whether a complete, current publish exists for this configuration
    run   --dir D -- <command...>                   run a command holding the configuration's build lock (one builder at a time)
    migrate [--yes]                                 move an older checkout's .cache/deps and .cache/ccache into the store (dry run without --yes)
    ensure [--build-type T] [--cxx C] [--arg=NAME=VALUE]...
                                                    print the directory of a current published engine for this configuration, building it
                                                    in the store first (once, under the lock) if there is none
    publish ...                                     copy a finished build into the store (called by the SturdyEnginePublish target)

Config options: --os --arch --compiler --build-type, and --arg NAME=VALUE for every option that changes the binaries (path-valued names are ignored).
"""
import argparse
import hashlib
import json
import os
import platform
import re
import shutil
import subprocess
import sys
import time
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
HEADER_EXTENSIONS = {".hpp", ".h", ".hh", ".inl"}
# Directories whose contents decide what the engine compiles to; everything else (build trees, caches, tests) is ignored by the fingerprint.
FINGERPRINT_SKIP = {".git", ".cache", "build", "target", "__pycache__", "tests", "examples", "Demos", "plans", "Logs", "node_modules"}


def engine_version(repo=REPO):
    text = (repo / "Foundation" / "src" / "Foundation" / "Version.hpp").read_text()
    parts = [re.search(rf"#define STURDY_VERSION_{name} (\d+)", text) for name in ("MAJOR", "MINOR", "PATCH")]
    stage = re.search(r'#define STURDY_VERSION_STAGE "([A-Za-z0-9.]*)"', text)
    if not all(parts) or stage is None:
        sys.exit("sturdy_store: Foundation/Version.hpp does not define the version")
    number = ".".join(p.group(1) for p in parts)
    return f"{number}-{stage.group(1)}" if stage.group(1) else number


def store_root(environ=os.environ, system=None):
    """The store root: STURDY_ENGINE_HOME if set, else the per-OS default."""
    override = environ.get("STURDY_ENGINE_HOME")
    if override:
        return Path(override)
    system = system or platform.system()
    home = Path(environ.get("HOME") or environ.get("USERPROFILE") or Path.home())
    if system == "Windows":
        local = environ.get("LOCALAPPDATA")
        return Path(local) / "SturdyEngine" if local else home / "AppData" / "Local" / "SturdyEngine"
    if system == "Darwin":
        return home / "Library" / "Application Support" / "SturdyEngine"
    data = environ.get("XDG_DATA_HOME")
    return (Path(data) if data else home / ".local" / "share") / "SturdyEngine"


def host_os():
    return {"Linux": "linux", "Darwin": "macos", "Windows": "windows"}.get(platform.system(), platform.system().lower())


def host_arch():
    machine = platform.machine().lower()
    return {"amd64": "x86-64", "x86_64": "x86-64", "arm64": "arm64", "aarch64": "arm64"}.get(machine, machine)


PATH_LIKE = re.compile(r"(_DIR|_PATH|_DIRECTORY|_FILE|_ROOT|_PREFIX|_LAUNCHER|_EXECUTABLE|_HOME)$|^CMAKE_(MODULE|PREFIX|INSTALL|BINARY)")


def config_key(os_name, arch, compiler, build_type, args):
    """The directory name of one configuration. The option part is a hash of every option that changes the compiled code (sorted, path-valued
    options left out, so moving a checkout or a cache does not change it)."""
    def bare(argument):
        return argument[2:] if argument.startswith("-D") else argument

    meaningful = sorted(bare(a) for a in args if "=" in a and not PATH_LIKE.search(bare(a).split("=", 1)[0].split(":", 1)[0]))
    digest = hashlib.sha256("\n".join(meaningful).encode()).hexdigest()[:12]
    return "-".join(part for part in (os_name, arch, compiler, (build_type or "default").lower(), digest) if part)


def config_dir(root, version, key):
    return Path(root) / version / key


def fingerprint(repo=REPO):
    """A hash of the engine's source: file names, sizes and modification times of everything that is compiled into it."""
    digest = hashlib.sha256()
    roots = [p for p in sorted(repo.iterdir()) if (p.is_dir() and (p / "CMakeLists.txt").exists() and p.name not in FINGERPRINT_SKIP) or p.name in ("cmake", "Shaders", "Fonts", "thirdparty")]
    for top in [repo / "CMakeLists.txt", *roots]:
        paths = [top] if top.is_file() else sorted(p for p in top.rglob("*") if p.is_file())
        for path in paths:
            relative = path.relative_to(repo)
            if any(part in FINGERPRINT_SKIP for part in relative.parts):
                continue
            stat = path.stat()
            digest.update(f"{relative.as_posix()}|{stat.st_size}|{stat.st_mtime_ns // 1_000_000}\n".encode())
    return digest.hexdigest()[:20]



# ---- the source hash ----------------------------------------------------------------------------------------------------------------

def run_git(repo, *arguments, env=None):
    result = subprocess.run(["git", "-C", str(repo), *arguments], capture_output=True, text=True, env=env)
    return result.stdout.strip() if result.returncode == 0 else None


def git_info(repo=REPO):
    """What git would record if this tree were committed now, without recording anything.

    `tree` is the hash of the tree object a commit of the working tree (every file git does not ignore, committed or not) would have. It is the same
    for the same contents whoever made them, whenever, so it identifies the source exactly: equal to HEAD's tree when nothing changed, different the
    moment a byte does. (A commit's own hash also covers its parent, author and time, which cannot be known before it exists.) `commit` is HEAD's
    hash and `dirty` says the working tree differs from it. No repository (a source archive) falls back to a hash of the file list: `fp-<fingerprint>`.

    The repository is not touched: the tree is built in a temporary index and object directory (the repository's objects are read through an alternate),
    so `git add` leaves nothing behind in `.git`.
    """
    repo = Path(repo)
    git_dir = run_git(repo, "rev-parse", "--absolute-git-dir")
    if git_dir is None:
        return {"tree": "fp-" + fingerprint(repo), "commit": "", "dirty": False, "source": "files"}
    head_tree = run_git(repo, "rev-parse", "--verify", "-q", "HEAD^{tree}") or ""
    commit = run_git(repo, "rev-parse", "--verify", "-q", "HEAD") or ""
    import tempfile
    with tempfile.TemporaryDirectory(prefix="sturdy-git-") as tmp:
        index = Path(tmp) / "index"
        real_index = Path(git_dir) / "index"
        if real_index.exists():
            shutil.copyfile(real_index, index)  # keeps git's stat cache, so unchanged files are not re-read
        (Path(tmp) / "objects").mkdir()
        env = dict(os.environ, GIT_INDEX_FILE=str(index), GIT_OBJECT_DIRECTORY=str(Path(tmp) / "objects"),
                   GIT_ALTERNATE_OBJECT_DIRECTORIES=str(Path(git_dir) / "objects"))
        if run_git(repo, "add", "-A", "--", ".", env=env) is None:
            return {"tree": "fp-" + fingerprint(repo), "commit": commit, "dirty": True, "source": "files"}
        tree = run_git(repo, "write-tree", env=env) or ""
    return {"tree": tree, "commit": commit, "dirty": tree != head_tree, "source": "git"}


def source_hash(repo=REPO):
    return git_info(repo)["tree"]


MARKER_RE = re.compile(rb"STURDY_BUILD_INFO:version=([^;]*);hash=([^;]*);END")


def archive_info(path):
    """The version and source hash a built library reports from the inside: the generated `sturdy_git_hash` translation unit carries them as a marker
    string, so the binary itself can be asked (no need to link or run it). Returns (version, hash) or None."""
    import mmap
    try:
        with open(path, "rb") as handle, mmap.mmap(handle.fileno(), 0, access=mmap.ACCESS_READ) as data:
            found = MARKER_RE.search(data)
            return (found.group(1).decode(), found.group(2).decode()) if found else None  # read before the mapping closes
    except (OSError, ValueError):
        return None


def sources_dir(repo=REPO, root=None):
    """Where third-party sources live: a checkout that already downloaded them next to itself (`.cache/deps`) keeps using that copy rather than fetching
    tens of gigabytes again; everything else shares the store's `<version>/sources`. CMake, Rust and `ensure` all use this rule."""
    legacy = Path(repo) / ".cache" / "deps"
    if legacy.is_dir():
        return legacy
    return Path(root or store_root()) / engine_version(Path(repo)) / "sources"


def read_complete(directory):
    marker = Path(directory) / "complete.json"
    try:
        return json.loads(marker.read_text())
    except (OSError, ValueError):
        return None


def status(directory, repo=REPO):
    """Whether a build in `directory` may be used for this checkout: it was published complete, its recorded version and source hash are the checkout's,
    and the library itself reports the same version and hash from the inside."""
    marker = read_complete(directory)
    result = {"dir": str(directory), "complete": marker is not None, "current": False, "version": marker.get("version") if marker else None,
              "hash": marker.get("source_hash") if marker else None, "reason": ""}
    if marker is None:
        result["reason"] = "nothing published"
        return result
    version = engine_version(Path(repo))
    wanted = source_hash(repo)
    if marker.get("version") != version:
        result["reason"] = f"published version {marker.get('version')} is not {version}"
    elif marker.get("source_hash") != wanted:
        result["reason"] = "the sources changed since this build was published"
    else:
        library = None
        for name in ("libSturdyEngine.a", "SturdyEngine.lib", shared_library_name("linux"), shared_library_name("macos"), shared_library_name("windows")):
            if (Path(directory) / "lib" / name).exists():
                library = Path(directory) / "lib" / name
                break
        inside = archive_info(library) if library else None
        if library is None:
            result["reason"] = "the published library is missing"
        elif inside is None:
            result["reason"] = "the library does not report a version and hash"
        elif inside != (version, wanted):
            result["reason"] = f"the library reports {inside[0]} / {inside[1][:12]}, expected {version} / {wanted[:12]}"
        else:
            result["current"] = True
    return result


# ---- locking ------------------------------------------------------------------------------------------------------------------------

class BuildLock:
    """An exclusive lock on a configuration, held across processes: two builds of the same configuration (two cargo workspaces, a CMake configure
    and a Rust build) take turns instead of corrupting one build tree."""

    def __init__(self, directory):
        self.path = Path(directory) / ".build.lock"
        self.handle = None

    def __enter__(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        self.handle = open(self.path, "a+")
        waited = False
        while True:
            try:
                if os.name == "nt":
                    import msvcrt
                    self.handle.seek(0)
                    msvcrt.locking(self.handle.fileno(), msvcrt.LK_NBLCK, 1)
                else:
                    import fcntl
                    fcntl.flock(self.handle, fcntl.LOCK_EX | fcntl.LOCK_NB)
                break
            except OSError:
                if not waited:
                    print(f"sturdy_store: waiting for another build of {self.path.parent.name} to finish...", file=sys.stderr, flush=True)
                    waited = True
                time.sleep(0.5)
        return self

    def __exit__(self, *exc):
        try:
            if os.name == "nt":
                import msvcrt
                self.handle.seek(0)
                msvcrt.locking(self.handle.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                import fcntl
                fcntl.flock(self.handle, fcntl.LOCK_UN)
        finally:
            self.handle.close()



GIT_SOURCE_TEMPLATE = """// Generated by tools/sturdy_store.py on every build; rewritten only when the sources or the version change. Do not edit.
// The engine reporting its own version and source hash: sturdy_git_hash() is the hash of the tree a commit of the sources would contain (the same
// for the same contents, committed or not), sturdy_git_commit() the HEAD commit it was built on, sturdy_git_dirty() whether they differ.
extern "C" {{

// A fixed marker inside the binary: tools read the version and hash straight out of a built archive or library with it.
extern const char sturdy_build_info_marker[];
[[gnu::used]] const char sturdy_build_info_marker[] = "STURDY_BUILD_INFO:version={version};hash={tree};END";

const char *sturdy_git_hash(void) {{ return "{tree}"; }}
const char *sturdy_git_commit(void) {{ return "{commit}"; }}
int sturdy_git_dirty(void) {{ return {dirty}; }}

}}
"""


def write_git_source(repo, output):
    info = git_info(repo)
    text = GIT_SOURCE_TEMPLATE.format(version=engine_version(repo), tree=info["tree"], commit=info["commit"], dirty=1 if info["dirty"] else 0)
    if output.exists() and output.read_text() == text:
        return  # unchanged: leave the timestamp alone so nothing rebuilds
    output.parent.mkdir(parents=True, exist_ok=True)
    output.write_text(text)


# ---- publishing ---------------------------------------------------------------------------------------------------------------------

def link_or_copy(source, target):
    """A hard link where the file system allows it (no second copy of a 600 MB archive), a copy otherwise."""
    target = Path(target)
    target.parent.mkdir(parents=True, exist_ok=True)
    if target.exists() or target.is_symlink():
        target.unlink()
    try:
        os.link(source, target)
    except OSError:
        shutil.copy2(source, target)


def publish_headers(repo, include_dir):
    """Every engine header, under its include path (`<Package>/Header.hpp`), once per version."""
    count = 0
    for package in sorted(repo.iterdir()):
        src = package / "src"
        if not (package / "CMakeLists.txt").exists() or not src.is_dir() or package.name in FINGERPRINT_SKIP:
            continue
        for path in src.rglob("*"):
            if path.is_file() and path.suffix in HEADER_EXTENSIONS:
                target = include_dir / path.relative_to(src)
                if not target.exists() or target.stat().st_mtime_ns < path.stat().st_mtime_ns or target.stat().st_size != path.stat().st_size:
                    link_or_copy(path, target)
                count += 1
    nested = repo / "WindowManager" / "Providers"
    if nested.is_dir():  # packages nested inside another (the GLFW window provider)
        for provider in sorted(nested.iterdir()):
            src = provider / "src"
            if src.is_dir():
                for path in src.rglob("*"):
                    if path.is_file() and path.suffix in HEADER_EXTENSIONS:
                        link_or_copy(path, include_dir / path.relative_to(src))
                        count += 1
    return count


def probe_flags(compile_commands, probe_source):
    """The compile flags (definitions, include directories, standard) the engine's own code is built with, from the probe's compile command."""
    import shlex
    for entry in json.loads(Path(compile_commands).read_text()):
        if Path(entry["file"]).as_posix().endswith(Path(probe_source).as_posix()):
            words = shlex.split(entry.get("command") or " ".join(entry["arguments"]))
            defines, includes, system_includes, other, index = [], [], [], [], 1
            while index < len(words):
                word = words[index]
                if word in ("-isystem", "-I", "-iquote") and index + 1 < len(words):
                    (system_includes if word == "-isystem" else includes).append(words[index + 1])
                    index += 2
                    continue
                if word.startswith("-I") and len(word) > 2:
                    includes.append(word[2:])
                elif word.startswith("-D"):
                    defines.append(word[2:])
                elif word.startswith(("-std=", "-nostdinc", "-fno-", "-m")) or word in ("-fPIC",):
                    other.append(word)
                index += 1
            return {"compiler": words[0], "defines": defines, "include_dirs": includes, "system_include_dirs": system_includes, "flags": other}
    sys.exit(f"sturdy_store: {probe_source} has no entry in {compile_commands}")


def relative_to_root(path, root):
    """`${_STURDY_ROOT}/...` when the path is inside the store (so the published files hold no absolute path of their own), else the path itself."""
    try:
        return "${_STURDY_ROOT}/" + Path(path).resolve().relative_to(Path(root).resolve()).as_posix()
    except ValueError:
        return Path(path).as_posix()


CONFIG_TEMPLATE = '''# Generated by tools/sturdy_store.py when SturdyEngine {version} was published. Do not edit.
# find_package(SturdyEngine {version} CONFIG) -> the imported target Sturdy::Engine: one static library holding the engine and every dependency
# beneath it, the headers, the compile definitions and the system libraries a program needs.
get_filename_component(_STURDY_CONFIG_DIR "${{CMAKE_CURRENT_LIST_FILE}}" DIRECTORY)
get_filename_component(_STURDY_ROOT "${{_STURDY_CONFIG_DIR}}/../.." ABSOLUTE)

if(NOT TARGET Sturdy::Engine)
    add_library(Sturdy::Engine STATIC IMPORTED)
    set_target_properties(Sturdy::Engine PROPERTIES
        IMPORTED_LOCATION "${{_STURDY_CONFIG_DIR}}/lib/{archive}"
        IMPORTED_LINK_INTERFACE_LANGUAGES CXX
        INTERFACE_INCLUDE_DIRECTORIES "{includes}"
        INTERFACE_COMPILE_DEFINITIONS "{defines}"
        INTERFACE_COMPILE_OPTIONS "{compile_options}"
        INTERFACE_LINK_OPTIONS "{link_options}"
        INTERFACE_LINK_LIBRARIES "{link_libs}")
    # The third-party and C++ runtime headers, as system headers and in the order the engine was compiled with (the runtime's must come before any other).
    target_include_directories(Sturdy::Engine SYSTEM INTERFACE "{system_includes}")
endif()
set(SturdyEngine_VERSION "{version}")
set(SturdyEngine_GIT_HASH "{git_hash}")
set(SturdyEngine_CONFIG_DIR "${{_STURDY_CONFIG_DIR}}")
set(SturdyEngine_FOUND TRUE)
'''

VERSION_TEMPLATE = '''set(PACKAGE_VERSION "{version_number}")
if(PACKAGE_FIND_VERSION VERSION_GREATER PACKAGE_VERSION)
    set(PACKAGE_VERSION_COMPATIBLE FALSE)
else()
    set(PACKAGE_VERSION_COMPATIBLE TRUE)
    if(PACKAGE_FIND_VERSION STREQUAL PACKAGE_VERSION)
        set(PACKAGE_VERSION_EXACT TRUE)
    endif()
endif()
'''


def shared_library_name(os_name):
    return {"windows": "sturdy.dll", "macos": "libsturdy.dylib"}.get(os_name, "libsturdy.so")


def publish_shared(args):
    """A shared build's one product for other languages: the C ABI library under the name the bindings look for, plus the headers and the marker."""
    repo = Path(args.repo)
    cfg = Path(args.cfg_dir)
    version = engine_version(repo)
    link_or_copy(args.shared_library, cfg / "lib" / shared_library_name(args.os))
    count = publish_headers(repo, cfg.parent / "include")
    (cfg / "lib" / "version.txt").write_text(version + "\n")
    info = git_info(repo)
    (cfg / "complete.json").write_text(json.dumps({"version": version, "source_hash": info["tree"], "git_commit": info["commit"], "git_dirty": info["dirty"],
                                                   "published": time.strftime("%Y-%m-%dT%H:%M:%S"), "headers": count, "shared": True}, indent=1))
    print(f"sturdy_store: published the SturdyEngine {version} C ABI library to {cfg}")


def publish(args):
    if args.shared_library:
        return publish_shared(args)
    repo = Path(args.repo)
    cfg = Path(args.cfg_dir)
    version = engine_version(repo)
    version_dir = cfg.parent
    root = version_dir.parent
    archive_name = "SturdyEngine.lib" if os.name == "nt" or args.os == "windows" else "libSturdyEngine.a"
    link_or_copy(args.archive, cfg / "lib" / archive_name)
    system_libs = []
    if args.system_libs and Path(args.system_libs).exists():
        system_libs = [name for name in Path(args.system_libs).read_text().strip().split(";") if name]
        link_or_copy(args.system_libs, cfg / "lib" / "SturdyEngine.system-libs.txt")
    runtime = []
    if args.runtime_libs and Path(args.runtime_libs).exists():
        runtime = [name for name in Path(args.runtime_libs).read_text().strip().split(";") if name]
    count = publish_headers(repo, version_dir / "include")
    flags = probe_flags(args.compile_commands, args.probe_source)
    # The engine's own include/ is the published one; third-party includes stay where the build found them (the store's sources/, so relative).
    def is_engine_dir(directory):
        """`<repo>/<Package>/src` and `<repo>/<Package>`: replaced by the published include directory."""
        path = Path(directory).resolve()
        for candidate in (path, path.parent):
            if candidate.parent == repo.resolve() and (candidate / "CMakeLists.txt").exists():
                return True
        return False

    includes = [relative_to_root(version_dir / "include", root)] + [relative_to_root(d, root) for d in flags["include_dirs"] if not is_engine_dir(d)]
    system_includes = [relative_to_root(d, root) for d in flags["system_include_dirs"]]
    # A build that carries its own C++ runtime (the self-contained one) leaves it out of the merged archive; a consumer links the same runtime, after the
    # archive and ahead of the system libraries, with the standard library's own link-time defaults turned off.
    link_libs = [relative_to_root(r, root) for r in runtime] + system_libs + (["pthread", "dl"] if args.os == "linux" else [])
    link_options = ["-nostdlib++", "--unwindlib=none"] if runtime else []
    (cfg / "SturdyEngineConfig.cmake").write_text(CONFIG_TEMPLATE.format(
        version=version, archive=archive_name, includes=";".join(includes), system_includes=";".join(system_includes),
        defines=";".join(flags["defines"]), compile_options=";".join(flags["flags"]), link_options=";".join(link_options), link_libs=";".join(link_libs), git_hash=git_info(repo)["tree"]))
    number = version.split("-")[0]
    (cfg / "SturdyEngineConfigVersion.cmake").write_text(VERSION_TEMPLATE.format(version_number=number))
    (cfg / "SturdyEngine.flags.json").write_text(json.dumps({"version": version, **flags, "archive": f"lib/{archive_name}", "system_libs": system_libs, "runtime_libs": runtime,
                                                              "include_dir": "../include"}, indent=1))
    (cfg / "lib" / "version.txt").write_text(version + "\n")
    info = git_info(repo)
    inside = archive_info(cfg / "lib" / archive_name)
    if inside is not None and inside != (version, info["tree"]):
        sys.exit(f"sturdy_store: the library reports {inside[0]} / {inside[1]} but the sources are {version} / {info['tree']}: it was built from other sources")
    (cfg / "complete.json").write_text(json.dumps({"version": version, "source_hash": info["tree"], "git_commit": info["commit"], "git_dirty": info["dirty"],
                                                   "published": time.strftime("%Y-%m-%dT%H:%M:%S"), "headers": count}, indent=1))
    print(f"sturdy_store: published SturdyEngine {version} ({info['tree'][:12]}{'+' if info['dirty'] else ''}) to {cfg}")



def detect_compiler(cxx):
    """`clang18`, `gcc14`, `msvc19`: the compiler part of a configuration's name, from the compiler itself."""
    try:
        output = subprocess.run([cxx, "--version"], capture_output=True, text=True).stdout
    except OSError:
        return Path(cxx).stem
    for name, pattern in (("clang", r"clang version (\d+)"), ("gcc", r"\(GCC\)[^\n]* (\d+)\.|g\+\+[^\n]* (\d+)\.")):
        found = re.search(pattern, output)
        if found and name in output.lower():
            return name + next(g for g in found.groups() if g)
    return re.sub(r"[^a-z0-9]", "", Path(cxx).stem.lower())


def ensure(args):
    """Makes sure a current, complete publish of the engine exists for this configuration and prints its directory. A build is current when its
    recorded version and source hash are this checkout's AND the library itself reports the same pair from the inside (see `status`); one that is
    already there and current is used as it is; otherwise the engine (and every dependency under it) is configured and built once in the store, under the configuration's lock,
    so every later caller -- another project, another cargo profile, another language -- finds it ready."""
    repo = Path(args.repo)
    cxx = args.cxx or os.environ.get("CXX") or shutil.which("clang++") or shutil.which("g++") or "c++"
    cc = args.cc or os.environ.get("CC") or shutil.which("clang") or shutil.which("gcc") or "cc"
    compiler = detect_compiler(cxx)
    key = config_key(args.os, args.arch, compiler, args.build_type, args.arg)
    root = store_root()
    version = engine_version(repo)
    directory = config_dir(root, version, key)
    state = status(directory, repo)
    if state["complete"] and state["current"] and not args.force:
        print(directory)
        return 0
    if state["complete"] and not state["current"]:
        print(f"sturdy_store: the published build is not current ({state['reason']}); rebuilding", file=sys.stderr)
    sources = sources_dir(repo, root)
    sources.mkdir(parents=True, exist_ok=True)
    with BuildLock(directory):
        state = status(directory, repo)
        if state["complete"] and state["current"] and not args.force:
            print(directory)
            return 0
        build = directory / "build"
        configure = ["cmake", "-S", str(repo), "-B", str(build), "-G", "Ninja", f"-DCMAKE_BUILD_TYPE={args.build_type or 'Release'}",
                     f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_CXX_COMPILER={cxx}", "-DSTURDY_PUBLISH_TO_STORE=ON", "-DSTURDY_BUILD_MERGED_ARCHIVE=ON",
                     f"-DSTURDY_STORE_CONFIG_DIR={directory}", f"-DSTURDY_DEPS_CACHE_DIR={sources}", "-DBUILD_TESTING=OFF",
                     "-DSTURDY_BUILD_RUNTIME_DEMO=OFF"]
        configure += [a if a.startswith("-D") else f"-D{a}" for a in args.arg]
        print("sturdy_store: " + " ".join(configure), file=sys.stderr, flush=True)
        if subprocess.call(configure, stdout=sys.stderr) != 0:
            return 1
        if subprocess.call(["cmake", "--build", str(build), "--target", "SturdyEnginePublish", "--parallel"], stdout=sys.stderr) != 0:
            return 1
        built = status(directory, repo)
        if not built["current"]:
            print(f"sturdy_store: the build finished but is not usable for this checkout: {built['reason']}", file=sys.stderr)
            return 1
    print(directory)
    return 0



def directory_size(path):
    total = 0
    for base, _, files in os.walk(path):
        for name in files:
            try:
                total += os.lstat(os.path.join(base, name)).st_size
            except OSError:
                pass
    return total


def migrate(args):
    """Moves what an older checkout kept next to itself into the store: `.cache/deps` (third-party sources) and `.cache/ccache` (compiled objects).
    Only what the store does not already have is moved. A dry run unless --yes: these are tens of gigabytes."""
    repo = Path(args.repo)
    root = store_root()
    version = engine_version(repo)
    plan = [(repo / ".cache" / "deps", root / version / "sources"), (repo / ".cache" / "ccache", root / "ccache")]
    for source, target in plan:
        if not source.is_dir():
            print(f"nothing to move: {source} does not exist")
            continue
        entries = [e for e in sorted(source.iterdir()) if not (target / e.name).exists()]
        size = sum(directory_size(e) if e.is_dir() else e.stat().st_size for e in entries)
        print(f"{source} -> {target}: {len(entries)} entries, {size / 2**30:.1f} GiB to move ({len(list(source.iterdir())) - len(entries)} already there)")
        if args.yes:
            target.mkdir(parents=True, exist_ok=True)
            for entry in entries:
                shutil.move(str(entry), str(target / entry.name))
    if not args.yes:
        print("dry run: add --yes to move them (a checkout whose build directories point at the old paths needs a re-configure afterwards)")
    return 0


# ---- command line -------------------------------------------------------------------------------------------------------------------

def add_config_options(parser):
    parser.add_argument("--os", default=host_os())
    parser.add_argument("--arch", default=host_arch())
    parser.add_argument("--compiler", default="")
    parser.add_argument("--build-type", default="")
    parser.add_argument("--arg", action="append", default=[], help="NAME=VALUE of an option that changes the binaries")
    parser.add_argument("--repo", default=str(REPO))


def resolve_dir(args):
    repo = Path(args.repo)
    key = config_key(args.os, args.arch, args.compiler, args.build_type, args.arg)
    return config_dir(store_root(), engine_version(repo), key)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = parser.add_subparsers(dest="command", required=True)
    sub.add_parser("root")
    version = sub.add_parser("version")
    version.add_argument("--repo", default=str(REPO))
    for name in ("dir", "key", "status"):
        command = sub.add_parser(name)
        add_config_options(command)
        if name == "dir":
            command.add_argument("--create", action="store_true")
    gi = sub.add_parser("git-info")
    gi.add_argument("--repo", default=str(REPO))
    gs = sub.add_parser("git-source", help="write the C++ source that makes the engine report its own version and source hash (rewritten only when it changes)")
    gs.add_argument("--repo", default=str(REPO))
    gs.add_argument("--output", required=True)
    vf = sub.add_parser("verify", help="exit 0 only if a published build in this directory is current for the checkout")
    vf.add_argument("--dir", required=True)
    vf.add_argument("--repo", default=str(REPO))
    src = sub.add_parser("sources")
    src.add_argument("--repo", default=str(REPO))
    finger = sub.add_parser("fingerprint")
    finger.add_argument("--repo", default=str(REPO))
    run = sub.add_parser("run")
    run.add_argument("--dir", required=True)
    run.add_argument("command_line", nargs=argparse.REMAINDER)
    mig = sub.add_parser("migrate")
    mig.add_argument("--repo", default=str(REPO))
    mig.add_argument("--yes", action="store_true", help="actually move (default: show what would move)")
    ens = sub.add_parser("ensure")
    add_config_options(ens)
    ens.add_argument("--cc", default="")
    ens.add_argument("--cxx", default="")
    ens.add_argument("--force", action="store_true", help="rebuild even when a current publish exists")
    pub = sub.add_parser("publish")
    pub.add_argument("--repo", default=str(REPO))
    pub.add_argument("--cfg-dir", required=True)
    pub.add_argument("--archive", default="")
    pub.add_argument("--shared-library", default="", help="publish the C ABI shared library instead of the merged archive")
    pub.add_argument("--system-libs", default="")
    pub.add_argument("--runtime-libs", default="", help="file listing the C++ runtime archives a consumer must link")
    pub.add_argument("--compile-commands", default="")
    pub.add_argument("--probe-source", default="cmake/archive/probe.cpp")
    pub.add_argument("--os", default=host_os())
    args = parser.parse_args()

    if args.command == "root":
        print(store_root())
    elif args.command == "version":
        print(engine_version(Path(args.repo)))
    elif args.command == "key":
        print(config_key(args.os, args.arch, args.compiler, args.build_type, args.arg))
    elif args.command == "dir":
        directory = resolve_dir(args)
        if args.create:
            directory.mkdir(parents=True, exist_ok=True)
        print(directory)
    elif args.command == "status":
        print(json.dumps(status(resolve_dir(args), Path(args.repo))))
    elif args.command == "git-info":
        print(json.dumps(git_info(Path(args.repo))))
    elif args.command == "git-source":
        write_git_source(Path(args.repo), Path(args.output))
    elif args.command == "verify":
        state = status(Path(args.dir), Path(args.repo))
        print(json.dumps(state))
        return 0 if state["current"] else 1
    elif args.command == "sources":
        print(sources_dir(Path(args.repo)))
    elif args.command == "fingerprint":
        print(fingerprint(Path(args.repo)))
    elif args.command == "run":
        command_line = args.command_line[1:] if args.command_line[:1] == ["--"] else args.command_line
        with BuildLock(args.dir):
            return subprocess.call(command_line)
    elif args.command == "migrate":
        return migrate(args)
    elif args.command == "ensure":
        return ensure(args)
    elif args.command == "publish":
        publish(args)
    return 0


if __name__ == "__main__":
    sys.exit(main())
