"""Preferences stored in the user's application-data directory."""
from __future__ import annotations

import copy
import json
import logging
import os
import sys
from pathlib import Path

from app.core.api import APP_DATA_DIR_NAME, standard_folder

DEFAULTS = {
    "theme": "light",
    "exclude_patterns": ["*.tmp", "~$*", "Thumbs.db", ".DS_Store"],
    "shortcuts_movable": True,
    "executables_movable": True,
    "watch_new_files": False,
    "window_geometry": None,
}


def app_data_path() -> Path:
    if sys.platform == "darwin":
        base = Path.home() / "Library" / "Application Support"
    elif sys.platform == "win32":
        base = Path(os.environ.get("APPDATA", Path.home() / "AppData/Roaming"))
    else:
        base = Path.home() / ".local/share"
    return base / APP_DATA_DIR_NAME


def desktop_path() -> Path:
    return standard_folder("Desktop") or Path.home() / "Desktop"


class AppConfig:
    def __init__(self, app_data_dir: Path | None = None):
        self.app_data_dir = app_data_dir or app_data_path()
        self._path = self.app_data_dir / "config.json"
        self._data = copy.deepcopy(DEFAULTS)
        desktop = desktop_path()
        self._data.update(allowed_root=str(desktop), search_root=str(desktop))
        try:
            stored = json.loads(self._path.read_text(encoding="utf-8"))
        except FileNotFoundError:
            return
        except (OSError, ValueError) as exc:
            logging.getLogger(__name__).warning("Could not read preferences: %s", exc)
            return
        if not isinstance(stored, dict):
            return
        self._data.update({key: value for key, value in stored.items() if key in self._data})
        # Older settings used one switch for both shortcuts and executables.
        if "executables_movable" not in stored:
            self._data["executables_movable"] = bool(self._data["shortcuts_movable"])
        # Repair only the missing legacy default, never a custom selection.
        legacy = Path.home() / "Desktop"
        if desktop != legacy:
            try:
                if desktop.is_dir() and not legacy.is_dir():
                    for key in ("allowed_root", "search_root"):
                        if self._data[key] == str(legacy):
                            self._data[key] = str(desktop)
            except OSError as exc:
                logging.getLogger(__name__).warning("Could not check the old Desktop location: %s", exc)

    def get(self, key, default=None):
        return self._data.get(key, default)

    def update(self, values):
        self._data.update(values)
        self.app_data_dir.mkdir(parents=True, exist_ok=True)
        temporary = self._path.with_suffix(".tmp")
        temporary.write_text(json.dumps(self._data, indent=2), encoding="utf-8")
        temporary.replace(self._path)

    @property
    def models_dir(self):
        return self.app_data_dir / "models"

    @property
    def db_path(self):
        return self.app_data_dir / "organizer.db"
