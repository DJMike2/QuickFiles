"""Read what a file says, without ever executing its contents.

Three parts: PDF text and layout (shared), the short excerpt the search index stores
(read_content), and the bounded evidence the organizer describes a file from (extract_evidence)."""
from collections import Counter
from contextlib import closing, contextmanager
from dataclasses import dataclass
import html
from html.parser import HTMLParser
import logging
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import threading
import time
import unicodedata
import zipfile

from app.constants import READABLE_EXTENSIONS
from app.platforms import external_environment

log = logging.getLogger(__name__)
_PDFIUM_LOCK = threading.Lock()


def _check_cancelled(cancelled):
    if cancelled and cancelled():
        raise InterruptedError('File reading stopped')


@contextmanager
def pdf_document(path, *, cancelled=None):
    # PDFium is not thread-safe, including calls on different documents.
    _check_cancelled(cancelled)
    while not _PDFIUM_LOCK.acquire(timeout=0.05):
        _check_cancelled(cancelled)
    try:
        _check_cancelled(cancelled)
        import pypdfium2 as pdfium
        with closing(pdfium.PdfDocument(str(path))) as document:
            yield document
    finally:
        _PDFIUM_LOCK.release()


def _pdfium_text(path, pages, *, cancelled=None):
    chunks = []
    limit = 12000 * pages
    with pdf_document(path, cancelled=cancelled) as document:
        for index in range(min(pages, len(document))):
            _check_cancelled(cancelled)
            with closing(document[index]) as page, closing(page.get_textpage()) as textpage:
                chunks.append(textpage.get_text_bounded()[:limit])
        _check_cancelled(cancelled)
    return ' '.join(chunks)[:limit]


def pdf_layout(path, *, cancelled=None):
    # Inspect the same first three pages used for search excerpts, without rendering them.
    import pypdfium2.raw as raw
    images, shapes, coverage = 0, 0, 0.
    with pdf_document(path, cancelled=cancelled) as document:
        for index in range(min(3, len(document))):
            _check_cancelled(cancelled)
            with closing(document[index]) as page:
                width, height = page.get_size()
                image_area = 0.
                for obj in page.get_objects():
                    _check_cancelled(cancelled)
                    if obj.type == raw.FPDF_PAGEOBJ_IMAGE:
                        images += 1
                        left, bottom, right, top = obj.get_bounds()
                        image_area += (max(0., min(width, right) - max(0., left)) *
                                       max(0., min(height, top) - max(0., bottom)))
                    elif obj.type in (raw.FPDF_PAGEOBJ_PATH, raw.FPDF_PAGEOBJ_SHADING):
                        shapes += 1
                coverage = max(coverage, min(1., image_area / max(width * height, 1.)))
    _check_cancelled(cancelled)
    return {'images': images, 'shapes': shapes, 'image_coverage': coverage}


def _pdf_text(path, pages=1, *, cancelled=None):
    _check_cancelled(cancelled)
    if shutil.which("pdftotext"):
        command = ["pdftotext", "-f", "1", "-l", str(pages), "-nopgbrk", str(path), "-"]
        process = subprocess.Popen(command, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                   env=external_environment(),
                                   creationflags=subprocess.CREATE_NO_WINDOW if sys.platform == "win32" else 0)
        try:
            deadline = time.monotonic() + 4 * pages
            while True:
                _check_cancelled(cancelled)
                remaining = deadline - time.monotonic()
                if remaining <= 0:
                    raise subprocess.TimeoutExpired(command, 4 * pages)
                try:
                    stdout, stderr = process.communicate(timeout=min(0.05, remaining))
                    break
                except subprocess.TimeoutExpired:
                    pass
        finally:
            if process.poll() is None:
                process.kill()
            process.communicate()
        if process.returncode:
            log.warning('PDF reader failed for %s (exit %s): %s', path, process.returncode,
                        stderr[:2048].decode('utf-8', 'replace').strip())
        else:
            text = stdout[:12000 * pages].decode("utf-8", "replace")
            if text.strip():
                return text
    # Keep normal extraction unchanged; PDFium recovers encrypted or unsupported PDFs.
    if path.stat().st_size <= 50 * 1024 * 1024:
        try:
            from pypdf import PdfReader
            with path.open('rb') as stream:
                reader = PdfReader(stream, strict=False)
                chunks = []
                for page in reader.pages[:pages]:
                    _check_cancelled(cancelled)
                    chunks.append(page.extract_text() or "")
            _check_cancelled(cancelled)
            text = " ".join(chunks)[:12000 * pages]
            if text.strip():
                return text
        except InterruptedError:
            raise
        except Exception:
            log.debug('Primary PDF reader failed for %s; trying PDFium', path, exc_info=True)
        try:
            return _pdfium_text(path, pages, cancelled=cancelled)
        except InterruptedError:
            raise
        except Exception:
            log.warning('PDF reader failed for %s', path, exc_info=True)
    return ""


