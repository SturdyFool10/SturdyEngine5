#!/usr/bin/env python3
"""Tests for tools/sturdy_store.py: where the store is on each OS, what makes two configurations different, locking, fingerprints and publishing."""
import json
import os
import subprocess
import sys
import tempfile
import time
import unittest
from pathlib import Path

TOOLS = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(TOOLS))
import sturdy_store as store  # noqa: E402


class RootTests(unittest.TestCase):
    def test_default_root_on_each_os(self):
        self.assertEqual(store.store_root({"HOME": "/home/me"}, "Linux"), Path("/home/me/.local/share/SturdyEngine"))
        self.assertEqual(store.store_root({"HOME": "/home/me", "XDG_DATA_HOME": "/data"}, "Linux"), Path("/data/SturdyEngine"))
        self.assertEqual(store.store_root({"HOME": "/Users/me"}, "Darwin"), Path("/Users/me/Library/Application Support/SturdyEngine"))
        self.assertEqual(store.store_root({"LOCALAPPDATA": "C:/Users/me/AppData/Local"}, "Windows"), Path("C:/Users/me/AppData/Local/SturdyEngine"))
        self.assertEqual(store.store_root({"USERPROFILE": "C:/Users/me"}, "Windows"), Path("C:/Users/me/AppData/Local/SturdyEngine"))

    def test_override_wins_everywhere(self):
        for system in ("Linux", "Darwin", "Windows"):
            self.assertEqual(store.store_root({"STURDY_ENGINE_HOME": "/elsewhere", "HOME": "/h"}, system), Path("/elsewhere"))

    def test_version_comes_from_the_header(self):
        self.assertEqual(store.engine_version(), "0.0.1-alpha")


class KeyTests(unittest.TestCase):
    def key(self, build_type="Release", args=()):
        return store.config_key("linux", "x86-64", "clang18", build_type, list(args))

    def test_stable_and_sensitive(self):
        self.assertEqual(self.key(), self.key())
        self.assertNotEqual(self.key("Release"), self.key("Debug"))
        self.assertNotEqual(self.key(args=["STURDY_ENABLE_WEBGPU=ON"]), self.key(args=["STURDY_ENABLE_WEBGPU=OFF"]))
        self.assertEqual(self.key(args=["-DA=1", "-DB=2"]), self.key(args=["B=2", "A=1"]))  # order and the -D prefix do not matter

    def test_paths_do_not_split_a_configuration(self):
        base = self.key(args=["STURDY_X=1"])
        for path_option in ("STURDY_DEPS_CACHE_DIR=/a", "CMAKE_TOOLCHAIN_FILE=/t.cmake", "STURDY_COMPILER_LAUNCHER=/ccache", "STURDY_ENGINE_HOME=/h"):
            self.assertEqual(base, self.key(args=["STURDY_X=1", path_option]), path_option)

    def test_leading_d_in_a_name_is_kept(self):
        self.assertNotEqual(self.key(args=["-DDAWN=ON"]), self.key(args=["-DAWN=ON"]))

    def test_directory_layout(self):
        directory = store.config_dir("/root", "0.0.1-alpha", self.key())
        self.assertEqual(directory.parent, Path("/root/0.0.1-alpha"))
        self.assertTrue(directory.name.startswith("linux-x86-64-clang18-release-"))


