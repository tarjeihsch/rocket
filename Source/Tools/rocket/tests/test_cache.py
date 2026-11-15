from __future__ import annotations

import json
import os
import tempfile
import unittest
from dataclasses import replace
from pathlib import Path

from rocket.cache import CacheKey, CacheRecord, CompilationCache, explain
from rocket.diagnostics import Diagnostic, OutputRecord, Reason, Severity, SourceLocation

KEY = CacheKey(
    source="source",
    dependencies={"a": "1", "b": "2"},
    settings="settings",
    compiler="Compiler:1",
    formats={"Bitmap": 3},
    tools={"texconv": "digest"},
    target="Windows-Vulkan-Development",
)


class ExplainTest(unittest.TestCase):
    def test_equal(self) -> None:
        self.assertIsNone(explain(KEY, replace(KEY)))

    def test_new(self) -> None:
        self.assertEqual(explain(None, KEY), (Reason.NEW, ""))

    def test_each_reason(self) -> None:
        cases = [
            (replace(KEY, target="Windows-Vulkan-Shipping"), Reason.TARGET_CHANGED),
            (replace(KEY, compiler="Compiler:2"), Reason.COMPILER_CHANGED),
            (replace(KEY, formats={"Bitmap": 4}), Reason.FORMAT_CHANGED),
            (replace(KEY, tools={"texconv": "other"}), Reason.TOOL_CHANGED),
            (replace(KEY, settings="other"), Reason.SETTINGS_CHANGED),
            (replace(KEY, source="other"), Reason.SOURCE_CHANGED),
            (replace(KEY, dependencies={"a": "1", "b": "3"}), Reason.DEPENDENCY_CHANGED),
        ]

        for new, reason in cases:
            with self.subTest(reason=reason):
                self.assertEqual(explain(KEY, new)[0], reason)

    def test_first_difference_wins(self) -> None:
        new = replace(KEY, target="other", compiler="other", source="other")

        self.assertEqual(explain(KEY, new)[0], Reason.TARGET_CHANGED)

    def test_dependency_detail(self) -> None:
        self.assertEqual(explain(KEY, replace(KEY, dependencies={"a": "1", "b": "3"})), (Reason.DEPENDENCY_CHANGED, "b"))
        self.assertEqual(explain(KEY, replace(KEY, dependencies={"a": "1", "b": "2", "c": ""})), (Reason.DEPENDENCY_CHANGED, "c"))
        self.assertEqual(explain(KEY, replace(KEY, dependencies={"b": "2"})), (Reason.DEPENDENCY_CHANGED, "a"))


class CompilationCacheTest(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temporary.cleanup)
        self.directory = Path(temporary.name) / "Cache"
        self.file = Path(temporary.name) / "data.txt"

    def test_missing_file_has_empty_digest(self) -> None:
        self.assertEqual(CompilationCache(self.directory).digest(self.file), "")

    def test_digest_memo_survives_save_and_load(self) -> None:
        self.file.write_text("aaaa")
        status = self.file.stat()

        cache = CompilationCache(self.directory)
        digest = cache.digest(self.file)
        cache.save()

        self.file.write_text("bbbb")
        os.utime(self.file, ns=(status.st_atime_ns, status.st_mtime_ns))

        self.assertEqual(CompilationCache(self.directory).digest(self.file), digest)

        os.utime(self.file, ns=(status.st_atime_ns, status.st_mtime_ns + 1_000_000_000))

        self.assertNotEqual(CompilationCache(self.directory).digest(self.file), digest)

    def test_records_survive_save_and_load(self) -> None:
        record = CacheRecord(
            KEY,
            (OutputRecord("A.script", 7, 12, "digest"),),
            ("B.script",),
            (Diagnostic(Severity.WARNING, "CK2020", "message", SourceLocation(Path("file.json"), 3, 4)),),
        )

        cache = CompilationCache(self.directory)
        cache.put("A.script.src", record)
        cache.put("B.script.src", record)
        cache.remove("B.script.src")
        cache.save()

        loaded = CompilationCache(self.directory)

        self.assertEqual(loaded.get("A.script.src"), record)
        self.assertIsNone(loaded.get("B.script.src"))
        self.assertEqual(list(loaded.sources()), ["A.script.src"])
        self.assertEqual(loaded.warnings, [])

    def test_corrupt_files_read_as_empty(self) -> None:
        self.directory.mkdir(parents=True)
        (self.directory / "Cache.json").write_text("{ not json")
        (self.directory / "Digests.json").write_text(json.dumps({"path": "not a list entry"}))

        cache = CompilationCache(self.directory)

        self.assertEqual(list(cache.sources()), [])
        self.assertEqual(len(cache.warnings), 2)
