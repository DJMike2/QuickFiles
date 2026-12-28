"""Verify a packaged application using disposable files and no model downloads."""
import json
import logging
from pathlib import Path
import subprocess
import sys
import tempfile
import traceback
import zlib


def _pdf(text, *, compress=False):
    """A one-page PDF with one line of text."""
    content = b"BT /F1 12 Tf 72 720 Td (" + text.encode("ascii") + b") Tj ET"
    if compress:
        content = zlib.compress(content)
    encoding = b"/Filter /FlateDecode " if compress else b""
    objects = [b"<< /Type /Catalog /Pages 2 0 R >>",
               b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>",
               b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] /Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>",
               b"<< %s/Length %d >>\nstream\n%s\nendstream" % (encoding, len(content), content),
               b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"]
    data = b"%PDF-1.4\n"
    offsets = []
    for number, body in enumerate(objects, 1):
        offsets.append(len(data))
        data += b"%d 0 obj\n%s\nendobj\n" % (number, body)
    table = len(data)
    data += b"xref\n0 %d\n0000000000 65535 f \n" % (len(objects) + 1)
    data += b"".join(b"%010d 00000 n \n" % offset for offset in offsets)
    return data + b"trailer\n<< /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, table)


def _check_mac_destinations(files, first, second):
    from app.core import api

    validator = api.Validator(files)
    snapshot = {".": api.directory_state(files)}

    def conflict(left, right):
        actions = [api.PlanAction("move", source.name, target, target.split("/")[0])
                   for source, target in ((first, left), (second, right))]
        plan = api.OrganizationPlan(str(files), actions, authorization=snapshot)
        return bool(validator.validate_plan(plan).rejected_actions)

    # Use the test volume's actual behavior, including on case-sensitive APFS.
    ignores_case = (files / second.name.lower()).exists()
    assert conflict("Travel/Report.txt", "Travel/report.txt") == ignores_case
    assert conflict("Travel/one.txt", "travel/two.txt") == ignores_case
    assert conflict("Travel/café.txt", "Travel/cafe\u0301.txt")
    assert not conflict("Travel/one.txt", "Travel/two.txt")


def _check_mac_duplicates(root):
    import plistlib
    from app.core import api

    folders = [root / "First", root / "Second"]
    files = [folder / "notes.txt" for folder in folders]
    for path in files:
        path.parent.mkdir()
        path.write_bytes(b"same bytes")
    assert api.find_duplicates(files) and api.find_duplicates(folders)
    tags = plistlib.dumps(["Travel"], fmt=plistlib.FMT_BINARY)
    subprocess.run(["/usr/bin/xattr", "-wx", "com.apple.metadata:_kMDItemUserTags", tags.hex(), files[1]], check=True)
    assert not api.find_duplicates(files)
    assert not api.find_duplicates(folders)


