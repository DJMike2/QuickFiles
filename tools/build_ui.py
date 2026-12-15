"""Build the QuickFiles window (C++, Qt 6) into build/ui, and the backend's C++ module into app/core.

Needs CMake, a C++17 compiler, the Qt 6 development files and pybind11 (`pip install pybind11`).
Point CMAKE_PREFIX_PATH at the Qt installation when it is not a system one, for example
CMAKE_PREFIX_PATH=~/Qt/6.12.0/gcc_64 python tools/build_ui.py"""
import os
from pathlib import Path
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "ui"


def main():
    try:
        import pybind11
    except ImportError:
        sys.exit("pybind11 is missing: pip install pybind11")
    configure = ["cmake", "-S", str(ROOT), "-B", str(BUILD), "-DCMAKE_BUILD_TYPE=Release",
                 f"-Dpybind11_DIR={pybind11.get_cmake_dir()}", "-DPYBIND11_FINDPYTHON=ON",
                 f"-DPython_EXECUTABLE={sys.executable}"]
    subprocess.run(configure, check=True)
    # Bound simultaneous C++ compilations now that the build includes InkSkim's PDF engine.
    jobs = os.environ.get("CMAKE_BUILD_PARALLEL_LEVEL") or str(min(os.cpu_count() or 2, 4))
    subprocess.run(["cmake", "--build", str(BUILD), "--config", "Release", "--parallel", jobs], check=True)
    print(BUILD / ("quickfiles.exe" if sys.platform == "win32" else "quickfiles"))


if __name__ == "__main__":
    main()
