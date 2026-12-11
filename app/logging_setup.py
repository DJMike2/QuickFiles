"""Local logging with bounded disk usage."""
from contextlib import contextmanager
from contextvars import ContextVar
import logging
from logging.handlers import RotatingFileHandler
from pathlib import Path
import time
import uuid

_run = ContextVar("log_run", default=None)


class _RunFilter(logging.Filter):
    def filter(self, record):
        run = _run.get()
        record.run_id = run["id"] if run else "-"
        return True


@contextmanager
def log_run():
    token = _run.set({"id": uuid.uuid4().hex[:8]})
    try:
        yield
    finally:
        _run.reset(token)


@contextmanager
def log_stage(logger, name):
    started = time.monotonic()
    logger.info("%s started", name)
    try:
        yield
    except InterruptedError:
        logger.info("%s cancelled after %.3f s", name, time.monotonic() - started)
        raise
    except Exception:
        logger.error("%s failed after %.3f s", name, time.monotonic() - started)
        raise
    else:
        logger.info("%s completed in %.3f s", name, time.monotonic() - started)


def setup_logging(directory: Path):
    directory.mkdir(parents=True, exist_ok=True)
    root = logging.getLogger()
    path = (directory / "app.log").resolve()
    formatter = logging.Formatter("%(asctime)s %(levelname)s %(name)s: [run=%(run_id)s] %(message)s")
    if not any(isinstance(handler, RotatingFileHandler) and Path(handler.baseFilename) == path
               for handler in root.handlers):
        handler = RotatingFileHandler(path, maxBytes=2 * 1024 * 1024, backupCount=2, encoding="utf-8")
        handler.setFormatter(formatter)
        handler.addFilter(_RunFilter())
        root.addHandler(handler)
    if not any(isinstance(handler, logging.StreamHandler) and not isinstance(handler, logging.FileHandler)
               for handler in root.handlers):
        console = logging.StreamHandler()
        console.setLevel(logging.WARNING)
        console.setFormatter(formatter)
        console.addFilter(_RunFilter())
        root.addHandler(console)
    root.setLevel(logging.INFO)


def log_unhandled_exception(exc_type, exc, traceback):
    logging.getLogger(__name__).critical("Unhandled application error", exc_info=(exc_type, exc, traceback))


def log_qt_message(kind, category, message):
    """One message from the window's Qt, by its Qt type name (such as "QtWarningMsg") and category."""
    levels = {"QtDebugMsg": logging.DEBUG, "QtInfoMsg": logging.INFO,
              "QtWarningMsg": logging.WARNING, "QtCriticalMsg": logging.ERROR,
              "QtFatalMsg": logging.CRITICAL}
    level = levels.get(kind, logging.WARNING)
    if (kind == "QtWarningMsg" and category == "qt.qpa.theme.gnome"
            and "org.freedesktop.DBus.Error.UnknownMethod" in message
            and "org.freedesktop.portal.Settings" in message):
        # The app supplies its own theme when desktop appearance settings are unavailable.
        level = logging.INFO
    logging.getLogger(category).log(level, message)
