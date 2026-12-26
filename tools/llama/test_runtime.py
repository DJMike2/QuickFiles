"""Run with python -m unittest tools.llama.test_runtime. No server, models or GPU needed."""
from contextlib import contextmanager
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
from types import SimpleNamespace
import unittest
from unittest.mock import Mock, patch

if __name__ == "__main__" and not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from app.ai.binary_manager import BinaryManager
from app.ai.embeddings import EmbeddingRuntime
from app.ai.hardware_probe import HardwareProfile, probe
from app.ai.llm_server import LLMServer, LLMServerError
from app.ai.model_manager import ModelManager
from app.ai.runtime import AIRuntime
from tools.llama import check


class RuntimeTests(unittest.TestCase):
    def setUp(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        self.root = Path(directory) / "engine with spaces"
        self.local = self.executable("custom/llama-server.exe")
        self.legacy = self.executable("legacy/llama-server.exe")
        self.models = ModelManager(self.root)
        for path, info in [(self.models.model_path, self.models.model_info),
                           (self.models.mmproj_path, self.models.model_info["mmproj"]),
                           (self.models.embedding_model_path, self.models.embedding_model_info)]:
            path.write_bytes(b"GGUFtest")
            info["size_bytes"] = 8
        self.enterContext(patch.dict(os.environ, QUICKFILES_LLAMA_SERVER=str(self.local),
                                     QUICKFILES_CUDA_SERVER=""))
        self.enterContext(patch.object(subprocess, "CREATE_NO_WINDOW", 0x08000000, create=True))
        self.start = self.enterContext(patch("app.ai.llm_server.subprocess.Popen"))
        self.start.return_value.poll.return_value = None
        self.health = self.enterContext(patch("app.ai.llm_server.urllib.request.urlopen"))
        self.health.return_value.__enter__.return_value.status = 200
        sock = self.enterContext(patch("app.ai.llm_server.socket.socket"))
        sock.return_value.__enter__.return_value.getsockname.return_value = ("127.0.0.1", 12345)

    def executable(self, name):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(b"test")
        path.chmod(0o755)
        return path

    @contextmanager
    def runtime(self, system, backend, vram=0):
        with patch.object(sys, "platform", system):
            hardware = HardwareProfile("test", 4, 16, backend=backend, vram_gb=vram)
            binaries = BinaryManager(self.root, hardware)
            self.cpu = self.executable("bin/cpu/" + binaries.server_name)
            self.gpu = self.executable("bin/gpu/" + binaries.server_name)
            runtime = AIRuntime(binaries, self.models)
            try:
                yield runtime
            finally:
                runtime.shutdown()
                self.start.reset_mock(side_effect=True)

    def assert_launches(self, *attempts):
        self.assertEqual(len(self.start.call_args_list), len(attempts))
        for call, (binary, layers, extended) in zip(self.start.call_args_list, attempts):
            command = call.args[0]
            self.assertEqual(command[0], str(binary))
            self.assertEqual(command[command.index("--n-gpu-layers") + 1], str(layers))
            self.assertEqual(call.kwargs["cwd"], binary.parent)
            self.assertEqual(call.kwargs["env"]["PATH"].split(os.pathsep)[0], str(binary.parent))
            self.assertEqual(command.count("--spec-draft-n-max"), int(extended))
            if extended:
                self.assertEqual(command[command.index("--spec-draft-n-max") + 1], "8")
            if "--embedding" not in command:
                self.assertEqual(command[command.index("--spec-type") + 1], "draft-mtp")
                self.assertEqual(command[command.index("--mmproj") + 1], str(self.models.mmproj_path))

    def test_shared_override_uses_probed_backend_without_changing_settings(self):
        original = self.models.runtime_settings.copy()
        for system, backend in [("linux", "cuda"), ("win32", "cuda"), ("darwin", "metal"),
                                ("darwin", "cpu"), ("win32", "cpu"), ("linux", "cpu")]:
            with self.subTest(system=system, backend=backend), self.runtime(system, backend) as runtime:
                self.start.assert_not_called()
                self.assertEqual(runtime.local_server, self.local)
                server = runtime.prestart().result(timeout=3)
                self.assertEqual((server.binary, server.backend), (self.local, backend))
                self.assert_launches((self.local, 0 if backend == "cpu" else 99, backend == "cuda"))
                self.assertEqual(self.models.runtime_settings, original)
                self.assertEqual(runtime.slots, 1)
                kwargs = self.start.call_args.kwargs
                if system == "win32":
                    self.assertEqual(kwargs["creationflags"], subprocess.CREATE_NO_WINDOW)
                if system == "darwin":
                    self.assertEqual(kwargs["env"]["DYLD_LIBRARY_PATH"], str(self.local.parent))

    def test_legacy_variable_is_cuda_only_and_shared_path_takes_precedence(self):
        os.environ["QUICKFILES_CUDA_SERVER"] = str(self.legacy)
        for system in ("linux", "win32"):
            with self.runtime(system, "cuda") as runtime:
                self.assertEqual(runtime.local_server, self.local)
            with patch.dict(os.environ, QUICKFILES_LLAMA_SERVER="relative"), self.runtime(system, "cuda") as runtime:
                self.assertIsNone(runtime.local_server)
            with patch.dict(os.environ, QUICKFILES_LLAMA_SERVER=""), self.runtime(system, "cuda") as runtime:
                runtime.prestart().result(timeout=3)
                self.assert_launches((self.legacy, 99, True))
        del os.environ["QUICKFILES_LLAMA_SERVER"]
        for system, backend in [("linux", "cpu"), ("win32", "vulkan"), ("darwin", "metal"),
                                ("darwin", "cpu"), ("darwin", "cuda")]:
            with self.subTest(system=system, backend=backend), self.runtime(system, backend) as runtime:
                self.assertIsNone(runtime.local_server)

    def test_tag_must_match_the_probed_backend(self):
        tag = self.local.with_name("quickfiles-backend.txt")
        for system, backend in [("win32", "cuda"), ("linux", "cuda"), ("darwin", "metal"), ("darwin", "cpu")]:
            for build in ("cuda", "metal", "cpu"):
                tag.write_bytes((build + "\r\n").encode("ascii"))
                with self.subTest(system=system, backend=backend, build=build), self.runtime(system, backend) as runtime:
                    server = runtime.prestart().result(timeout=3)
                    stock = self.gpu if backend == "cuda" else self.cpu
                    expected = self.local if build == backend else stock
                    self.assertEqual((server.binary, server.backend), (expected, backend))
                    self.assert_launches((expected, 0 if backend == "cpu" else 99, build == backend == "cuda"))
                    self.assertEqual(runtime.local_server_identity is not None, build == backend)

    def test_bad_or_inaccessible_tags_and_legacy_mismatch_use_stock(self):
        tag = self.local.with_name("quickfiles-backend.txt")
        for data in (b"", b"unknown", b"cuda\ncpu", b"\xff"):
            tag.write_bytes(data)
            with self.subTest(data=data), self.runtime("win32", "cuda") as runtime:
                self.assertIsNone(runtime.local_server)
        with patch.object(Path, "read_text", side_effect=PermissionError), self.runtime("linux", "cuda") as runtime:
            self.assertIsNone(runtime.local_server)
        tag.write_bytes(b"cpu")
        os.environ["QUICKFILES_CUDA_SERVER"] = os.environ.pop("QUICKFILES_LLAMA_SERVER")
        with self.runtime("linux", "cuda") as runtime:
            self.assertIsNone(runtime.local_server)

    def test_symlink_cannot_hide_the_build_tag(self):
        link = self.root / "link.exe"
        try:
            link.symlink_to(self.local)
        except OSError as error:
            if not isinstance(error, PermissionError) and getattr(error, "winerror", None) != 1314:
                raise
            # Windows CI may lack symlink privileges. Simulate only link resolution.
            self.executable("link.exe")
            self.enterContext(patch.object(Path, "resolve", return_value=self.local))
        os.environ["QUICKFILES_LLAMA_SERVER"] = str(link)
        self.local.with_name("quickfiles-backend.txt").write_bytes(b"cpu")
        with self.runtime("linux", "cuda") as runtime:
            self.assertIsNone(runtime.local_server)

    def test_tag_is_rechecked_on_restart_and_does_not_relabel_a_live_server(self):
        with self.runtime("win32", "cuda") as runtime:
            tag = self.local.with_name("quickfiles-backend.txt")
            tag.write_bytes(b"cuda")
            runtime.prestart().result(timeout=3)
            key = runtime.model_cache_key
            tag.write_bytes(b"cpu")
            self.assertEqual(runtime.model_cache_key, key)
            runtime.shutdown()
            runtime.prestart().result(timeout=3)
            self.assert_launches((self.local, 99, True), (self.gpu, 99, False))
            self.assertIsNone(runtime.local_server_identity)

    def test_mac_profile_controls_selection_and_retains_conservative_budgets(self):
        for machine, backend in (("arm64", "metal"), ("x86_64", "cpu")):
            with self.subTest(machine=machine), patch.object(sys, "platform", "darwin"), \
                 patch("platform.machine", return_value=machine), patch("platform.processor", return_value="Mac"), \
                 patch("app.ai.hardware_probe._run", return_value="Apple GPU"):
                hardware = probe()
                self.assertEqual(hardware.backend, backend)
                self.assertEqual(hardware.vram_gb, 0)
                self.local.with_name("quickfiles-backend.txt").write_text(backend, encoding="ascii")
                runtime = AIRuntime(BinaryManager(self.root, hardware), self.models)
                self.assertEqual(runtime.local_server, self.local)
                self.assertEqual(runtime.slots, 1)

    def test_stock_vulkan_and_no_opt_in_keep_the_installed_gpu(self):
        with self.runtime("win32", "vulkan") as runtime:
            runtime.prestart().result(timeout=3)
            self.assert_launches((self.gpu, 99, False))
        del os.environ["QUICKFILES_LLAMA_SERVER"]
        with self.runtime("linux", "cuda") as runtime:
            runtime.prestart().result(timeout=3)
            self.assert_launches((self.gpu, 99, False))

    def test_path_must_be_executable_absolute_and_distinct_from_installed_servers(self):
        with self.runtime("win32", "cuda") as runtime:
            alias = self.root / "alias.exe"
            alias.hardlink_to(self.gpu)
            for path in ["relative.exe", self.root / "absent.exe", self.root, self.executable("test.cmd"),
                         self.cpu, self.gpu, alias]:
                with self.subTest(path=path), patch.dict(os.environ, QUICKFILES_LLAMA_SERVER=str(path)):
                    self.assertIsNone(AIRuntime(runtime.binary_manager, self.models).local_server)
            with patch.object(Path, "samefile", side_effect=OSError):
                self.assertIsNone(AIRuntime(runtime.binary_manager, self.models).local_server)
            with patch("app.ai.runtime.os.access", return_value=False):
                self.assertIsNone(AIRuntime(runtime.binary_manager, self.models).local_server)

    def test_release_model_mtp_and_offload_guards(self):
        with self.runtime("linux", "cuda") as runtime:
            for guard in [patch("app.ai.runtime.ENGINE_RELEASE", "other"),
                          patch.dict(self.models.model_info, label="other"),
                          patch.dict(self.models.runtime_settings, speculative="none"),
                          patch.dict(self.models.runtime_settings, n_gpu_layers=0)]:
                with guard:
                    self.assertIsNone(AIRuntime(runtime.binary_manager, self.models).local_server)
        with patch.dict(self.models.runtime_settings, n_gpu_layers=0), self.runtime("darwin", "cpu") as runtime:
            runtime.prestart().result(timeout=3)
            self.assert_launches((self.local, 0, False))

    def test_startup_failures_retry_stock_gpu_then_cpu_including_shared_mac_binary(self):
        for system, backend in [("linux", "cuda"), ("win32", "cuda"), ("darwin", "metal")]:
            with self.subTest(system=system), self.runtime(system, backend) as runtime:
                exited = Mock()
                exited.poll.return_value = 1
                self.start.side_effect = [OSError("missing library"), exited, self.start.return_value]
                with self.assertLogs("app.ai.llm_server", level="WARNING"):
                    server = runtime.prestart().result(timeout=3)
                stock_gpu = self.cpu if backend == "metal" else self.gpu
                self.assert_launches((self.local, 99, backend == "cuda"), (stock_gpu, 99, False),
                                     (self.cpu, 0, False))
                self.assertEqual((server.binary, server.backend), (self.cpu, "cpu"))
                for call in self.start.call_args_list[:2]:
                    self.assertTrue(call.kwargs["stdout"].closed)

    def test_embeddings_only_use_installed_engines(self):
        for vram in (0, 8):
            with self.subTest(vram=vram), self.runtime("win32", "cuda", vram) as runtime:
                embeddings = EmbeddingRuntime(runtime.binary_manager, self.models)
                try:
                    embeddings.prestart().result(timeout=3)
                    self.assert_launches((self.gpu, 99, False) if vram else (self.cpu, 0, False))
                    command = self.start.call_args.args[0]
                    self.assertIn("--embedding", command)
                    self.assertNotIn("--spec-type", command)
                    self.assertNotIn("--mmproj", command)
                finally:
                    embeddings.shutdown()

    def test_explicit_override_is_ignored_for_embedding_servers(self):
        with self.runtime("linux", "cuda", 8) as runtime:
            server = LLMServer(runtime.binary_manager, self.models.embedding_model_path,
                               {**self.models.runtime_settings, "pooling": "mean"},
                               embedding=True, local_server=self.local)
            try:
                server.start()
                self.assert_launches((self.gpu, 99, False))
            finally:
                server.stop()

    def test_cancellation_during_health_check_stops_without_retry(self):
        with self.runtime("win32", "cuda") as runtime:
            def interrupt(*args, **kwargs):
                runtime.interrupt()
                return self.health.return_value

            self.health.side_effect = interrupt
            with self.assertRaises(InterruptedError):
                runtime.prestart().result(timeout=3)
            self.start.assert_called_once()
            self.start.return_value.kill.assert_called_once()
            self.assertTrue(self.start.call_args.kwargs["stdout"].closed)
            self.assertIsNone(runtime._server.binary)

    def test_cancelling_a_failed_launch_does_not_start_a_fallback(self):
        with self.runtime("darwin", "metal") as runtime:
            cancelled = threading.Event()

            def fail(*args, **kwargs):
                cancelled.set()
                raise OSError("cancelled during launch")

            self.start.side_effect = fail
            with self.assertRaises(InterruptedError):
                runtime.prestart(cancelled.is_set).result(timeout=3)
            self.start.assert_called_once()
            self.assertTrue(self.start.call_args.kwargs["stdout"].closed)

    def test_request_errors_do_not_replay_on_the_installed_engine(self):
        with self.runtime("darwin", "metal") as runtime:
            server = runtime.prestart().result(timeout=3)
            with patch.object(server, "_request", side_effect=LLMServerError("failed")), self.assertRaises(LLMServerError):
                runtime.describe_file("sample")
            self.start.assert_called_once()

    def test_organizer_and_vision_cache_separate_backends_and_paths(self):
        # The fingerprint uses constants only. Do not load native PDF readers.
        with patch.dict(sys.modules, {"app.core.api": SimpleNamespace(pdf_layout=None, pdf_page_picture=None)}):
            from app.ai.vision import VisionDescriptions

        keys, fingerprints = set(), set()
        for system, backend, path in [("linux", "cuda", self.local), ("darwin", "metal", self.local),
                                      ("darwin", "cpu", self.local), ("darwin", "cpu", self.legacy),
                                      ("darwin", "cpu", "")]:
            with patch.dict(os.environ, QUICKFILES_LLAMA_SERVER=str(path)), self.runtime(system, backend) as runtime:
                keys.add(runtime.model_cache_key)
                fingerprints.add(VisionDescriptions(runtime).fingerprint)
                if not path:
                    self.assertEqual(json.loads(runtime.model_cache_key),
                                     {"model": self.models.model_info, "settings": self.models.runtime_settings})
                self.start.assert_not_called()
        self.assertEqual(len(keys), 5)
        self.assertEqual(len(fingerprints), 5)

    def test_cpu_fallback_has_stock_identity_and_check_rejects_it_before_inference(self):
        with self.runtime("darwin", "cpu") as runtime:
            self.start.side_effect = [OSError("incompatible build"), self.start.return_value]
            with self.assertLogs("app.ai.llm_server", level="WARNING"):
                runtime.prestart().result(timeout=3)
            self.assert_launches((self.local, 0, False), (self.cpu, 0, False))
            self.assertIsNone(runtime.local_server_identity)
            with patch.object(runtime, "describe_file") as describe, \
                 self.assertRaisesRegex(SystemExit, "fell back"):
                check.check_runtime(runtime)
            describe.assert_not_called()
            self.assertIsNone(runtime._server)

    def test_cache_lookup_during_preload_uses_the_healthy_engine(self):
        with self.runtime("linux", "cuda") as runtime:
            entered, release = threading.Event(), threading.Event()

            def launch(command, **kwargs):
                if command[0] == str(self.local):
                    entered.set()
                    release.wait(3)
                    raise OSError("incompatible build")
                return self.start.return_value

            self.start.side_effect = launch
            with self.assertLogs("app.ai.llm_server", level="WARNING"):
                future = runtime.prestart()
                try:
                    self.assertTrue(entered.wait(3))
                    result = future.result

                    def finish_launch():
                        release.set()
                        return result(timeout=3)

                    with patch.object(future, "result", side_effect=finish_launch):
                        self.assertIsNone(runtime.local_server_identity)
                finally:
                    release.set()
            self.assert_launches((self.local, 99, True), (self.gpu, 99, False))


if __name__ == "__main__":
    unittest.main()
