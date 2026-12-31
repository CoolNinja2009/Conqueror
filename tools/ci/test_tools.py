#!/usr/bin/env python3
"""The tests of tools/version.py, tools/make_media_package.py, run_tests.py, check_media.py and release_notes.py: python tools/ci/test_tools.py"""
import contextlib
import hashlib
import io
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
import check_media  # noqa: E402
import make_media_package  # noqa: E402
import release_notes  # noqa: E402
import run_tests  # noqa: E402
import version  # noqa: E402

CMAKE = "cmake_minimum_required(VERSION 3.24)\r\nproject(Conqueror VERSION {} LANGUAGES C)\r\nset(X_VERSION 0.6.6)\r\n"


class Version(unittest.TestCase):
    def call(self, now, tags, *args):
        """(exit code, output, version in the file after the call)"""
        with tempfile.TemporaryDirectory() as d:
            f, t = Path(d, "CMakeLists.txt"), Path(d, "tags")
            f.write_bytes(CMAKE.format(now).encode())
            t.write_text("\n".join(tags))
            out, err = io.StringIO(), io.StringIO()
            with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
                code = version.main(["--file", str(f), "--tags-file", str(t), *args])
            after = f.read_bytes().decode()
            left = version.text(version.read(f))
            self.assertEqual(after, CMAKE.format(left))        # nothing else changed, also no line ending
            return code, out.getvalue().strip(), left

    def test_first_release(self):
        self.assertEqual(self.call("0.2.0", [], "check"), (0, "0.2.0", "0.2.0"))
        self.assertEqual(self.call("0.2.0", [], "set", "bump"), (0, "0.2.0", "0.2.0"))

    def test_a_beta_does_not_use_the_version(self):
        self.assertEqual(self.call("1.0.0", ["v1.0.0-beta", "v1.0.0-rc.2"], "check"), (0, "1.0.0", "1.0.0"))
        self.assertEqual(self.call("1.0.0", ["v1.0.0-beta"], "set", "bump")[2], "1.0.0")

    def test_bump_after_a_release(self):
        tags = ["v0.2.0", "v0.2.9", "v0.2.10", "v0.1.99", "build-15", "v9", "v0.2.11-rc1", "v0.2.11-beta", "xv3.0.0"]
        self.assertEqual(self.call("0.2.10", tags, "set", "bump"), (0, "0.2.11", "0.2.11"))
        self.assertEqual(self.call("0.2.10", tags, "check")[0], 1)
        self.assertEqual(self.call("0.2.11", tags, "check")[0], 0)

    def test_a_number_of_test_builds_is_not_released(self):
        self.assertEqual(self.call("1.0.1", ["v1.0.0"], "check")[0], 1)
        self.assertEqual(self.call("1.0.1", ["v1.0.0"], "set", "bump"), (0, "1.0.2", "1.0.2"))
        self.assertEqual(self.call("1.0.2", ["v1.0.0", "v1.0.2"], "next")[1], "1.0.3")

    def test_new_minor_and_major_start_at_0(self):
        self.assertEqual(self.call("0.3.0", ["v0.2.7"], "check")[0], 0)
        self.assertEqual(self.call("0.3.7", ["v0.2.7"], "check")[0], 1)
        self.assertEqual(self.call("0.3.7", ["v0.2.7"], "set", "bump")[2], "0.3.0")
        self.assertEqual(self.call("0.2.7", ["v0.2.7"], "set", "minor")[2], "0.3.0")
        self.assertEqual(self.call("0.2.7", ["v0.2.7"], "set", "major")[2], "1.0.0")

    def test_never_lower_than_a_release(self):
        self.assertEqual(self.call("0.2.8", ["v0.2.7", "v0.3.0"], "check")[0], 1)
        self.assertEqual(self.call("0.2.8", ["v0.2.7", "v0.3.0"], "set", "bump"), (1, "", "0.2.8"))

    def test_output_of_ls_remote(self):
        a = "0123456789012345678901234567890123456789"
        got = version.parse_tags([f"{a}\trefs/tags/v0.2.0", f"{a}\trefs/tags/v0.2.1^{{}}", f"{a}\trefs/heads/v0.9.9x"])
        self.assertEqual(got, {(0, 2, 0), (0, 2, 1)})

    def test_limit_and_damaged_line(self):
        self.assertEqual(self.call("0.2.0", ["v0.2.65535"], "next")[0], 1)
        with tempfile.TemporaryDirectory() as d:
            f = Path(d, "x")
            for bad in ("project(Conqueror VERSION 0.2 LANGUAGES C)\n", CMAKE.format("0.2.0") * 2, ""):
                f.write_text(bad)
                self.assertRaises(version.Fault, version.read, f)

    def test_the_real_file(self):
        self.assertEqual(len(version.read(version.ROOT / "CMakeLists.txt")), 3)


