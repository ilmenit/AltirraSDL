"""Exercise the actual Windows Nightly helper after a replacement fails to start."""
from pathlib import Path
import os
import re
import subprocess
import tempfile
import unittest
from zipfile import ZipFile


@unittest.skipUnless(os.name == "nt", "Requires Windows PowerShell and Windows executables")
class NightlyWindowsInstallerTest(unittest.TestCase):
    def test_rollback_restores_files(self):
        source = Path(__file__).resolve().parents[1] / (
            "src/AltirraSDL/source/app/nightly_install.cpp"
        )
        helper = re.search(r'R"ps\((.*?)\)ps"', source.read_text(encoding="utf-8"), re.S)[1]
        system = Path(os.environ["SystemRoot"]) / "System32"
        previous = (system / "whoami.exe").read_bytes()

        with tempfile.TemporaryDirectory(
            prefix="Altirra Nightly test ", ignore_cleanup_errors=True
        ) as temporary:
            root = Path(temporary)
            stage = root / ".altirrasdl-update-fixture"
            stage.mkdir()
            package = stage / "nightly.zip"
            program = root / "AltirraSDL.exe"
            version = root / "build-version.txt"
            report = root / "result.txt"
            script = root / "installer.ps1"

            program.write_bytes(previous)
            version.write_text("old")
            script.write_text(helper)
            with ZipFile(package, "w") as archive:
                archive.writestr("AltirraSDL.exe", b"Invalid Windows executable")
                archive.writestr("build-version.txt", "new")
                archive.writestr("extras/new.txt", "new extra")

            result = subprocess.run(
                [str(system / "WindowsPowerShell/v1.0/powershell.exe"),
                 "-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass",
                 "-File", str(script)],
                env=dict(os.environ, ALTIRRASDL_UPDATE_PARENT=str(2**31 - 1),
                         ALTIRRASDL_UPDATE_PACKAGE=str(package),
                         ALTIRRASDL_UPDATE_PROGRAM=str(program),
                         ALTIRRASDL_UPDATE_REPORT=str(report),
                         ALTIRRASDL_UPDATE_COMMIT="a" * 40),
                timeout=30, capture_output=True, text=True,
            )
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("Nightly update failed", report.read_text())
            self.assertEqual(program.read_bytes(), previous)
            self.assertEqual(version.read_text(), "old")
            self.assertFalse((root / "extras/new.txt").exists())


if __name__ == "__main__":
    unittest.main()
