"""Best-effort hardware information; acceleration remains optional."""
from __future__ import annotations

import json
import logging
import os
import platform
import re
import subprocess
import sys
import time
from contextlib import contextmanager
from dataclasses import dataclass

from app.platforms import MIN_CUDA_GLIBC, glibc_version

log = logging.getLogger(__name__)
_NVIDIA_QUERY = ["nvidia-smi", "--query-gpu=name,memory.total", "--format=csv,noheader,nounits"]
_PROBE_TIMEOUT = 8


@dataclass
class HardwareProfile:
    cpu_name: str
    cpu_cores: int
    ram_gb: float
    gpu_name: str = ""
    backend: str = "cpu"
    vram_gb: float = 0


def _run(arguments):
    try:
        return subprocess.run(
            arguments, capture_output=True, text=True, timeout=_PROBE_TIMEOUT,
            creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0,
        ).stdout.strip()
    except (OSError, subprocess.SubprocessError, UnicodeError):
        return ""


def _ram_gb():
    if sys.platform == "win32":
        import ctypes

        class MemoryStatus(ctypes.Structure):
            _fields_ = [("length", ctypes.c_ulong), ("load", ctypes.c_ulong)] + [
                (name, ctypes.c_ulonglong) for name in (
                    "total_phys", "avail_phys", "total_page", "avail_page",
                    "total_virtual", "avail_virtual", "avail_extended",
                )
            ]
        status = MemoryStatus()
        status.length = ctypes.sizeof(status)
        if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(status)):
            return status.total_phys / 1073741824
    elif sys.platform == "darwin":
        size = _run(["/usr/sbin/sysctl", "-n", "hw.memsize"])
        if size.isdigit():
            return int(size) / 1073741824
    elif sys.platform == "linux":
        try:
            return os.sysconf("SC_PHYS_PAGES") * os.sysconf("SC_PAGE_SIZE") / 1073741824
        except (OSError, ValueError):
            pass
    return 0


@contextmanager
def startup_probe():
    """Start the Linux GPU query before importing services and collect the result once."""
    if sys.platform != "linux":
        yield probe
        return
    try:
        process = subprocess.Popen(_NVIDIA_QUERY, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True)
    except (OSError, subprocess.SubprocessError):
        yield lambda: probe(nvidia_output="")
        return

    deadline = time.monotonic() + _PROBE_TIMEOUT

    def finish():
        try:
            remaining = deadline - time.monotonic()
            if remaining <= 0 and process.poll() is not None:
                # Imports can outlast the deadline even if the query already finished.
                remaining = 0.1
            output, _ = process.communicate(timeout=max(0, remaining))
        except (OSError, subprocess.SubprocessError, UnicodeError):
            output = ""
        return probe(nvidia_output=output.strip())

    with process:
        try:
            yield finish
        finally:
            if process.poll() is None:
                process.kill()


def probe(*, nvidia_output=None):
    hardware = HardwareProfile(platform.processor() or platform.machine(), os.cpu_count() or 1, _ram_gb())
    if sys.platform == "darwin":
        # The macOS engine includes Metal and CPU. Unified memory is shared
        # with the OS, so keep conservative slot and embedding budgets.
        if platform.machine() == "arm64":
            hardware.backend = "metal"
            hardware.gpu_name = _run(["/usr/sbin/sysctl", "-n", "machdep.cpu.brand_string"]) or "Apple GPU"
        return hardware
    raw = _run(_NVIDIA_QUERY) if nvidia_output is None else nvidia_output
    if raw:
        try:
            name, memory = raw.splitlines()[0].rsplit(",", 1)
            hardware.gpu_name = name.strip()
            hardware.vram_gb = float(memory) / 1024
            hardware.backend = "cuda"
        except ValueError:
            pass
    if sys.platform == "win32":
        if hardware.backend == "cpu":
            raw = _run(["powershell", "-NoProfile", "-Command",
                        "Get-CimInstance Win32_VideoController | Select-Object Name | ConvertTo-Json -Compress"])
            try:
                cards = json.loads(raw)
                for card in cards if isinstance(cards, list) else [cards]:
                    name = str(card.get("Name", ""))
                    lower = name.lower()
                    if "nvidia" in lower:
                        hardware.gpu_name, hardware.backend = name, "cuda"
                        break
                    if "radeon" in lower or "amd" in lower:
                        hardware.gpu_name = name
                        if any(word in lower for word in ("rx ", "vega", "navi", "rdna", "graphics")):
                            hardware.backend = "vulkan"
                    elif "intel" in lower and hardware.backend == "cpu":
                        hardware.gpu_name = name
                        if "arc" in lower or "iris xe" in lower or re.search(r"uhd.*\b[7-9]\d\d\b", lower):
                            hardware.backend = "vulkan"
            except (ValueError, TypeError, AttributeError):
                pass
    elif hardware.backend == "cuda" and glibc_version() < MIN_CUDA_GLIBC:
        # The pinned CUDA engine needs newer system libraries than the CPU engine.
        hardware.backend = "cpu"
        log.info("Using CPU AI: the Linux CUDA engine requires glibc 2.38 or newer.")
    return hardware
