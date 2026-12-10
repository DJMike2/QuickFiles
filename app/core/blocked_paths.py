"""The protected locations, and which folder may be selected. checks holds the per-file checks."""
import os
import sys
import time
from pathlib import Path

from app.config import app_data_path
from app.core.checks import is_blocked

UNIX_BLOCKED_ROOTS = (
    "/bin", "/sbin", "/usr", "/lib", "/lib64", "/lib32", "/etc", "/var",
    "/run", "/sys", "/proc", "/dev", "/boot", "/snap", "/opt",
)
_WIN_DRIVE_NAMES = (
    "Windows", "Program Files", "Program Files (x86)", "Program Files (Arm)",
    "ProgramData", "$Recycle.Bin", "Recovery", "System Volume Information",
    "Windows.old", "Config.Msi", "Boot", "EFI", "PerfLogs", "inetpub",
)


def resolve_safe(path: Path) -> Path:
    # Resolution errors must not bypass symlink checks.
    return path.expanduser().resolve()


def blocked_roots() -> list[Path]:
    if sys.platform != "win32":
        roots = [Path(value) for value in UNIX_BLOCKED_ROOTS]
        home = Path.home()
        roots.append(home / "snap")
    else:
        drive = os.environ.get("SystemDrive", "C:")
        roots = [Path(drive + "/") / name for name in _WIN_DRIVE_NAMES]
        for variable in ("SystemRoot", "windir", "ProgramFiles", "ProgramFiles(x86)", "ProgramData"):
            if os.environ.get(variable):
                roots.append(Path(os.environ[variable]))
        roots.extend(_windows_profile_roots())
    roots.append(app_data_path())
    return roots


def _windows_profile_roots() -> list[Path]:
    roots = []
    appdata_covered = False
    for variable in ("APPDATA", "LOCALAPPDATA"):
        value = os.environ.get(variable)
        if not value:
            continue
        path = Path(value)
        if path.parent.name.casefold() == "appdata":
            if path.parent not in roots:
                roots.append(path.parent)
            appdata_covered = True
        else:
            roots.append(path)
    if not appdata_covered:
        roots.append(Path.home() / "AppData")
        local = os.environ.get("LOCALAPPDATA")
        if local:
            roots.append(Path(local) / "Temp")
            roots.append(Path(local) / "Programs")
    return roots


# The resolved protected roots, rebuilt at most every _RESOLVE_SECONDS: a scan checks thousands
# of paths against the same list, and a changed environment or a new link is noticed within seconds.
_PROTECTED: tuple[float, tuple[Path, ...]] = (0., ())
_RESOLVE_SECONDS = 2.


def protected_roots() -> tuple[Path, ...]:
    global _PROTECTED
    now = time.monotonic()
    if not _PROTECTED[1] or now - _PROTECTED[0] > _RESOLVE_SECONDS:
        _PROTECTED = (now, tuple(resolve_safe(root) for root in blocked_roots()))
    return _PROTECTED[1]


def enforce_not_blocked(path: Path):
    if is_blocked(path):
        raise ValueError(f"Protected system location: {path}")


def is_link(path: Path) -> bool:
    """A symbolic link or, on Windows, a junction (Path.is_junction arrived in Python 3.12)."""
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _account_parents() -> list[Path]:
    if sys.platform == "win32":
        return [Path(os.environ.get("SystemDrive", "C:") + "/") / "Users"]
    return [Path("/home")]


def _account_selection_error(root: Path) -> str:
    canonical = resolve_safe(root)
    try:
        home = resolve_safe(Path.home())
    except (OSError, RuntimeError, ValueError):
        home = None
    for parent in _account_parents():
        try:
            resolved = resolve_safe(parent)
        except (OSError, RuntimeError, ValueError):
            continue
        if canonical == resolved:
            return "Select a folder inside your account. This folder contains every account."
        if canonical.parent == resolved and canonical != home:
            return "This folder belongs to another account. Select a folder inside your account."
    return ""


def _storage_drive(drive: Path) -> bool:
    """A whole Windows drive may be organized unless it holds the operating system."""
    if sys.platform != "win32":
        return False
    system = os.environ.get("SystemDrive", "C:").rstrip("\\/").casefold()
    return drive.drive.rstrip("\\/").casefold() != system


def validate_root_selection(root: Path) -> tuple[bool, str]:
    try:
        if not root.is_dir():
            return False, f"Folder does not exist: {root}"
        enforce_not_blocked(root)
        canonical = resolve_safe(root)
        if canonical.parent == canonical and not _storage_drive(canonical):
            return False, "Select a folder rather than the system drive."
        reason = _account_selection_error(root)
        if reason:
            return False, reason
        return True, ""
    except (OSError, RuntimeError, ValueError) as exc:
        return False, str(exc)
