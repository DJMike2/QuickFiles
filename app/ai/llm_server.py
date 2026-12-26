"""Own one llama-server subprocess with startup fallback to the installed engines."""
from __future__ import annotations

import atexit
import base64
from contextlib import contextmanager
import json
import logging
import os
import socket
import subprocess
import sys
import tempfile
import threading
import time
import urllib.error
import urllib.request

log = logging.getLogger(__name__)
REQUEST_TIMEOUT = 600


def engine_environment(binary):
    environment = os.environ.copy()
    environment["PATH"] = str(binary.parent) + os.pathsep + environment.get("PATH", "")
    if sys.platform == "darwin":
        environment["DYLD_LIBRARY_PATH"] = str(binary.parent)
    if sys.platform == "linux":
        paths = [str(binary.parent), environment.get("LD_LIBRARY_PATH", "")]
        environment["LD_LIBRARY_PATH"] = os.pathsep.join(path for path in paths if path)
    return environment


class LLMServerError(RuntimeError):
    pass


class ContextTooLargeError(LLMServerError):
    pass


class IncompleteResponseError(LLMServerError):
    """The model exhausted its output budget; its partial response is unusable."""


class LLMServer:
    def __init__(self, binary_manager, model_path, settings, *, embedding=False, mmproj=None, local_server=None):
        self.binary_manager = binary_manager
        self.model_path = model_path
        self.settings = settings
        self.embedding = embedding
        self.mmproj = mmproj
        self.local_server = None if embedding else local_server
        self._process = None
        self._output = None
        self._interrupted = threading.Event()
        self._context_condition = threading.Condition()
        self._context_in_use = 0
        self.port = 0
        self.backend = "cpu"
        self.binary = None

    @property
    def is_running(self):
        process = self._process
        return process is not None and process.poll() is None

    def start(self, status_cb=None, cancelled=None):
        if self.is_running:
            return
        status_cb = status_cb or (lambda message: None)
        caller_cancelled = cancelled or (lambda: False)
        cancelled = lambda: self._interrupted.is_set() or caller_cancelled()
        manager = self.binary_manager
        if not manager.is_available or not self.model_path.is_file():
            raise LLMServerError("AI engine or model is missing")
        errors = []
        for binary, layers, backend in self._attempts():
            if cancelled():
                raise InterruptedError("Model loading stopped")
            try:
                started = time.monotonic()
                log.info("Starting AI engine: backend=%s model=%s context_tokens=%s requested_gpu_layers=%s",
                         backend, self.model_path.name, self.settings["context_tokens"], layers)
                # Choose a free local port without terminating unrelated processes.
                with socket.socket() as sock:
                    sock.bind(("127.0.0.1", 0))
                    self.port = sock.getsockname()[1]
                self._output = tempfile.TemporaryFile()
                command = self._command(binary, layers)
                if binary == self.local_server:
                    log.info("Using local %s build for file drafts", backend.upper())
                    if backend == "cuda":
                        command += ["--spec-draft-n-max", "8"]
                self._process = subprocess.Popen(
                    command,
                    stdout=self._output, stderr=subprocess.STDOUT, cwd=binary.parent, env=engine_environment(binary),
                    creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0,
                )
                atexit.register(self.stop)
                deadline = time.monotonic() + 180
                while time.monotonic() < deadline:
                    if cancelled():
                        raise InterruptedError("Model loading stopped")
                    if not self.is_running:
                        self._output.seek(0)
                        detail = self._output.read(4096).decode(errors="replace")
                        raise LLMServerError(f"Engine exited during startup: {detail}")
                    try:
                        with urllib.request.urlopen(f"http://127.0.0.1:{self.port}/health", timeout=1) as response:
                            if response.status == 200:
                                if cancelled():
                                    raise InterruptedError("Model loading stopped")
                                self.binary = binary
                                self.backend = backend
                                log.info("AI engine ready: backend=%s model=%s startup_seconds=%.3f",
                                         backend, self.model_path.name, time.monotonic() - started)
                                return
                    except InterruptedError:
                        raise
                    except (OSError, urllib.error.URLError):
                        pass
                    status_cb("Starting local AI…")
                    self._interrupted.wait(0.3)
                raise LLMServerError("Model loading timed out")
            except InterruptedError:
                self.stop()
                raise
            except (OSError, LLMServerError) as exc:
                if cancelled():
                    self.stop()
                    raise InterruptedError("Model loading stopped") from exc
                errors.append(str(exc))
                log.warning('AI engine startup failed (%s): %s', backend, exc, exc_info=True)
                self.stop()
                status_cb("Starting local AI…")
        raise LLMServerError("; ".join(errors))

    def _attempts(self):
        manager = self.binary_manager
        layers = self.settings["n_gpu_layers"]
        if self.local_server:
            backend = manager.hardware.backend
            if backend == "cpu":
                yield self.local_server, 0, "cpu"
            elif layers and backend in {"cuda", "metal"}:
                yield self.local_server, layers, backend
        gpu = manager.gpu_binary_path
        if layers and gpu:
            yield gpu, layers, manager.hardware.backend
        # Metal uses the same installed executable for both attempts.
        yield manager.cpu_binary_path, 0, "cpu"

    def _command(self, binary, layers):
        command = [str(binary), "--model", str(self.model_path), "--host", "127.0.0.1",
                   "--port", str(self.port), "--ctx-size", str(self.settings["context_tokens"]),
                   "--n-gpu-layers", str(layers), "--threads", str(self.settings["threads"])]
        if self.embedding:
            command += ["--embedding", "--pooling", self.settings["pooling"], "--parallel", "1",
                        "--batch-size", "2048", "--ubatch-size", "2048"]
        if self.mmproj:
            # Keep the live KV pool shared. These independent requests don't need
            # per-slot snapshots of the model and draft state.
            command += ["--mmproj", str(self.mmproj), "--parallel", str(self.settings["parallel"]),
                        "--kv-unified", "--kv-unified-per-slot", str(self.settings["context_tokens"]),
                        "--image-max-tokens", str(self.settings["image_max_tokens"]),
                        "--ctx-checkpoints", "0", "--cache-ram", "0", "--no-cache-idle-slots"]
        if not self.embedding and self.settings.get("speculative"):
            # The model's own multi-token-prediction layers draft tokens that are then verified.
            command += ["--spec-type", self.settings["speculative"]]
        return command

    def chat(self, system, user, max_tokens, temperature, *, schema=None, grammar=None, images=(),
             allow_truncated=False, check_context=False):
        """images are JPEG bytes for a server started with an mmproj; allow_truncated returns a
        length-limited answer instead of rejecting it (useful for short descriptions)."""
        if self._interrupted.is_set():
            raise InterruptedError("AI request stopped")
        if not self.is_running:
            raise LLMServerError("The local AI engine is not running")
        content = user
        if images:
            content = [{"type": "text", "text": user}] + [
                {"type": "image_url", "image_url": {"url": "data:image/jpeg;base64," + base64.b64encode(image).decode()}}
                for image in images]
        payload = {
            "model": "local", "messages": [
                {"role": "system", "content": system}, {"role": "user", "content": content},
            ],
            "max_tokens": max_tokens, "temperature": temperature, "stream": False,
            "top_p": self.settings["top_p"], "top_k": self.settings["top_k"],
            "min_p": self.settings["min_p"], "seed": self.settings["seed"],
            "cache_prompt": True, "chat_template_kwargs": {"enable_thinking": False},
        }
        if schema is not None:
            payload["json_schema"] = schema
        if grammar is not None:
            payload["grammar"] = grammar
        try:
            reserved = 0
            # Shared requests need exact counts; a byte bound keeps short single-slot calls cheap.
            if check_context:
                budget = self.settings['context_tokens'] - max_tokens - 32
                if budget <= 0:
                    raise ContextTooLargeError('Request exceeds the local model context budget')
                shared = self.settings.get('parallel', 1) > 1
                if shared or len((system + user).encode('utf-8')) + 256 > budget:
                    count = self._request('chat/completions/input_tokens', payload)['input_tokens']
                    if type(count) is not int or count < 0:
                        raise ValueError('Invalid input token count')
                    if self._interrupted.is_set():
                        raise InterruptedError('AI request stopped')
                    if count > budget:
                        raise ContextTooLargeError('Request exceeds the local model context budget')
                    if shared:
                        reserved = count + max_tokens + 32
            with self._reserve_context(reserved):
                choice = self._request("chat/completions", payload)["choices"][0]
            if choice.get("finish_reason") == "length" and allow_truncated and choice["message"].get("content"):
                return choice["message"]["content"]
            if choice.get("finish_reason") == "length":
                raise IncompleteResponseError("The model did not finish its response. No partial plan will be used.")
            if choice.get("finish_reason") != "stop":
                raise LLMServerError("The model did not finish its response. No partial plan will be used.")
            if choice["message"].get("reasoning_content"):
                raise LLMServerError("The model returned thinking output despite thinking being disabled")
            content = choice["message"]["content"]
            if not isinstance(content, str) or not content.strip():
                raise LLMServerError("The model returned an empty response")
            return content
        except (ValueError, KeyError, IndexError, TypeError) as exc:
            raise LLMServerError(f"Invalid local AI response: {exc}") from exc

    @contextmanager
    def _reserve_context(self, tokens):
        if not tokens:
            yield
            return
        # Concurrent requests share one KV pool, including their output allowance.
        with self._context_condition:
            while (not self._interrupted.is_set()
                   and self._context_in_use + tokens > self.settings['context_tokens']):
                self._context_condition.wait(0.1)
            if self._interrupted.is_set():
                raise InterruptedError('AI request stopped')
            self._context_in_use += tokens
        try:
            yield
        finally:
            with self._context_condition:
                self._context_in_use -= tokens
                self._context_condition.notify_all()

    def embed(self, texts):
        if self._interrupted.is_set():
            raise InterruptedError("AI request stopped")
        if not self.is_running:
            raise LLMServerError("The local embedding engine is not running")
        try:
            rows = self._request("embeddings", {"input": texts, "model": "local"})["data"]
            rows = sorted(rows, key=lambda row: row["index"])
            if [row["index"] for row in rows] != list(range(len(texts))):
                raise ValueError("Missing embedding vectors")
            return [row["embedding"] for row in rows]
        except (ValueError, KeyError, TypeError) as exc:
            raise LLMServerError(f"Invalid embedding response: {exc}") from exc

    def _request(self, endpoint, payload):
        request = urllib.request.Request(
            f"http://127.0.0.1:{self.port}/v1/{endpoint}", data=json.dumps(payload).encode(),
            headers={"Content-Type": "application/json"},
        )
        try:
            with urllib.request.urlopen(request, timeout=REQUEST_TIMEOUT) as response:
                return json.load(response)
        except urllib.error.HTTPError as exc:
            if self._interrupted.is_set():
                raise InterruptedError("AI request stopped") from exc
            detail = exc.read(4096).decode(errors="replace")
            message = detail.lower()
            if (exc.code == 400 and any(word in message for word in ("context", "exceed", "too large"))
                or exc.code == 500 and "context" in message
                and any(word in message for word in ("exceed", "too large", "too long"))):
                raise ContextTooLargeError(detail) from exc
            raise LLMServerError(f"Engine HTTP {exc.code}: {detail}") from exc
        except (OSError, ValueError, KeyError, IndexError, TypeError) as exc:
            if self._interrupted.is_set():
                raise InterruptedError("AI request stopped") from exc
            raise LLMServerError(f"Local AI request failed: {exc}") from exc

    def interrupt(self):
        """Unblock an in-flight AI request without waiting in the GUI thread."""
        self._interrupted.set()
        process = self._process
        if process is not None and process.poll() is None:
            try:
                process.kill()
            except ProcessLookupError:
                pass
        # The owning worker calls stop() to reap the process and close its log.

    def stop(self):
        atexit.unregister(self.stop)
        self.binary = None
        if self._process is not None:
            if self._process.poll() is None:
                self._process.terminate()
                try:
                    self._process.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    self._process.kill()
                    self._process.wait()
            self._process = None
        if self._output is not None:
            self._output.close()
            self._output = None