def _slide_number(name):
    match = re.search(r"(\d+)\.xml$", name)
    return int(match[1]) if match else 0


def read_content(entry, read_limit=1200, *, max_chars=180, detailed=False, cancelled=None):
    """detailed=True (search) reads a few PDF pages, every slide and more archive entries."""
    _check_cancelled(cancelled)
    if read_limit <= 0:
        return ""
    path = Path(entry.abs_path)
    extension = entry.extension
    text = ""
    try:
        if extension == ".pdf":
            text = _pdf_text(path, 3 if detailed else 1, cancelled=cancelled)
        elif extension == ".pptx" and detailed:
            with zipfile.ZipFile(path) as archive:
                slides = sorted((name for name in archive.namelist()
                                 if re.fullmatch(r"ppt/slides/slide\d+\.xml", name)), key=_slide_number)
                parts = []
                for name in slides[:60]:
                    with archive.open(name) as stream:
                        parts.append(stream.read(100_000).decode("utf-8", "replace"))
            text = html.unescape(re.sub(r"<[^>]+>", " ", " ".join(parts)))
        elif extension in {".docx", ".pptx", ".xlsx"}:
            member = {".docx": "word/document.xml", ".pptx": "ppt/slides/slide1.xml",
                      ".xlsx": "xl/sharedStrings.xml"}[extension]
            with zipfile.ZipFile(path) as archive, archive.open(member) as stream:
                xml = stream.read(200_000).decode("utf-8", "replace")
            text = html.unescape(re.sub(r"<[^>]+>", " ", xml))
        elif extension == ".zip" and entry.size_bytes < 500_000_000:
            with zipfile.ZipFile(path) as archive:
                text = "Archive entries: " + ", ".join(item.filename for item in archive.infolist()[:25 if detailed else 6])
        elif extension in READABLE_EXTENSIONS:
            with path.open("rb") as stream:
                text = stream.read(min(read_limit, max(1200, max_chars * 3))).decode("utf-8", "replace")
    except InterruptedError:
        raise
    except (OSError, ValueError, KeyError, zipfile.BadZipFile, subprocess.SubprocessError):
        log.warning('Could not read file content: %s', path, exc_info=True)
    return re.sub(r"\s+", " ", text).strip()[:max_chars]

# How much of one file is read: plain text, the XML inside an Office file, and the text kept.
TEXT_BYTES = 32 * 1024
OFFICE_BYTES = 256 * 1024
TEXT_CHARS = 12000

# Control characters are dropped, except those Python treats as whitespace.
_TEXT_TRANSLATION = str.maketrans({
    "\u2018": "'", "\u2019": "'", "\u201c": '"', "\u201d": '"', "\u2013": "-", "\u2014": "-",
    **{chr(code): None for code in (*range(32), *range(127, 160))
       if not chr(code).isspace()},
})


def compact(text):
    # PDF typography (curly quotes, ligatures, dashes) becomes plain characters.
    text = unicodedata.normalize("NFKC", text).translate(_TEXT_TRANSLATION)
    return re.sub(r"\s+", " ", text).strip()


