import os
import errno
import pty
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

BINARY = str(Path(sys.argv.pop(1)).resolve())


class CliTest(unittest.TestCase):
    def run_cli(self, *args, env=None):
        return subprocess.run([BINARY, *args], capture_output=True, text=True, env=env, timeout=10)

    def test_help(self):
        for args in [(), ("--help",)]:
            result = self.run_cli(*args)
            self.assertEqual(result.returncode, 0)
            self.assertIn("stratum plan", result.stdout)

    def test_version(self):
        result = self.run_cli("--version")
        self.assertEqual(result.returncode, 0)
        self.assertRegex(result.stdout, r"^Stratum \d+\.\d+\.\d+-alpha\.\d+ \((native pilot|guest lifecycle only)\)\n$")

    def test_terminal_colors(self):
        env = {**os.environ, "TERM": "xterm-256color"}
        env.pop("NO_COLOR", None)
        def terminal_help(settings):
            master, slave = pty.openpty()
            try:
                proc = subprocess.Popen([BINARY, "--help"], stdout=slave, stderr=slave, env=settings)
                os.close(slave)
                slave = -1
                chunks = []
                while True:
                    try:
                        chunk = os.read(master, 4096)
                    except OSError as error:
                        if error.errno != errno.EIO:
                            raise
                        break
                    if not chunk:
                        break
                    chunks.append(chunk)
                self.assertEqual(proc.wait(timeout=10), 0)
                return b"".join(chunks)
            finally:
                os.close(master)
                if slave != -1:
                    os.close(slave)
        self.assertIn(b"\x1b[1;36m", terminal_help(env))
        self.assertNotIn(b"\x1b[", terminal_help({**env, "NO_COLOR": "1"}))
        self.assertNotIn(b"\x1b[", terminal_help({**env, "TERM": "dumb"}))
        self.assertNotIn("\x1b[", self.run_cli("--help", env=env).stdout)

    def test_bad_arguments(self):
        for args in [("create",), ("plan",), ("--unknown",)]:
            self.assertEqual(self.run_cli(*args).returncode, 2)

    def test_invalid_sizes(self):
        for size in ["0G", "-1G", "1.5G", "1T", "1", "18446744073709551616G", "17179869184G", "17179869183G"]:
            with self.subTest(size=size):
                result = self.run_cli("plan", ".", ".", size, "1M")
                self.assertEqual(result.returncode, 2, result.stdout + result.stderr)

    def test_cache_bounds(self):
        for origin, cache in [("1G", "1G"), ("1G", "2G"), ("100G", "33G")]:
            result = self.run_cli("plan", ".", ".", origin, cache)
            self.assertEqual(result.returncode, 2)

    def test_invalid_owner(self):
        for owner in ("", "1000", "0:1000", "1000:0", "1000:-1", "1000:4294967295", "1:2:3"):
            result = self.run_cli("create", ".", ".", "2G", "1G", "--owner", owner)
            self.assertEqual(result.returncode, 2)
            self.assertIn("UID:GID", result.stderr)

    def test_create_rejects_invalid_inputs(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            result = self.run_cli("create", tmp, tmp, "2G", "3G")
            self.assertEqual(result.returncode, 2)
            result = self.run_cli("create", tmp, str(root / "missing"), "2G", "1G")
            self.assertEqual(result.returncode, 2)
            self.assertEqual(list(root.iterdir()), [])

    def test_lifecycle_refuses_host(self):
        native = "Experimental native lifecycle requires root" in self.run_cli("--help").stdout
        if native and os.getuid() == 0:
            self.skipTest("Do not exercise native administrator lifecycle outside a disposable guest")
        expected = "real root administrator" if native else "isolated test guest"
        with tempfile.TemporaryDirectory() as tmp:
            for command in ("open", "close", "status", "resume-resize"):
                result = self.run_cli(command, tmp)
                self.assertEqual(result.returncode, 2)
                self.assertIn(expected, result.stderr)
            for args in [("resize-plan", tmp, "2G", "1G"), ("resize", tmp, "2G", "1G"), ("create", tmp, tmp, "2G", "1G"),
                         ("create", tmp, tmp, "2G", "1G", "--prepare-only")]:
                result = self.run_cli(*args)
                self.assertEqual(result.returncode, 2)
                self.assertIn(expected, result.stderr)
            self.assertEqual(list(Path(tmp).iterdir()), [])

    def test_missing_directory(self):
        with tempfile.TemporaryDirectory() as tmp:
            self.assertEqual(self.run_cli("plan", tmp, tmp + "/missing", "2G", "1G").returncode, 2)

    def test_read_only_plan(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "origin").mkdir()
            (root / "cache").mkdir()
            (root / "alias").symlink_to(root / "cache", target_is_directory=True)
            before = sorted(str(p.relative_to(root)) for p in root.rglob("*"))
            result = self.run_cli("plan", str(root / "origin"), str(root / "alias"), "2GiB", "64MiB")
            self.assertIn(result.returncode, (0, 1), result.stderr)
            self.assertIn("Both paths share a filesystem", result.stdout)
            self.assertIn("No files or storage mappings were created", result.stdout)
            self.assertEqual(before, sorted(str(p.relative_to(root)) for p in root.rglob("*")))

    def test_missing_tools_and_space(self):
        result = self.run_cli("plan", ".", ".", "17179869180G", "1G",
                              env={**os.environ, "PATH": ""})
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("Missing executable: dmsetup", result.stdout)
        self.assertIn("Insufficient combined free space", result.stdout)


if __name__ == "__main__":
    unittest.main()
