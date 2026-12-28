"""Regression checks for the native planner. Run with python -m unittest release.test_scan."""
import os
import sys
from pathlib import Path
import tempfile
import unittest
from unittest.mock import Mock, patch

from pypdf import PdfWriter

from app import operations
from app.ai.llm_server import LLMServerError
from app.core import api


class Model:
    """Give any readable numbered document a clear name without starting an AI server."""
    available = True
    slots = 1
    model_cache_key = "scan-test"
    folder_role = "unit"
    folder_contents = "sorted"

    def __init__(self):
        self.seen = []

    def describe_folder(self, evidence, *_):
        root = "selected for organizing" in evidence.splitlines()[0]
        return {"what": "Files", "role": "collection" if root else self.folder_role, "kept": self.folder_contents}

    def describe_file(self, request, *_, picture=None):
        self.seen.append(request.splitlines()[0])
        return {"what": "Receipt", "things": [], "category": "", "name": "Receipt"}

    def discover_groups(self, *_):
        return []


class ScanTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(dir=Path.home())
        self.addCleanup(temporary.cleanup)
        self.addCleanup(api.close_caches)
        self.root = Path(temporary.name) / "files"
        self.root.mkdir()
        self.cache = self.root.parent / "cache.db"
        self.model = Model()

    def scan(self, progress=None, **options):
        return api.Planner(self.model, progress_cb=progress, cache_path=self.cache).scan(self.root, **options)

    def write(self, name, contents=b"data"):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(contents)
        return path

    def test_exclusions_protect_whole_folders(self):
        for name in ("active.crdownload", "active.FILEPART", "draft.tmp", "private.txt"):
            with self.subTest(name=name):
                paths = [self.write(f"{folder}/sub/{name}") for folder in ("App", "App copy")]
                inventory, plan = self.scan(exclude_patterns=["*.tmp", "App/sub/private.txt"])
                self.assertFalse(plan.actions)
                self.assertFalse(api.Planner(self.model).plan(inventory).actions)
                for path in paths:
                    path.unlink()

    def test_duplicate_folders_count_files(self):
        for folder in ("App", "App copy"):
            self.write(f"{folder}/one.txt")
            self.write(f"{folder}/two.txt")
        for role, count in (("unit", 0), ("collection", 2)):
            self.model.folder_role = role
            self.cache = self.cache.with_name(role + ".db")
            _, plan = self.scan()
            self.assertEqual([(a.type, a.src_rel) for a in plan.actions], [("trash", "App copy")])
            self.assertEqual(plan.excluded_count, count)

    @unittest.skipUnless(sys.platform == "linux", "requires the Linux file comparison helper")
    def test_large_pair_checks_the_middle_with_or_without_the_scanner(self):
        original, copy = self.root / "image.bin", self.root / "image copy.bin"
        size = 128 * 1024 * 1024 + 7
        for path in (original, copy):
            with path.open("wb") as stream:
                stream.truncate(size)
        for byte, expected in [(b"\0", {copy: original}), (b"x", {})]:
            with copy.open("r+b") as stream:
                stream.seek(size // 2)
                stream.write(byte)
            self.assertEqual(api.find_duplicates([original, copy]), expected)
            with patch.object(api, "__file__", str(self.root / "missing" / "api.so")):
                self.assertEqual(api.find_duplicates([original, copy]), expected)

    def test_invalid_cached_duplicate_groups_are_recomputed(self):
        files = [self.write(name).resolve() for name in ("Receipt1.txt", "Receipt2-copy.txt")]
        key = api.cache_key("equal-files-v1", [[str(path), api.identity(path.stat())] for path in files])
        cache = api.LocalCache(self.cache)
        original, copy = map(str, files)
        for invalid in ([[]], [[original]], [[original, original]], [[original, copy], [copy, original]],
                        [[original, "unknown.txt"]]):
            with self.subTest(groups=invalid):
                cache.put(key, invalid)
                _, plan = self.scan()
                self.assertEqual([(a.type, a.src_rel) for a in plan.actions], [("trash", files[1].name)])
                self.assertEqual(cache.get(key), [[original, copy]])

    def test_descriptions_use_series_or_nearby_names(self):
        for name in ("Alpha", "Lab1", "Lab2", "Lab3", "Lab4", "Notes"):
            self.write(name + ".txt", name.encode())
        self.model.name_series = Mock(return_value="")
        with patch.object(self.model, "describe_file", wraps=self.model.describe_file) as describe:
            self.scan()
        requests = [call.args[0] for call in describe.call_args_list]
        self.assertEqual(len(requests), 6)
        self.assertTrue(requests[0].endswith("Nearby files: Lab1.txt | Lab2.txt"))
        for request in requests[1:5]:
            self.assertTrue(request.endswith("One of a series of 4 files named Lab1.txt to Lab4.txt"))
            self.assertNotIn("Nearby files:", request)
        self.assertTrue(requests[5].endswith("Nearby files: Lab3.txt | Lab4.txt"))

    def test_files_in_a_duplicate_folder_are_not_described_or_renamed(self):
        self.model.folder_role = "collection"
        self.model.folder_contents = "dump"
        for folder in ("Loose", "Loose copy"):
            self.write(f"{folder}/5038.txt", b"Receipt")
        _, plan = self.scan()
        self.assertEqual(self.model.seen, ["File: 5038.txt"])
        self.assertEqual([(a.type, a.src_rel) for a in plan.actions],
                         [("trash", "Loose copy"), ("rename", "Loose/5038.txt")])
        self.assertEqual(plan.excluded_count, 0)
        self.assertFalse(plan.warnings)

    def test_only_verified_documents_are_cached(self):
        for name in ("blank.pdf", "locked.pdf"):
            writer = PdfWriter()
            writer.add_blank_page(300, 300)
            if name == "locked.pdf":
                writer.encrypt("test-password")
            writer.write(self.root / name)
        self.write("broken.pdf", b"%PDF-1.7")
        inventory = api.Scanner(self.root).scan()
        for hits in (0, 1):
            preparation = api.Preparation(cache_path=self.cache)
            rows = preparation.prepare(inventory)
            self.assertEqual([(row["name"], row["basis"]) for row in rows], [("blank.pdf", "scan")])
            self.assertEqual(preparation.cache_hits, hits)
        _, plan = self.scan()
        self.assertIn("password-protected", " ".join(plan.warnings))
        self.assertEqual(self.model.seen, ["File: blank.pdf"])

    def test_damaged_files_and_unfinished_downloads_stay(self):
        for name in ("5038.docx", "5039.zip", "5040.jpg", "5041.mp4", "photo.jpg", "copy.filepart"):
            self.write(name, b"broken photo" if name.endswith(".jpg") else name.encode())
        self.write("1223.txt", b"Receipt for May")
        _, plan = self.scan()
        self.assertEqual(self.model.seen, ["File: 1223.txt"])
        self.assertEqual([a.src_rel for a in plan.actions], ["1223.txt"])
        self.assertTrue(plan.warnings)
        self.model.seen.clear()
        self.write("Records/existing.txt")
        self.model.folder_role = "collection"
        self.cache = self.cache.with_name("watch.db")
        _, plan = self.scan(only_files={"5038.docx", "5040.jpg", "copy.filepart"}, existing_only=True)
        self.assertFalse(plan.actions)
        self.assertFalse(self.model.seen)
        self.assertTrue(plan.warnings)

    def test_failed_classification_reports_local_ai_error(self):
        self.model.describe_folder = Mock(side_effect=LLMServerError("private diagnostic"))
        with self.assertRaises(LLMServerError) as result:
            self.scan()
        message = operations.public_error(result.exception)
        self.assertIn("Local AI", message)
        self.assertNotIn("private", message)

    def test_failed_description_warns_without_moving(self):
        self.write("1223.txt")
        self.model.describe_file = Mock(side_effect=LLMServerError("unavailable"))
        _, plan = self.scan()
        self.assertFalse(plan.actions)
        self.assertIn("Local AI", " ".join(plan.warnings))

    @unittest.skipUnless(os.name == "posix" and os.geteuid() != 0, "requires POSIX permissions")
    def test_permissions_on_one_file_and_on_the_selected_folder(self):
        self.write("private.txt").chmod(0)
        _, plan = self.scan()
        self.assertTrue(plan.warnings)
        self.assertFalse(self.model.seen)
        self.addCleanup(self.root.chmod, 0o700)
        self.root.chmod(0)
        with self.assertRaises(PermissionError):
            self.scan()

    @unittest.skipUnless(os.name == "posix" and os.geteuid() != 0, "requires POSIX permissions")
    def test_unreadable_downloads_does_not_stop_a_home_scan(self):
        self.write("1223.txt", b"Receipt")
        downloads = self.write("Downloads/private.txt").parent
        self.addCleanup(downloads.chmod, 0o700)
        downloads.chmod(0)
        with patch.dict(os.environ, HOME=str(self.root), XDG_CONFIG_HOME=str(self.root.parent / "config")):
            inventory, plan = self.scan()
        self.assertEqual([a.src_rel for a in plan.actions], ["1223.txt"])
        self.assertIn("Downloads", inventory.protected_directories)
        self.assertNotIn("Downloads", inventory.authorization)
        self.assertGreater(inventory.error_count, 0)

    def test_new_download_during_preview_and_after_preview(self):
        self.write("1223.txt")

        def change(message):
            if message.startswith("Reading what"):
                self.write("download.part")

        inventory, plan = self.scan(change)
        self.assertEqual([a.src_rel for a in plan.actions], ["1223.txt"])
        self.assertEqual(inventory.authorization, plan.authorization)
        validator = api.Validator(self.root)
        self.assertFalse(validator.validate_plan(plan).rejected_actions)
        self.write("later.txt")
        self.assertTrue(validator.validate_plan(plan).rejected_actions)

    @unittest.skipUnless(os.name == "posix", "requires symlinks")
    def test_link_substitution_before_comparison_and_rendering(self):
        self.write("1223.txt")
        outside = self.root.parent / "outside"
        outside.write_bytes(b"private")
        for stage in ("Reading files… 2", "Reading what"):
            with self.subTest(stage=stage):
                self.cache = self.cache.with_name(stage + ".db")
                picture = self.write("picture.jpg")

                def replace(message, stage=stage, picture=picture):
                    if message.startswith(stage) and not picture.is_symlink():
                        picture.unlink()
                        picture.symlink_to(outside)

                _, plan = self.scan(replace)
                self.assertTrue(picture.is_symlink())
                self.assertEqual([a.src_rel for a in plan.actions], ["1223.txt"])
                self.assertTrue(plan.warnings)
                picture.unlink()
