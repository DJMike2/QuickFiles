"""Supported platforms."""
import os
import sys

MIN_WINDOWS_BUILD = 17763  # Windows 10 version 1809.
MIN_GLIBC = (2, 35)
MIN_CUDA_GLIBC = (2, 38)


def glibc_version():
    try:
        return tuple(int(part) for part in os.confstr("CS_GNU_LIBC_VERSION").split()[1].split("."))
    except (AttributeError, OSError, TypeError, ValueError, IndexError):
        return ()


def require_supported_platform():
    if sys.platform == "darwin":
        return
    if sys.platform not in {"win32", "linux"}:
        raise RuntimeError("QuickFiles supports Windows, Linux and macOS.")
    if sys.platform == "win32":
        version = sys.getwindowsversion()
        if (version.major, version.build) < (10, MIN_WINDOWS_BUILD):
            raise RuntimeError("QuickFiles requires Windows 10 version 1809 or newer, or Windows 11.")
    elif glibc_version() < MIN_GLIBC:
        raise RuntimeError("QuickFiles requires Ubuntu 22.04 or a Linux system with glibc 2.35 or newer.")