class Tests(unittest.TestCase):
    lists = run_tests.load()

    def test_disk_tests_never_run(self):
        names = sorted(run_tests.names_in_cmake())
        for system in self.lists["known_failures"]:
            good, known, out = run_tests.select(names, self.lists, system)
            self.assertFalse(set(self.lists["disk"]) & set(good + known))
            self.assertEqual(sorted(good + known + out), names)

    def test_allow(self):
        self.assertIn("apfs", run_tests.select(["apfs", "fs"], self.lists, "macos", ["apfs"])[0])
        self.assertEqual(run_tests.select(["apfs", "fs"], self.lists, "macos"), (["fs"], [], ["apfs"]))

    def test_a_new_disk_test_stops_the_job(self):
        self.assertRaises(SystemExit, run_tests.select, ["fs", "disk_new"], self.lists, "linux")

    def test_names_of_cmake(self):
        names = run_tests.names_in_cmake()
        self.assertTrue({"fs", "disks_admin", "disk_rust", "remote_rust", "linux_disks", "instant_fs", "vis", "apfs"} <= names)


class Notes(unittest.TestCase):
    def test_notes(self):
        names = ["Conqueror-0.2.1-setup.exe", "Conqueror-0.2.1-portable.zip", "SHA256SUMS", "conqueror_0.2.1_arm64.deb", "conqueror-0.2.1-linux-x86_64-musl.tar.gz"]
        got = release_notes.notes("0.2.1", names, ["One"] * 101, True, True)
        self.assertIn("| `Conqueror-0.2.1-setup.exe` | Windows", got)
        self.assertIn("| `Conqueror-0.2.1-portable.zip` | Windows 10 and 11 (64-bit), portable", got)
        self.assertIn("Alpine", got)
        self.assertIn("(ARM64)", got)
        self.assertNotIn("| `SHA256SUMS`", got)
        self.assertIn("- and 1 more", got)
        self.assertNotIn("test release", got)
        self.assertIn("first release", release_notes.notes("0.2.0", names))

    def test_beta(self):
        got = release_notes.notes("1.0.0-beta", ["Conqueror-1.0.0-beta-setup.exe"])
        self.assertIn("| `Conqueror-1.0.0-beta-setup.exe` | Windows", got)
        self.assertIn("This is a test release", got)
        self.assertIn("programs show 1.0.0.", got)


class MediaPackage(unittest.TestCase):
    def folder(self, d, *names):
        folder = Path(d, "in")
        folder.mkdir()
        for name in names:
            Path(folder, name).write_bytes(name.encode() * 5000)
        return folder

    @unittest.skipUnless(make_media_package.packer(), "no 7-Zip on this computer")
    def test_two_runs_give_the_same_package(self):
        with tempfile.TemporaryDirectory() as d:
            folder = self.folder(d, "ffmpeg.exe", "ffprobe.exe", "avcodec-62.dll")
            first = make_media_package.make("ffmpeg", "n8", folder, Path(d, "a"))
            Path(folder, "ffmpeg.exe").touch()              # a new time changes nothing
            second = make_media_package.make("ffmpeg", "n8", folder, Path(d, "b"))
            self.assertEqual(first, second)
            package = Path(d, "a", "ffmpeg-n8.7z")
            self.assertIn(hashlib.sha256(package.read_bytes()).hexdigest(), first)
            read = check_media.packages(first)[0]
            self.assertEqual(read["url"], "https://github.com/CoolNinja2009/Conqueror/releases/download/media-ffmpeg-n8/ffmpeg-n8.7z")
            self.assertEqual(read["size"], package.stat().st_size)
            self.assertEqual(sorted(read["files"]), ["avcodec-62.dll", "ffmpeg.exe", "ffprobe.exe"])
            self.assertEqual(read["files"]["ffmpeg.exe"], hashlib.sha256(b"ffmpeg.exe" * 5000).hexdigest())

    def test_a_folder_with_a_wrong_file_is_refused(self):
        for more in ("ffplay.exe", "readme.txt"):
            with tempfile.TemporaryDirectory() as d, self.assertRaisesRegex(SystemExit, more):
                make_media_package.make("ffmpeg", "n8", self.folder(d, "ffmpeg.exe", "ffprobe.exe", more), Path(d, "a"))
        with tempfile.TemporaryDirectory() as d, self.assertRaisesRegex(SystemExit, "ffprobe.exe"):
            make_media_package.make("ffmpeg", "n8", self.folder(d, "ffmpeg.exe"), Path(d, "a"))

    def test_the_list_of_the_repository(self):
        found = check_media.packages((HERE.parent.parent / "cmake" / "media_packages.cmake").read_text("utf-8"))
        self.assertEqual([p["name"] for p in found], ["ffmpeg", "mpv"])
        for p in found:
            self.assertIn(f"/media-{p['name']}-{p['version']}/", p["url"])
            self.assertTrue(p["files"])

    def test_a_package_that_changed_is_found(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d, "x.7z")
            f.write_bytes(b"abc")
            good = {"name": "x", "url": f.as_uri(), "size": 3, "sha256": hashlib.sha256(b"abc").hexdigest()}
            self.assertIsNone(check_media.fault(good))
            self.assertIn("SHA-256", check_media.fault({**good, "sha256": "0" * 64}))
            self.assertIn("bytes", check_media.fault({**good, "size": 4}))
            self.assertIn("not online", check_media.fault({**good, "url": Path(d, "none.7z").as_uri()}))


if __name__ == "__main__":
    unittest.main()
