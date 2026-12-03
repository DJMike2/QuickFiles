"""The operations a window runs in the background."""
import logging
from pathlib import Path

from app.core.executor import Executor
from app.core.planner import Planner
from app.core.undo import UndoEngine
from app.logging_setup import log_stage

log = logging.getLogger(__name__)


def _planner(context, status, cancelled):
    config = context.config
    return Planner(context.runtime, status, cancelled, shortcuts_movable=config.get("shortcuts_movable"),
                   executables_movable=config.get("executables_movable"),
                   cache_path=config.app_data_dir / "organizer_cache.db")


def _executor(context, root, progress, cancelled):
    config = context.config
    return Executor(root, context.journal, progress, cancelled, config.get("shortcuts_movable"),
                    config.get("executables_movable"))


def scan(context, root, status, progress, cancelled):
    """(inventory, plan) for a preview of the selected folder. Nothing is moved."""
    # The planner validates its own preview; Apply validates again against the disk.
    with log_stage(log, "Organizer scan"):
        inventory, plan = _planner(context, status, cancelled).scan(
            root, exclude_patterns=list(context.config.get("exclude_patterns")),
            progress_cb=lambda count, total, name: status(f"Scanning… {count:,} files"))
    if cancelled():
        raise InterruptedError("Planning stopped")
    return inventory, plan


def apply(context, plan, status, progress, cancelled):
    return _executor(context, Path(plan.root), progress, cancelled).apply(plan)


def undoable_batch(context, since):
    """The latest batch applied after `since` that still has something to undo, or None."""
    batch = context.journal.get_latest_batch()
    if batch is None or batch.applied_at < since:
        return None
    if not any(op.succeeded and not op.undone for op in batch.ops):
        return None
    return batch


def undo(context, batch, status, progress, cancelled):
    return UndoEngine(Path(batch.root), context.journal, progress).undo_batch(batch.id)


def file_arrivals(context, root, names, status, progress, cancelled):
    """Files new files into existing folders without a preview. Returns [(file name, folder)] for those moved."""
    _, plan = _planner(context, status, cancelled).scan(
        root, exclude_patterns=list(context.config.get("exclude_patterns") or []), only_files=set(names),
        existing_only=True)
    result = _executor(context, root, progress, cancelled).apply(plan)
    if result.batch_id is None:
        return []
    batch = context.journal.get_batch_by_id(result.batch_id)
    return [(Path(op.src_abs).name, Path(op.dst_abs).parent.relative_to(root).as_posix())
            for op in batch.ops if op.succeeded and not op.error_msg and op.op_type == 'move']