def _check_mac_files(root):
    from app.core import api

    _check_mac_duplicates(root)
    files = root / "Mac files"
    files.mkdir()
    can_read = api.walk_read_check(files)
    for name in ("Demo.app", "Pictures.photoslibrary", "Library.bundle", "Movie.MP4.download",
                 "Report.pages", "Budget.numbers", "Slides.key", "Backup.sparsebundle"):
        package = files / name
        package.mkdir()
        (package / "inside.txt").write_text("Leave in place")
        assert api.is_blocked(package) and api.is_blocked(package / "inside.txt")
        assert not can_read(name, package)
    home = Path.home().resolve()
    assert api.is_blocked(home / "library")
    assert not api.walk_read_check(home)("LiBrArY", home / "LiBrArY")
    backups = [root / "Backup", root / "Backup copy"]
    for backup in backups:
        package = backup / "Photos.photoslibrary"
        package.mkdir(parents=True)
        (package / "index").write_bytes(b"photos")
    assert not api.find_duplicates(backups)
    (files / "cloud.icloud").touch()
    document = files / "Single.pages"
    document.write_bytes(b"ordinary file")
    assert not api.is_blocked(document) and can_read(document.name, document)
    source = files / "旅行.txt"
    source.write_text("Travel")
    inventory = api.Scanner(files).scan()
    assert {entry.rel_path for entry in inventory.entries} == {source.name, document.name}
    _check_mac_destinations(files, source, document)
    journal = api.Journal(root / "journal.db")
    try:
        action = api.PlanAction("move", source.name, "Travel/" + source.name, "Travel")
        plan = api.OrganizationPlan(str(files), [action], authorization={".": api.directory_state(files)})
        metadata = files / ".DS_Store"
        metadata.write_bytes(b"view settings")
        validator = api.Validator(files)
        assert not validator.validate_plan(plan).rejected_actions
        metadata.write_bytes(b"updated settings")
        assert not validator.validate_plan(plan).rejected_actions
        extra = files / "new.txt"
        extra.write_text("Unrelated file")
        assert validator.validate_plan(plan).rejected_actions
        extra.unlink()
        metadata.unlink()
        metadata.symlink_to(source.name)
        assert validator.validate_plan(plan).rejected_actions
        metadata.unlink()
        metadata.write_bytes(b"updated settings")
        result = api.Executor(files, journal).apply(plan)
        assert result.succeeded == 1 and not source.exists(), result.errors
        assert (files / action.dst_rel).read_text() == "Travel"
        undo = api.UndoEngine(files, journal).undo_batch(result.batch_id)
        assert not undo.errors and source.read_text() == "Travel"
        assert metadata.read_bytes() == b"updated settings"
    finally:
        journal.close()


def _check_thumbnail(path):
    import io
    from PIL import Image
    from app.ai.media import image_frame

    # Exercise packed RGB rows and odd thumbnail dimensions. EXIF requires the Pillow path.
    image = Image.frombytes("RGB", (97, 59), bytes(i % 251 for i in range(97 * 59 * 3)))
    for orientation in (None, 6):
        if orientation:
            exif = Image.Exif()
            exif[274] = orientation
            image.save(path, exif=exif)
            expected = image.transpose(Image.Transpose.ROTATE_270)
        else:
            image.save(path)
            expected = image.copy()
        expected.thumbnail((53, 53))
        output = io.BytesIO()
        expected.save(output, "JPEG", quality=85)
        assert image_frame(path, side=53) == output.getvalue()


