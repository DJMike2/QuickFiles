"""Validate a complete plan before showing or executing its changes."""
from __future__ import annotations

import copy
import os
import sys
from dataclasses import dataclass, field
from pathlib import Path, PurePosixPath

from app.constants import (
    EXECUTABLE_EXTENSIONS, LIBRARY_EXTENSIONS, LIVE_DATA_EXTENSIONS, PARTIAL_DOWNLOAD_EXTENSIONS,
    SHORTCUT_EXTENSIONS,
)
from app.core.blocked_paths import checked_path, resolve_safe, validate_root_selection
from app.core.checks import relative_parts
from app.core.file_state import identity
from app.core.folder_policy import FolderAuthorization


@dataclass
class ValidationReport:
    valid_actions: list = field(default_factory=list)
    rejected_actions: list = field(default_factory=list)
    warnings: list = field(default_factory=list)


class Validator:
    def __init__(self, root: Path, *, shortcuts_movable=False, executables_movable=False):
        self.root = resolve_safe(root)
        self.shortcuts_movable = shortcuts_movable
        self.executables_movable = executables_movable

    def _reject_immovable(self, source: Path):
        suffix = source.suffix.lower()
        if suffix in LIBRARY_EXTENSIONS:
            raise ValueError("Moving libraries and drivers is disabled")
        if suffix in LIVE_DATA_EXTENSIONS:
            raise ValueError("Moving live databases and disk images is disabled")
        if suffix in PARTIAL_DOWNLOAD_EXTENSIONS:
            raise ValueError("Moving a download in progress is disabled")
        if suffix in SHORTCUT_EXTENSIONS and not self.shortcuts_movable:
            raise ValueError("Moving shortcuts is disabled")
        if suffix in EXECUTABLE_EXTENSIONS and not self.executables_movable:
            raise ValueError("Moving executables is disabled")
        if sys.platform != 'win32' and source.stat().st_mode & 0o111 and not self.executables_movable:
            raise ValueError('Moving executable files requires explicit opt-in')

    def _check_trash(self, action, authorization, checked_folders, trashed, fresh):
        """A duplicate bound for the Trash: an item directly inside the selected folder, beside the
        equal item that stays (dst_rel). Their contents are compared again when the plan is applied."""
        action.src_rel, action.dst_rel = ("/".join(relative_parts(path)) for path in (action.src_rel, action.dst_rel))
        if "/" in action.src_rel or "/" in action.dst_rel or action.src_rel == action.dst_rel:
            raise ValueError("Only an item directly inside the selected folder can go to the Trash as a duplicate")
        source, kept = checked_path(self.root, action.src_rel), checked_path(self.root, action.dst_rel)
        if source.is_symlink() or kept.is_symlink() or not (
                (source.is_file() and kept.is_file()) or (source.is_dir() and kept.is_dir())):
            raise ValueError(f"The duplicate or the copy that stays is missing: {action.src_rel}")
        if os.path.normcase(action.src_rel) in trashed or os.path.normcase(action.dst_rel) in trashed:
            raise ValueError("More than one operation uses this item")
        if source.is_file():
            self._reject_immovable(source)
        authorization.check(source, fresh=fresh, checked=checked_folders)
        snapshot = identity(source.stat())
        if action.source_identity is not None and action.source_identity != snapshot:
            raise ValueError('Source changed since preview; scan again')
        action.source_identity = snapshot

    def validate_plan(self, plan, folder_state=None, *, fresh=True):
        """fresh=False trusts the folder snapshots and only confirms each folder is the same directory."""
        valid, reason = validate_root_selection(self.root)
        if not valid:
            raise ValueError(reason)
        if resolve_safe(Path(plan.root)) != self.root:
            raise ValueError("The plan belongs to a different folder")
        report = ValidationReport(warnings=list(plan.warnings))
        authorization = folder_state or FolderAuthorization(self.root, plan.authorization)
        checked_folders = set()
        sources = set()
        destinations = {}

        def key(value):
            return os.path.normcase(value).replace("\\", "/")

        def occupied(value):
            path = checked_path(self.root, value)
            normalized = key(value)
            return path.exists() or path.is_symlink() or normalized in destinations

        trashed = set()
        # Duplicates go first: each is compared with the copy that stays before anything moves.
        for original in sorted(plan.actions, key=lambda action: action.type != "trash"):
            action = copy.copy(original)
            try:
                if action.type == "trash":
                    self._check_trash(action, authorization, checked_folders, trashed, fresh)
                    report.valid_actions.append(action)
                    trashed.add(key(action.src_rel))
                    continue
                if action.type not in {"move", "rename", "mkdir"}:
                    raise ValueError(f"Unsupported action: {action.type}")
                if any(key(path).split("/")[0] in trashed for path in (action.src_rel, action.dst_rel) if path):
                    raise ValueError("The operation uses a duplicate that goes to the Trash")
                action.dst_rel = "/".join(relative_parts(action.dst_rel))
                destination = checked_path(self.root, action.dst_rel)
                authorization.check(destination, fresh=fresh, checked=checked_folders)
                if action.type != "mkdir":
                    action.src_rel = "/".join(relative_parts(action.src_rel))
                    source = checked_path(self.root, action.src_rel)
                    if not source.is_file():
                        raise ValueError(f"Source is not an existing file: {action.src_rel}")
                    if key(action.src_rel) in sources:
                        raise ValueError("More than one operation uses this source")
                    self._reject_immovable(source)
                    authorization.check(source, fresh=fresh, checked=checked_folders)
                    snapshot = identity(source.stat())
                    if action.source_identity is not None and action.source_identity != snapshot:
                        raise ValueError('Source changed since preview; scan again')
                    action.source_identity = snapshot
                    if key(action.src_rel) == key(action.dst_rel):
                        raise ValueError("Source and destination are identical")
                    if action.type == "move" and PurePosixPath(action.src_rel).parent == PurePosixPath(action.dst_rel).parent:
                        raise ValueError("A move must change the containing folder")
                if occupied(action.dst_rel):
                    raise ValueError(f"Destination already exists: {action.dst_rel}")
                for parent in destination.parents:
                    if parent == self.root:
                        break
                    if parent.exists() and not parent.is_dir():
                        raise ValueError(f"Destination parent is a file: {parent.name}")
                    relative = parent.relative_to(self.root).as_posix()
                    if destinations.get(key(relative)) in {"move", "rename"}:
                        raise ValueError("Destination parent is a planned file")
                prefix = key(action.dst_rel) + "/"
                if action.type != "mkdir" and any(value.startswith(prefix) for value in destinations):
                    raise ValueError("Destination conflicts with a planned folder")
                # MAX_PATH includes the terminating null, so 259 characters can still fail.
                if sys.platform == "win32" and len(str(destination)) >= 259:
                    raise ValueError("Destination exceeds the Windows path limit")
                report.valid_actions.append(action)
                destinations[key(action.dst_rel)] = action.type
                if action.type != "mkdir":
                    sources.add(key(action.src_rel))
            except (OSError, RuntimeError, ValueError) as exc:
                report.rejected_actions.append((original, str(exc)))
                report.warnings.append(f"Rejected: {exc}")
        return report