@dataclass(frozen=True)
class ContentEvidence:
    """status: content, archive_listing, no_text, unsupported or unreadable."""
    status: str
    text: str = ""


class _HTMLText(HTMLParser):
    def __init__(self):
        super().__init__(convert_charrefs=True)
        self.parts = []
        self.hidden = 0

    def handle_starttag(self, tag, attrs):
        if tag in {'script', 'style'}:
            self.hidden += 1

    def handle_endtag(self, tag):
        if tag in {'script', 'style'} and self.hidden:
            self.hidden -= 1
        elif tag in {'p', 'div', 'tr', 'li', 'h1', 'h2', 'h3', 'section', 'article'} and not self.hidden:
            self.parts.append('\n')

    def handle_data(self, data):
        if not self.hidden:
            self.parts.append(data)


def literal_passages(source, width=140, count=16):
    """Finite support choices copied from evidence, including Unicode verbatim.

    Constraining quote outputs to these passages prevents transport/copy mistakes
    from rejecting an otherwise sound judgment. Relevance still needs semantic
    matching and independent review; a literal passage alone is not approval.
    """
    source = compact(source)
    passages, start = [], 0
    while start < len(source) and len(passages) < count:
        end = min(len(source), start+width)
        if end < len(source):
            boundary = source.rfind(' ', start+width//2, end)
            if boundary > start:
                end = boundary
        value = source[start:end].strip()
        if value:
            passages.append(value)
        start = end
        while start < len(source) and source[start].isspace():
            start += 1
    return list(dict.fromkeys(passages))


def _xml_text(archive, member, budget):
    with archive.open(member) as stream:
        xml = stream.read(budget).decode("utf-8", "replace")
    # Keep adjacent cells/paragraphs from merging into invented words.
    xml = re.sub(r'</(?:\w+:)?(?:p|row|tr)>', '\n', xml)
    return html.unescape(re.sub(r"<[^>]+>", " ", xml))


def _archive_directory(stream, cancelled=None):
    """The ZIP directory of an open file as a ZipFile, or None when it is too large to parse.

    zipfile loads the entire directory, even when only a few names are needed, so that
    metadata is bounded before parsing. Archive contents are never unpacked."""
    _check_cancelled(cancelled)
    stream.seek(0, 2)
    size = stream.tell()
    # Include the 22-byte end record, its maximum comment and a ZIP64 locator.
    stream.seek(max(0, size - 65577))
    tail = stream.read(65577)
    end = tail.rfind(b"PK\x05\x06")
    if end < 0 or end + 22 > len(tail):
        raise zipfile.BadZipFile("Archive directory is missing or truncated")
    entries, directory_size = struct.unpack_from("<HL", tail, end + 10)
    # ZIP64 records can override the ordinary record's declared limits.
    zip64 = end >= 20 and tail[end-20:end-16] == b"PK\x06\x07"
    if zip64 or entries > 8192 or directory_size > 1024 * 1024:
        return None
    _check_cancelled(cancelled)
    archive = zipfile.ZipFile(stream)
    _check_cancelled(cancelled)
    return archive


def _archive_summary(path, *, cancelled=None, limit=40):
    """Member names from the ZIP directory alone. A listing longer than the limit skips folders
    that merely wrap everything, collapses the remaining folders to file counts and adds a
    count of file types, so a large archive is described by its layout, not its first names."""
    with Path(path).open("rb") as stream:
        archive = _archive_directory(stream, cancelled)
        if archive is None:
            return None
        with archive:
            names = [item.filename for item in archive.infolist() if not item.is_dir()]
    text = f"Archive member names ({len(names)} file{'' if len(names) == 1 else 's'})"
    if len(names) <= limit:
        return text + ": " + ", ".join(names)
    parts = [name.split("/") for name in names]
    depth = 0
    while all(len(part) > depth + 1 for part in parts) and len({part[depth] for part in parts}) == 1:
        depth += 1
    if depth:
        text += ", all inside " + "/".join(parts[0][:depth]) + "/"
    folders, files = Counter(), []
    for part in parts:
        if len(part) > depth + 1:
            folders[part[depth] + "/"] += 1
        else:
            files.append(part[depth])
    entries = [f"{folder} ({count} files)" for folder, count in folders.most_common()] + files
    text += ": " + ", ".join(entries[:limit])
    if len(entries) > limit:
        text += f", and {len(entries) - limit} more"
    types = Counter("." + part[-1].rpartition(".")[2].lower() if "." in part[-1][1:] else "no extension"
                    for part in parts)
    return text + "\nFile types: " + ", ".join(f"{kind} {count}" for kind, count in types.most_common(8))


def _garbled(text):
    return "\x00" in text or text.count("\ufffd") > max(2, len(text) // 100)


def extract_evidence(entry, *, cancelled=None):
    """Never download placeholders, execute files, or interpret instructions in them.

    Callers check file eligibility and identity before and after this operation.
    PDFs sample three pages; Office XML reads are bounded even in compressed files.
    Archive member names are explicitly weaker evidence than document contents.
    """
    _check_cancelled(cancelled)
    path = Path(entry.abs_path)
    extension = entry.extension.lower()
    text = ""
    status = "content"
    try:
        if extension == ".pdf":
            text = _pdf_text(path, pages=3, cancelled=cancelled)
        elif extension in {".docx", ".pptx", ".xlsx", ".odt", ".ods", ".odp"}:
            with zipfile.ZipFile(path) as archive:
                names = set(archive.namelist())
                if extension == ".pptx":
                    members = sorted((name for name in names if re.fullmatch(
                        r"ppt/slides/slide\d+\.xml", name)), key=_slide_number)
                elif extension == ".xlsx":
                    members = (["xl/sharedStrings.xml"] if "xl/sharedStrings.xml" in names else [])
                    members += sorted(name for name in names if re.fullmatch(
                        r"xl/worksheets/sheet\d+\.xml", name))
                else:
                    members = ["word/document.xml" if extension == ".docx" else "content.xml"]
                chunks = []
                remaining = OFFICE_BYTES
                for member in members[:60]:
                    _check_cancelled(cancelled)
                    size = min(archive.getinfo(member).file_size, remaining)
                    chunks.append(_xml_text(archive, member, size))
                    remaining -= size
                    if remaining <= 0:
                        break
                text = " ".join(chunks)
        elif extension == ".zip":
            # Only the archive's own index at its end is read, within fixed bounds, whatever the
            # archive's size; an index too large to parse falls back to the name.
            text = _archive_summary(path, cancelled=cancelled)
            if text is None:
                return ContentEvidence("unsupported")
            status = "archive_listing"
        # A file without an extension is tried as text; the decoding check below rejects binary data.
        elif extension in READABLE_EXTENSIONS | {".m", ".tex", ".tsv", ".ipynb", ""}:
            with path.open("rb") as stream:
                raw = stream.read(TEXT_BYTES)
            encoding = "utf-16" if raw.startswith((b"\xff\xfe", b"\xfe\xff")) else "utf-8-sig"
            text = raw.decode(encoding, "replace")
            if _garbled(text):
                return ContentEvidence("unreadable")
            if extension in {'.html', '.htm'}:
                parser = _HTMLText()
                parser.feed(text)
                text = ' '.join(parser.parts)
        else:
            return ContentEvidence("unsupported")
    except InterruptedError:
        raise
    except (OSError, ValueError, KeyError, RuntimeError, zipfile.BadZipFile,
            NotImplementedError, subprocess.SubprocessError):
        log.warning('Could not read file content: %s', path, exc_info=True)
        return ContentEvidence("unreadable")
    # Lines are kept: they separate fields and paragraphs for the model.
    text = '\n'.join(compact(line) for line in text.splitlines() if line.strip())[:TEXT_CHARS]
    return ContentEvidence(status, text) if text else ContentEvidence("no_text")