class FingerprintTests(unittest.TestCase):
    def test_changes_when_a_compiled_source_changes_and_not_for_a_test(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            (repo / "CMakeLists.txt").write_text("project(x)")
            (repo / "Core" / "src").mkdir(parents=True)
            (repo / "Core" / "CMakeLists.txt").write_text("")
            source = repo / "Core" / "src" / "a.cpp"
            source.write_text("int a;")
            (repo / "Core" / "tests").mkdir()
            before = store.fingerprint(repo)
            self.assertEqual(before, store.fingerprint(repo))
            (repo / "Core" / "tests" / "t.cpp").write_text("test")
            self.assertEqual(before, store.fingerprint(repo), "a test file does not change the engine")
            time.sleep(0.01)
            source.write_text("int a; int b;")
            self.assertNotEqual(before, store.fingerprint(repo))


class SourceHashTests(unittest.TestCase):
    def git(self, repo, *args):
        return subprocess.run(["git", "-C", str(repo), "-c", "user.email=t@t", "-c", "user.name=t", *args], capture_output=True, text=True, check=True).stdout.rstrip("\n")

    def test_hash_is_the_tree_a_commit_would_have_and_never_touches_the_repository(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self.git(repo, "init", "-q")
            (repo / "a.txt").write_text("one")
            self.git(repo, "add", "a.txt")
            self.git(repo, "commit", "-q", "-m", "first")
            clean = store.git_info(repo)
            self.assertEqual(clean["tree"], self.git(repo, "rev-parse", "HEAD^{tree}"))
            self.assertFalse(clean["dirty"])
            self.assertEqual(clean["commit"], self.git(repo, "rev-parse", "HEAD"))
            objects_before = self.git(repo, "count-objects", "-v")
            (repo / "a.txt").write_text("two")
            (repo / "new.txt").write_text("untracked")
            dirty = store.git_info(repo)
            self.assertTrue(dirty["dirty"])
            self.assertNotEqual(dirty["tree"], clean["tree"])
            self.assertEqual(self.git(repo, "count-objects", "-v"), objects_before, "computing the hash wrote nothing into .git")
            self.assertEqual(self.git(repo, "status", "--short").splitlines(), [" M a.txt", "?? new.txt"], "the index and the working tree are as they were")
            # What it predicts is what committing really produces.
            self.git(repo, "add", "-A")
            self.git(repo, "commit", "-q", "-m", "second")
            self.assertEqual(self.git(repo, "rev-parse", "HEAD^{tree}"), dirty["tree"])
            self.assertFalse(store.git_info(repo)["dirty"])

    def test_ignored_files_do_not_change_the_hash(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            self.git(repo, "init", "-q")
            (repo / ".gitignore").write_text("build/\n")
            (repo / "a.txt").write_text("one")
            before = store.git_info(repo)["tree"]
            (repo / "build").mkdir()
            (repo / "build" / "junk.o").write_text("x")
            self.assertEqual(store.git_info(repo)["tree"], before)

    def test_without_a_repository_it_falls_back_to_the_file_list(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            (repo / "CMakeLists.txt").write_text("project(x)")
            self.assertTrue(store.git_info(repo)["tree"].startswith("fp-"))


class LockTests(unittest.TestCase):
    def test_two_holders_take_turns(self):
        with tempfile.TemporaryDirectory() as tmp:
            marker = Path(tmp) / "order.txt"
            script = ("import sys,time;from pathlib import Path;m=Path(sys.argv[1]);"
                      "m.open('a').write('start'+sys.argv[2]+'\\n');time.sleep(0.6);m.open('a').write('end'+sys.argv[2]+'\\n')")
            commands = [[sys.executable, str(TOOLS / "sturdy_store.py"), "run", "--dir", tmp, "--", sys.executable, "-c", script, str(marker), n] for n in "12"]
            processes = [subprocess.Popen(c, stderr=subprocess.DEVNULL) for c in commands]
            for process in processes:
                process.wait()
            lines = marker.read_text().split()
            self.assertEqual(len(lines), 4)
            self.assertEqual(lines[0][5:], lines[1][3:], "the second build started before the first one finished: " + str(lines))


class PublishTests(unittest.TestCase):
    def test_publish_writes_a_relocatable_config(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            repo = tmp / "repo"
            for package in ("Foundation", "Core"):
                (repo / package / "src" / package).mkdir(parents=True)
                (repo / package / "CMakeLists.txt").write_text("")
                (repo / package / "src" / package / f"{package}.hpp").write_text("#pragma once")
            (repo / "Foundation" / "src" / "Foundation").mkdir(parents=True, exist_ok=True)
            (repo / "Foundation" / "src" / "Foundation" / "Version.hpp").write_text(
                '#define STURDY_VERSION_MAJOR 1\n#define STURDY_VERSION_MINOR 2\n#define STURDY_VERSION_PATCH 3\n#define STURDY_VERSION_STAGE "beta"\n')
            (repo / "CMakeLists.txt").write_text("")
            root = tmp / "store"
            cfg = root / "1.2.3-beta" / "linux-x86-64-clang18-release-abc"
            archive = tmp / "build" / "libSturdyEngine.a"
            archive.parent.mkdir()
            wanted = store.source_hash(repo)
            archive.write_bytes(b"!<arch>\nxyz" + f"STURDY_BUILD_INFO:version=1.2.3-beta;hash={wanted};END".encode() + b"\0tail")
            libs = tmp / "build" / "libs.txt"
            libs.write_text("wayland-client;ssl\n")
            third_party = root / "1.2.3-beta" / "sources" / "fmt-src" / "include"
            third_party.mkdir(parents=True)
            commands = tmp / "compile_commands.json"
            probe = repo / "cmake" / "archive" / "probe.cpp"
            commands.write_text(json.dumps([{"directory": str(tmp), "file": str(probe), "command":
                f"clang++ -DSPDLOG_COMPILED_LIB -I{repo / 'Core' / 'src'} -I{repo / 'Foundation'} -isystem {third_party} -std=c++26 -c {probe}"}]))
            result = subprocess.run([sys.executable, str(TOOLS / "sturdy_store.py"), "publish", "--repo", str(repo), "--cfg-dir", str(cfg), "--archive", str(archive),
                                     "--system-libs", str(libs), "--compile-commands", str(commands), "--os", "linux"], capture_output=True, text=True)
            self.assertEqual(result.returncode, 0, result.stderr)
            config = (cfg / "SturdyEngineConfig.cmake").read_text()
            self.assertIn("${_STURDY_ROOT}/1.2.3-beta/sources/fmt-src/include", config, "third-party includes inside the store are written relative to it")
            self.assertIn("${_STURDY_ROOT}/1.2.3-beta/include", config)
            self.assertNotIn(str(repo), config, "no path of the engine checkout appears in the published config")
            self.assertNotIn(str(root), config, "no absolute store path appears either: the store can be moved")
            self.assertTrue((root / "1.2.3-beta" / "include" / "Core" / "Core.hpp").exists())
            self.assertEqual((cfg / "lib" / "version.txt").read_text().strip(), "1.2.3-beta")
            self.assertEqual(os.stat(archive).st_ino, os.stat(cfg / "lib" / "libSturdyEngine.a").st_ino, "the archive is hard-linked, not copied")
            self.assertTrue(store.status(cfg, repo)["current"], store.status(cfg, repo))
            # The sources change: the published build is no longer current, and the reason says so.
            time.sleep(0.01)
            (repo / "Core" / "src" / "Core" / "Core.hpp").write_text("#pragma once\nint changed;")
            state = store.status(cfg, repo)
            self.assertFalse(state["current"])
            self.assertIn("sources changed", state["reason"])

    def test_shared_library_is_published_under_the_name_the_bindings_load(self):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            repo = tmp / "repo"
            (repo / "Foundation" / "src" / "Foundation").mkdir(parents=True)
            (repo / "Foundation" / "CMakeLists.txt").write_text("")
            (repo / "CMakeLists.txt").write_text("")
            (repo / "Foundation" / "src" / "Foundation" / "Version.hpp").write_text(
                '#define STURDY_VERSION_MAJOR 1\n#define STURDY_VERSION_MINOR 2\n#define STURDY_VERSION_PATCH 3\n#define STURDY_VERSION_STAGE ""\n')
            built = tmp / "build" / "libFFI.so"
            built.parent.mkdir()
            built.write_bytes(b"ELF")
            cfg = tmp / "store" / "1.2.3" / "linux-x86-64-clang18-release-shared"
            for os_name, name in (("linux", "libsturdy.so"), ("macos", "libsturdy.dylib"), ("windows", "sturdy.dll")):
                result = subprocess.run([sys.executable, str(TOOLS / "sturdy_store.py"), "publish", "--repo", str(repo), "--cfg-dir", str(cfg),
                                         "--shared-library", str(built), "--os", os_name], capture_output=True, text=True)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue((cfg / "lib" / name).exists(), name)
            self.assertEqual(json.loads((cfg / "complete.json").read_text())["version"], "1.2.3")


if __name__ == "__main__":
    unittest.main()
