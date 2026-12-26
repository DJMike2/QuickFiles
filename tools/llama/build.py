"""Build a native QuickFiles inference server alongside Setup AI's installation."""
import argparse
import hashlib
import os
from pathlib import Path
import platform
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
        # The upstream tarball uses LF, even in a Windows checkout with autocrlf.
        subprocess.run(["git", "-c", "core.autocrlf=false", "apply", "-"], cwd=source,
                       input=patch.read_bytes().replace(b"\r\n", b"\n"), check=True)
    for directory, names in SOURCES.items():
        for name in names:
            shutil.copyfile(HERE / name, source / directory / name)
    return source


def default_backend():
    if sys.platform == "darwin":
        return "metal" if platform.machine() == "arm64" else "cpu"
    return "cuda"


def configure(backend, arch):
    # Static llama/ggml libraries keep private sampling symbols in the same
    # executable. The Windows CUDA runtime and cuBLAS still ship as DLLs.
    options = [
        "-DCMAKE_BUILD_TYPE=Release", "-DBUILD_SHARED_LIBS=OFF", "-DGGML_NATIVE=OFF",
        "-DLLAMA_BUILD_TESTS=OFF", "-DLLAMA_BUILD_EXAMPLES=OFF", "-DLLAMA_BUILD_APP=OFF",
        "-DLLAMA_BUILD_UI=OFF", "-DLLAMA_USE_PREBUILT_UI=OFF", "-DLLAMA_OPENSSL=OFF",
        "-DLLAMA_BUILD_NUMBER=12911", "-DLLAMA_BUILD_COMMIT=30b900181",
        f"-DGGML_CUDA={'ON' if backend == 'cuda' else 'OFF'}",
        f"-DGGML_METAL={'ON' if backend == 'metal' else 'OFF'}",
    ]
    if backend == "cuda":
        options += [f"-DCMAKE_CUDA_ARCHITECTURES={arch}", "-DGGML_CUDA_NCCL=OFF"]
    if backend == "metal":
        options.append("-DGGML_METAL_EMBED_LIBRARY=ON")
    return options


def windows_cuda_runtime(build, output):
    # Use the toolkit CMake selected, even if a different nvcc is on PATH.
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    key = "CUDAToolkit_BIN_DIR:PATH="
    directory = next((Path(line[len(key):]) for line in cache.splitlines() if line.startswith(key)), None)
    if directory is None:
        raise RuntimeError("CMake did not record a CUDA toolkit directory")
    for name in ("cudart", "cublas", "cublasLt"):
        matches = list(directory.glob(f"{name}64_*.dll"))
        if len(matches) != 1:
            raise RuntimeError(f"Expected one {name} runtime DLL in {directory}")
        shutil.copy2(matches[0], output / matches[0].name)


def build_server(source, work, backend, arch, jobs):
    build = work / "build"
    subprocess.run(["cmake", "-S", source, "-B", build, *configure(backend, arch)], check=True)
    subprocess.run(["cmake", "--build", build, "--config", "Release", "--target", "llama-server",
                    "--parallel", str(jobs)], check=True)
    name = "llama-server.exe" if sys.platform == "win32" else "llama-server"
    # Visual Studio and Xcode add a configuration subdirectory.
    binary = build / "bin" / name
    if not binary.is_file():
        binary = binary.parent / "Release" / name
    output = work / "server"
    output.mkdir()
    shutil.copy2(binary, output / name)
    if sys.platform == "win32" and backend == "cuda":
        windows_cuda_runtime(build, output)
    shutil.copyfile(HERE / "LICENSE", output / "LICENSE")
    (output / "quickfiles-backend.txt").write_text(backend + "\n", encoding="ascii")
    subprocess.run([output / name, "--version"], cwd=output, check=True, timeout=60)
    return output


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--backend", choices=("cpu", "cuda", "metal"), default=default_backend())
    parser.add_argument("--archive", type=Path, help="Use an existing llama.cpp b12911 source archive")
    parser.add_argument("--arch", default="native", help="CMake CUDA architecture, e.g. 86 or 89")
    parser.add_argument("--jobs", type=int, default=2, help="Parallel compiler jobs")
    args = parser.parse_args()
    if sys.platform not in {"linux", "win32", "darwin"} or sys.version_info < (3, 12):
        parser.error("Use Windows, Linux or macOS with Python 3.12 or newer")
    if args.backend == "metal" and sys.platform != "darwin":
        parser.error("Metal requires macOS")
    if args.backend == "cuda" and sys.platform == "darwin":
        parser.error("Use Metal or CPU on macOS")
    for command in ("git", "cmake"):
        if not shutil.which(command):
            parser.error(f"Install {command} and add it to PATH")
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
        output = build_server(source, work, args.backend, args.arch, args.jobs)
        install = Path(tempfile.mkdtemp(prefix=f"{RELEASE}-{args.backend}-", dir=root))
        output.rename(install / "bin")
    binary = install / "bin" / ("llama-server.exe" if os.name == "nt" else "llama-server")
    print(f"Set QUICKFILES_LLAMA_SERVER to {binary}")


if __name__ == "__main__":
    main()
