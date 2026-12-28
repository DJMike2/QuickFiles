"""The operations a window runs in the background, and the plan check it asks for after each preview edit."""
from contextlib import nullcontext
from dataclasses import replace
import logging
from pathlib import Path

from app.ai.llm_server import LLMServerError
from app.core.api import Executor, Planner, UndoEngine, Validator, close_caches
from app.logging_setup import log_run, log_stage

log = logging.getLogger(__name__)
# Operations that keep the local model loaded until they end.
AI_OPERATIONS = {"scan", "watch", "search"}


def public_error(exc):
    """Keep raw diagnostics in logs; show only messages users can act on."""
    if isinstance(exc, LLMServerError):
        return "Local AI couldn’t complete this request. Please try again or check Setup AI."
    if isinstance(exc, PermissionError):
        return "Couldn't access this location. Check its permissions and try again."
    if isinstance(exc, FileNotFoundError):
        return "A required file or folder is unavailable. Check the location and try again."
    return "Couldn't complete this request. Please try again."


def run(context, kind, operation, status, progress, cancelled):
    """Run a background operation and return (result, user-facing error, stopped)."""
    with log_run():
        try:
            with log_stage(log, kind):
                try:
                    activity = context.ai_operation(kind, cancelled) if kind in AI_OPERATIONS else nullcontext()
                    with activity:
                        result = operation(context, status, progress, cancelled)
                finally:
                    context.journal.close()
                    close_caches()
                    if kind in AI_OPERATIONS:
                        # Return large temporary image buffers once per batch, after all readers finish.
                        try:
                            from app.core import _preview
                            _preview.release_unused()
                        except (ImportError, AttributeError):
                            pass
        except InterruptedError:
            return None, "", True
        except Exception as exc:
            log.exception("Background operation failed")
            return None, public_error(exc), False
    return result, "", False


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
            root, exclude_patterns=context.config.get("exclude_patterns"),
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
    """Move new arrivals into existing folders and return (filename, folder) pairs."""
    _, plan = _planner(context, status, cancelled).scan(
        root, exclude_patterns=context.config.get("exclude_patterns"), only_files=names,
        existing_only=True)
    result = _executor(context, root, progress, cancelled).apply(plan)
    if result.batch_id is None:
        return []
    batch = context.journal.get_batch_by_id(result.batch_id)
    return [(Path(op.src_abs).name, Path(op.dst_abs).parent.relative_to(root).as_posix())
            for op in batch.ops if op.succeeded and not op.error_msg and op.op_type == 'move']


def search(context, root, query, status, progress, cancelled):
    return context.search.search(root, query, status, progress, cancelled)


def install(context, status, progress, cancelled):
    """Downloads the AI engine, then the model with image support."""
    context.runtime.shutdown()
    if not context.binary_manager.is_available:
        status("Step 1/2: Installing the AI engine…")
        context.binary_manager.download(progress, cancelled, status)
    if cancelled():
        raise InterruptedError("Installation cancelled")
    status("Step 2/2: Installing the AI model with image support…")
    context.model_manager.download(progress, cancelled)


def check_edit(context, plan, actions):
    """An edited preview as (plan, ''), or (None, why the edit cannot be made)."""
    candidate = replace(plan, actions=actions, warnings=list(plan.warnings))
    report = Validator(Path(plan.root), shortcuts_movable=context.config.get("shortcuts_movable"),
                       executables_movable=context.config.get("executables_movable")).validate_plan(candidate)
    if report.rejected_actions:
        return None, report.rejected_actions[0][1]
    candidate.actions = report.valid_actions
    return candidate, ''
