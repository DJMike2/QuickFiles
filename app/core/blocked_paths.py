"""Canonical path checks shared by scanning, applying, and undo."""
import os
import stat
import sys
import time
from pathlib import Path

from app.config import app_data_path
from app.core.checks import relative_parts

UNIX_BLOCKED_ROOTS = (
    "/bin", "/sbin", "/usr", "/lib", "/lib64", "/lib32", "/etc", "/var",
    "/run", "/sys", "/proc", "/dev", "/boot", "/snap", "/opt",
)
_WIN_DRIVE_NAMES = (
    "Windows", "Program Files", "Program Files (x86)", "Program Files (Arm)",
    "ProgramData", "$Recycle.Bin", "Recovery", "System Volume Information",
    "Windows.old", "Config.Msi", "Boot", "EFI", "PerfLogs", "inetpub",
)
# FILE_ATTRIBUTE_SYSTEM, plus offline / recall attributes used by cloud placeholders.
_WIN_SYSTEM = 0x4
_WIN_CLOUD = 0x1000 | 0x40000 | 0x400000
_SHELL_NAMES = {"desktop.ini", "thumbs.db", "ehthumbs.db"}
# Every Windows drive, including storage drives, carries these at its root.
_WIN_EVERY_DRIVE = {"$recycle.bin", "system volume information", "recovery"}


def resolve_safe(path: Path) -> Path:
    # Resolution errors must not bypass symlink checks.
    return path.expanduser().resolve()


# Resolving every protected root again for every file dominated bulk checks. Results are
# kept briefly per root path, so a changed environment or a new link is noticed within seconds.
_RESOLVED: dict[Path, tuple[float, Path]] = {}
_RESOLVE_SECONDS = 2.


def _resolved(root: Path) -> Path:
    now = time.monotonic()
    cached = _RESOLVED.get(root)
    if cached is None or now - cached[0] > _RESOLVE_SECONDS:
        cached = _RESOLVED[root] = (now, resolve_safe(root))
    return cached[1]


def _within(path: Path, root: Path) -> bool:
    """path.is_relative_to(root) for resolved paths, without building every parent path."""
    parts, prefix = path.parts, root.parts
    if len(prefix) > len(parts):
        return False
    if sys.platform == "win32":
        return all(part.casefold() == expected.casefold() for part, expected in zip(parts, prefix))
    return parts[:len(prefix)] == prefix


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
# of paths against the same list.
_PROTECTED: tuple[float, tuple[Path, ...]] = (0., ())


def _protected_roots() -> tuple[Path, ...]:
    global _PROTECTED
    now = time.monotonic()
    if not _PROTECTED[1] or now - _PROTECTED[0] > _RESOLVE_SECONDS:
        _PROTECTED = (now, tuple(resolve_safe(root) for root in blocked_roots()))
    return _PROTECTED[1]


def _blocked_canonical(canonical: Path) -> bool:
    """is_blocked for a path that is already resolved."""
    if sys.platform == "win32" and len(canonical.parts) > 1 and canonical.parts[1].casefold() in _WIN_EVERY_DRIVE:
        return True
    return any(_within(canonical, root) for root in _protected_roots())


def is_blocked(path: Path) -> bool:
    try:
        return _blocked_canonical(resolve_safe(path))
    except (OSError, RuntimeError, ValueError):
        return True


def enforce_not_blocked(path: Path):
    if is_blocked(path):
        raise ValueError(f"Protected system location: {path}")


def _protected_filename(name: str) -> bool:
    folded = name.casefold()
    if folded.startswith("~$") or folded in _SHELL_NAMES or folded == "ntuser.ini":
        return True
    for stem in ("ntuser.dat", "usrclass.dat"):
        if folded == stem or folded.startswith((stem + ".", stem + "{")):
            return True
    return False


def is_link(path: Path) -> bool:
    """A symbolic link or, on Windows, a junction (Path.is_junction arrived in Python 3.12)."""
    return path.is_symlink() or (hasattr(path, "is_junction") and path.is_junction())


def _inside_link(path: Path, root: Path) -> bool:
    current = path.parent
    while current != root and current != current.parent:
        try:
            if is_link(current):
                return True
        except OSError:
            return True
        current = current.parent
    return False


def _windows_file_block_reason(path: Path) -> str:
    if sys.platform != "win32":
        return ""
    try:
        info = path.lstat()
    except OSError:
        return ""
    if stat.S_ISDIR(info.st_mode):
        return ""
    attributes = getattr(info, "st_file_attributes", 0)
    if attributes & _WIN_SYSTEM:
        return f"System file: {path.name}"
    if attributes & _WIN_CLOUD:
        return f"Cloud-only file: {path.name}"
    return ""


def checked_path(root: Path, relative: str) -> Path:
    path = root.joinpath(*relative_parts(relative))
    return _checked_local_path(root, path)


def checked_read_path(root: Path, relative: str) -> Path:
    """Read-only searches accept local filenames without portable rename restrictions."""
    if Path(relative).is_absolute() or '..' in Path(relative).parts:
        raise ValueError('Search path must stay inside the selected folder')
    return _checked_local_path(root, root / relative)


def walk_read_check(root: Path):
    """checked_read_path for a top-down walk of a validated, resolved root that enters only the
    folders this accepts. Those are real folders inside the root, so an entry resolves to itself
    unless it is a link, and only protected locations inside the root can contain it. Returns
    allowed(relative, path) for the entry's path below the root and its full path."""
    fold = str.casefold if sys.platform == "win32" else str
    # Protected locations inside the root, as relative folder prefixes.
    prefixes = [fold("/".join(path.parts[len(root.parts):])) + "/"
                for path in _protected_roots() if _within(path, root)]
    if sys.platform == "win32" and len(root.parts) == 1:
        prefixes += [name + "/" for name in _WIN_EVERY_DRIVE]

    def allowed(relative: str, path: str) -> bool:
        if os.path.islink(path) or (hasattr(os.path, "isjunction") and os.path.isjunction(path)):
            return False
        if any((fold(relative) + "/").startswith(prefix) for prefix in prefixes):
            return False
        return not (_protected_filename(relative.rpartition("/")[2]) or _windows_file_block_reason(Path(path)))
    return allowed


def _checked_local_path(root: Path, path: Path) -> Path:
    try:
        canonical = resolve_safe(path)
        inside = _within(canonical, _resolved(root))
        blocked = inside and _blocked_canonical(canonical)
    except (OSError, RuntimeError, ValueError):
        inside, blocked = False, True
    if not inside:
        raise ValueError(f"Path is outside the selected folder: {path}")
    if blocked:
        raise ValueError(f"Protected system location: {path}")
    if is_link(path):
        raise ValueError(f"Links are not movable: {path}")
    if _inside_link(path, _resolved(root)):
        raise ValueError(f"Path is inside a link: {path}")
    if _protected_filename(path.name):
        raise ValueError(f"Protected file: {path.name}")
    reason = _windows_file_block_reason(path)
    if reason:
        raise ValueError(reason)
    return path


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
