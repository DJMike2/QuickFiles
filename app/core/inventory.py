"""Metadata collected without changing the scanned files."""
from dataclasses import dataclass, field


@dataclass
class FileEntry:
    rel_path: str
    extension: str
    abs_path: str
    size_bytes: int = 0
    modified_ts: float = 0
    is_conservative: bool = False
    depth: int = 0

    @property
    def filename(self):
        return self.rel_path.rpartition('/')[2]


@dataclass
class ScanInventory:
    root: str
    entries: list[FileEntry] = field(default_factory=list)
    directories: list[str] = field(default_factory=list)
    protected_directories: list[str] = field(default_factory=list)
    skipped_count: int = 0
    error_count: int = 0
    authorization: dict = field(default_factory=dict)
    # The survey's short description of each judged folder, by relative path.
    folder_notes: dict = field(default_factory=dict)
    # Collections the survey found to be dumps of unrelated files: their own files are filed like
    # the loose ones, and nothing is filed into them.
    dumps: list[str] = field(default_factory=list)

    @property
    def total_files(self):
        return len(self.entries)
