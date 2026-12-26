"""Offline tests for the optional llama.cpp builder."""
import sys
import tempfile
import unittest
from pathlib import Path
from unittest.mock import patch

from tools.llama import build


class BuildTests(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory())) / "build with spaces"
        self.root.mkdir()

    def test_default_backends(self):
        for system, arch, backend in (("linux", "x86_64", "cuda"), ("win32", "AMD64", "cuda"),
                                      ("darwin", "arm64", "metal"), ("darwin", "x86_64", "cpu")):
            with self.subTest(system=system, arch=arch), patch.object(sys, "platform", system), \
                    patch.object(build.platform, "machine", return_value=arch):
                self.assertEqual(build.default_backend(), backend)

    def test_backend_build_flags(self):
        for backend in ("cpu", "metal", "cuda"):
            options = build.configure(backend, "89")
            self.assertEqual("-DGGML_CUDA=ON" in options, backend == "cuda")
            self.assertEqual("-DGGML_METAL=ON" in options, backend == "metal")
            self.assertEqual("-DGGML_METAL_EMBED_LIBRARY=ON" in options, backend == "metal")
            self.assertEqual("-DCMAKE_CUDA_ARCHITECTURES=89" in options, backend == "cuda")
            self.assertIn("-DBUILD_SHARED_LIBS=OFF", options)

    def test_invalid_archive_is_rejected_before_extraction(self):
        archive = self.root / "source.tar.gz"
        archive.write_bytes(b"invalid")
        with self.assertRaisesRegex(ValueError, "source archive"):
            build.prepare(archive, self.root)
        self.assertEqual(list(self.root.iterdir()), [archive])

    def test_windows_runtime_uses_configured_toolkit(self):
        toolkit = self.root / "NVIDIA CUDA" / "bin"
        toolkit.mkdir(parents=True)
        output = self.root / "server"
        output.mkdir()
        (self.root / "CMakeCache.txt").write_text(f"CUDAToolkit_BIN_DIR:PATH={toolkit}\n", encoding="utf-8")
        required = {"cudart64_12.dll", "cublas64_12.dll", "cublasLt64_12.dll"}
        for name in required | {"nvcc.exe", "unrelated.dll"}:
            (toolkit / name).write_bytes(b"example")
        build.windows_cuda_runtime(self.root, output)
        self.assertEqual({file.name for file in output.iterdir()}, required)
        (toolkit / "cublas64_12.dll").unlink()
        with self.assertRaisesRegex(RuntimeError, "cublas"):
            build.windows_cuda_runtime(self.root, output)


if __name__ == "__main__":
    unittest.main()
