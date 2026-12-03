"""A small local key-value cache for what was already read from files or asked of the model."""
import hashlib
import json
import logging
from pathlib import Path
import sqlite3
import threading


log = logging.getLogger(__name__)
# One open connection per cache file, shared by every thread: {path: (connection, lock)}.
# Opening and closing one for each entry made SQLite flush the file to disk every time.
_OPEN = {}
_OPEN_LOCK = threading.Lock()


def close_caches():
    """Close every cache file once an operation ends, so nothing stays open between operations."""
    with _OPEN_LOCK:
        opened = list(_OPEN.values())
        _OPEN.clear()
    for connection, lock in opened:
        with lock:
            connection.close()


class LocalCache:
    def __init__(self, path=None):
        self.path = Path(path) if path else None

    def _connect(self):
        with _OPEN_LOCK:
            opened = _OPEN.get(self.path)
            if opened is None:
                self.path.parent.mkdir(parents=True, exist_ok=True)
                connection = sqlite3.connect(self.path, timeout=30, check_same_thread=False)
                # A lost cache entry is only asked again, so a write does not wait for the disk.
                connection.execute('PRAGMA journal_mode=WAL')
                connection.execute('PRAGMA synchronous=NORMAL')
                connection.execute('CREATE TABLE IF NOT EXISTS evidence (key TEXT PRIMARY KEY, value TEXT NOT NULL)')
                connection.commit()
                opened = _OPEN[self.path] = (connection, threading.Lock())
            return opened

    def _forget(self, opened):
        """Drop a connection that failed, so the next request opens a new one."""
        with _OPEN_LOCK:
            if _OPEN.get(self.path) is opened:
                del _OPEN[self.path]
        with opened[1]:
            opened[0].close()

    def _run(self, statement, parameters):
        for last in (False, True):
            opened = self._connect()
            connection, lock = opened
            try:
                with lock, connection:
                    return connection.execute(statement, parameters).fetchone()
            except sqlite3.Error:
                # close_caches may close a connection between finding it and using it.
                self._forget(opened)
                if last:
                    raise

    def get(self, key):
        if self.path is None:
            return None
        try:
            row = self._run('SELECT value FROM evidence WHERE key=?', (key,))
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
                self._run('INSERT OR REPLACE INTO evidence VALUES (?,?)', (key, json.dumps(value, ensure_ascii=False)))
            except (OSError, sqlite3.Error):
                log.warning('Organizer cache could not be written: %s', self.path, exc_info=True)


def cache_key(*values):
    return hashlib.sha256(json.dumps(values, sort_keys=True, ensure_ascii=False).encode()).hexdigest()
