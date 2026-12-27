"""Bundle the same agent instructions in SDK wheels and source archives."""
from pathlib import Path
import shutil

from setuptools import setup
from setuptools.command.build_py import build_py
from setuptools.command.sdist import sdist


def copy_skill(destination):
    root = Path(__file__).resolve().parent
    target = Path("altirra_bridge") / "skills" / "altirra-bridge"
    source = root.parents[1] / "skills" / "altirra-bridge"
    if not source.is_dir():  # Building from an SDK source archive.
        source = root / target
    if source.is_dir():
        shutil.copytree(source, Path(destination) / target, dirs_exist_ok=True)


class BuildSDK(build_py):
    def run(self):
        super().run()
        copy_skill(self.build_lib)


class SourceSDK(sdist):
    def make_release_tree(self, base_dir, files):
        super().make_release_tree(base_dir, files)
        copy_skill(base_dir)


setup(cmdclass={"build_py": BuildSDK, "sdist": SourceSDK})
