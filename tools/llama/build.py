"""Build the optional QuickFiles CUDA server without changing Setup AI's installation."""
import argparse
import hashlib
from pathlib import Path
import shutil
import subprocess
import sys
import tarfile
import tempfile
import urllib.request

HERE = Path(__file__).resolve().parent
RELEASE = "b12911"
URL = f"https://codeload.github.com/ggml-org/llama.cpp/tar.gz/refs/tags/{RELEASE}"
SHA256 = "6aea76d2a404ef27b62c9234fab854b5652246b532354187f3da21b42705461c"
SOURCES = {
    "src": ("rowpack.h", "rowpack.cu", "draft-projection.h"),
    "common": ("file-drafts.h",),
    "ggml/src/ggml-cuda": ("q6.cuh", "draft-winner.cuh"),
}


def prepare(archive, destination):
    with archive.open("rb") as file:
        if hashlib.file_digest(file, "sha256").hexdigest() != SHA256:
            raise ValueError(f"Unexpected llama.cpp {RELEASE} source archive")
    with tarfile.open(archive) as tar:
        tar.extractall(destination, filter="data")
    source = destination / f"llama.cpp-{RELEASE}"
    for patch in sorted(HERE.glob("*.patch")):
        subprocess.run(["patch", "--batch", "--fuzz=0", "-p1", "-i", patch], cwd=source, check=True)
    for directory, names in SOURCES.items():
        for name in names:
            shutil.copyfile(HERE / name, source / directory / name)
    return source


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--archive", type=Path, help="Use an existing llama.cpp b12911 source archive")
    parser.add_argument("--arch", default="native", help="CMake CUDA architecture, e.g. 86 or 89")
    parser.add_argument("--jobs", type=int, default=2, help="Parallel compiler jobs")
    args = parser.parse_args()
    if sys.platform != "linux" or sys.version_info < (3, 12):
        parser.error("Use Linux with Python 3.12 or newer")
    if args.jobs < 1:
        parser.error("--jobs must be positive")

    root = HERE.parents[1] / "build" / "llama"
    root.mkdir(exist_ok=True, parents=True)
    # Keep each build separate so a failed rebuild cannot break a working server.
    with tempfile.TemporaryDirectory(dir=root) as temp:
        work = Path(temp)
        archive = args.archive
        if archive is None:
            archive = work / "source.tar.gz"
            with urllib.request.urlopen(URL, timeout=120) as response, archive.open("wb") as output:
                shutil.copyfileobj(response, output)
        source = prepare(archive, work)
        build = work / "build"
        subprocess.run([
            "cmake", "-S", source, "-B", build, "-DCMAKE_BUILD_TYPE=Release",
            f"-DCMAKE_CUDA_ARCHITECTURES={args.arch}", "-DGGML_CUDA=ON", "-DGGML_CUDA_NCCL=OFF",
            "-DGGML_NATIVE=OFF", "-DLLAMA_BUILD_TESTS=OFF", "-DLLAMA_BUILD_EXAMPLES=OFF",
            "-DLLAMA_BUILD_APP=OFF", "-DLLAMA_BUILD_UI=OFF", "-DLLAMA_USE_PREBUILT_UI=OFF",
            "-DLLAMA_OPENSSL=OFF",
            "-DLLAMA_BUILD_NUMBER=12911", "-DLLAMA_BUILD_COMMIT=30b900181",
            "-DCMAKE_BUILD_RPATH_USE_ORIGIN=ON",
        ], check=True)
        subprocess.run(["cmake", "--build", build, "--target", "llama-server",
                        "--parallel", str(args.jobs)], check=True)
        # Test after moving the files. A stale build-directory RPATH would
        # otherwise only fail once the temporary source tree had been removed.
        output = work / "server"
        (build / "bin").rename(output)
        shutil.copyfile(HERE / "LICENSE", output / "LICENSE")
        subprocess.run([output / "llama-server", "--version"], check=True)
        install = Path(tempfile.mkdtemp(prefix=RELEASE + "-", dir=root))
        output.rename(install / "bin")
    print(f"Set QUICKFILES_CUDA_SERVER to {install / 'bin' / 'llama-server'}")


if __name__ == "__main__":
    main()