def _run_checks(engine):
    import av
    import numpy as np
    from PIL import Image

    from app.ai.llm_server import engine_environment
    from app.ai.media import image_frame, recording_facts, scanned_page
    from app.bootstrap import AppContext
    from app.config import AppConfig
    from app.core import _pngdecode, _preview
    from app.core.api import Preparation, Scanner, media_facts, pdf_layout, read_content, scanner_binary
    from app.logging_setup import setup_logging
    from app.platforms import glibc_version, require_supported_platform

    require_supported_platform()
    assert av.library_versions and np.isfinite(np.asarray([1.0])).all()
    # AppData and macOS /private/var are protected from organization.
    temporary_parent = Path.home() if sys.platform in {"win32", "darwin"} else None
    with tempfile.TemporaryDirectory(prefix="quickfiles-check-", dir=temporary_parent) as directory:
        root = Path(directory)
        if sys.platform == "darwin":
            _check_mac_files(root)
        files = root / "files"
        files.mkdir()
        (files / "notes.txt").write_text("QuickFiles compatibility check", encoding="utf-8")
        # Exercise the standalone worker directly so the text fallback cannot mask a broken package.
        worker = scanner_binary().with_name("inkskim-worker.exe" if sys.platform == "win32" else "inkskim-worker")
        document_path = files / "document.pdf"
        document_path.write_bytes(_pdf("QuickFiles compatibility check", compress=True))
        second = root / "café.pdf"
        second.write_bytes(_pdf("Second"))
        request = b"".join(str(path).encode("utf-8") + b"\0" for path in (document_path, second))
        flags = subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0
        output = subprocess.check_output([str(worker)], input=request, timeout=15, creationflags=flags)
        assert output == b"PDF1 32\nQuickFiles compatibility check\n\nPDF1 8\nSecond\n\n"
        # Only the first document has a fully decoded, single Flate stream.
        hints = subprocess.check_output([str(worker), "--layout"], input=request, timeout=15, creationflags=flags)
        assert hints == b"PDF1 plain 32\nQuickFiles compatibility check\n\nPDF1 8\nSecond\n\n"
        assert pdf_layout(document_path) == {"images": 0, "shapes": 0, "image_coverage": 0}
        Image.new("RGB", (32, 32), "white").save(files / "picture.png")
        # Import both modules explicitly so a missing one cannot silently fall back to Pillow.
        encoded = (files / "picture.png").read_bytes()
        assert _pngdecode.decode(encoded, 32, 32, 3) == bytes([255]) * (32 * 32 * 4)
        assert _pngdecode.decode(encoded[:-1], 32, 32, 3) is None
        assert _preview.tile(b"short", 64, 64, 192, 32, 32, 1) is None
        _check_thumbnail(root / "thumbnail.png")
        assert image_frame(files / "picture.png").startswith(b"\xff\xd8")
        assert scanned_page(document_path).startswith(b"\xff\xd8")
        project = files / "project"
        (project / ".git").mkdir(parents=True)
        (project / "keep.txt").write_text("Protected project file", encoding="utf-8")
        (project / "other.txt").write_text("Another file", encoding="utf-8")
        filtered = Scanner(files, exclude_patterns=[str(Path("project") / "keep.txt")]).scan()
        visible = {entry.rel_path for entry in filtered.entries}
        assert "project/other.txt" in visible and "project/keep.txt" not in visible
        inventory = Scanner(files, filing_folders=[]).scan()
        assert {entry.rel_path for entry in inventory.entries} == {"notes.txt", "document.pdf", "picture.png"}
        notes = next(entry for entry in inventory.entries if entry.filename == "notes.txt")
        assert read_content(notes) == "QuickFiles compatibility check"
        document = next(entry for entry in inventory.entries if entry.filename == "document.pdf")
        assert "QuickFiles compatibility check" in read_content(document)
        assert media_facts(files / "picture.png", ".png") == "32x32 pixels, no camera data"
        prepared = Preparation(recording_facts=recording_facts).prepare(inventory)
        assert [(row["name"], row["basis"]) for row in prepared] == [
            ("document.pdf", "content"), ("notes.txt", "content"), ("picture.png", "image")]
        assert (project / "keep.txt").read_text() == "Protected project file"

        if engine:
            binary = Path(engine).resolve()
            subprocess.run([str(binary), "--version"], env=engine_environment(binary),
                           capture_output=True, check=True, timeout=30,
                           creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0)

        config = AppConfig(root / "state")
        config.update({"allowed_root": str(files), "search_root": str(files), "watch_new_files": False})
        setup_logging(config.app_data_dir / "logs")
        try:
            context = AppContext(config)
            try:
                resources = Path(__file__).resolve().parent.parent
                assert (resources / "LICENSE").is_file()
                themes = resources / "app" / "ui" / "themes"
                for theme in ("light", "dark"):
                    assert (themes / (theme + ".qss")).is_file()
            finally:
                context.shutdown()
        finally:
            # Release temporary logs before cleanup; Windows keeps open files locked.
            for handler in logging.getLogger().handlers[:]:
                if isinstance(handler, logging.FileHandler) and Path(handler.baseFilename).is_relative_to(root):
                    handler.close()
                    logging.getLogger().removeHandler(handler)
    return {"passed": True, "platform": sys.platform,
            "glibc": glibc_version() if sys.platform == "linux" else None,
            "checks": ["scanner", "folder authorization", "file preparation", "PDF text/image/video libraries", "themes", "backend services"] + (["CPU engine version"] if engine else [])}


def check_package(report, engine=None):
    try:
        result = _run_checks(engine)
    except Exception as exc:
        result = {"passed": False, "platform": sys.platform, "error": traceback.format_exc()}
        if isinstance(exc, subprocess.CalledProcessError):
            result["stderr"] = (exc.stderr or b"")[:4096].decode("utf-8", "replace")
    Path(report).write_text(json.dumps(result, indent=2), encoding="utf-8")
    return 0 if result["passed"] else 1
