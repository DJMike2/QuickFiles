"""A small local key-value cache for what was already read from files or asked of the model."""
import hashlib
import json
import logging
from contextlib import closing
from pathlib import Path
import sqlite3


log = logging.getLogger(__name__)


class LocalCache:
    def __init__(self, path=None):
        self.path = Path(path) if path else None

    def _connect(self):
        self.path.parent.mkdir(parents=True, exist_ok=True)
        connection = sqlite3.connect(self.path, timeout=30)
        connection.execute('CREATE TABLE IF NOT EXISTS evidence (key TEXT PRIMARY KEY, value TEXT NOT NULL)')
        return connection

    def get(self, key):
        if self.path is None:
            return None
        try:
            with closing(self._connect()) as connection, connection:
                row = connection.execute('SELECT value FROM evidence WHERE key=?', (key,)).fetchone()
        except (OSError, sqlite3.Error):
            log.warning('Organizer cache could not be read: %s', self.path, exc_info=True)
            return None
        if row:
            try:
                return json.loads(row[0])
            except ValueError:
                pass
        return None

    def put(self, key, value):
        if self.path is not None:
            try:
                with closing(self._connect()) as connection, connection:
                    connection.execute('INSERT OR REPLACE INTO evidence VALUES (?,?)',
                                       (key, json.dumps(value, ensure_ascii=False)))
            except (OSError, sqlite3.Error):
                log.warning('Organizer cache could not be written: %s', self.path, exc_info=True)


def cache_key(*values):
    return hashlib.sha256(json.dumps(values, sort_keys=True, ensure_ascii=False).encode()).hexdigest()
