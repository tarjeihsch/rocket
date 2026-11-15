from __future__ import annotations

import tempfile
import unittest
from collections.abc import Sequence
from pathlib import Path

from rocket.compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from rocket.core import AssetKind
from rocket.diagnostics import Diagnostic, Reason, Status, TaskRecord
from rocket.driver import Driver
from rocket.targets import DEFAULT_TARGET, TARGETS


class RecordingSink:
    def __init__(self) -> None:
        self.records: list[TaskRecord] = []
        self.diagnostics: list[Diagnostic] = []

    def task_started(self, source: str) -> None:
        pass

    def task_finished(self, record: TaskRecord) -> None:
        self.records.append(record)

    def diagnostic(self, diagnostic: Diagnostic) -> None:
        self.diagnostics.append(diagnostic)

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None:
        pass

    def by_source(self) -> dict[str, TaskRecord]:
        return {record.source: record for record in self.records}


class ScriptFixtureCompiler(AssetCompiler):
    version = 1
    patterns = (".script.src",)
    companions = (".inc",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        header = context.read(task.source.with_name("Header.inc")).decode("utf-8")
        body = context.read(task.source).decode("utf-8")

        context.begin(self.outputs(task)[0]).write_script(task.stem, header + body)


class LinkFixtureCompiler(AssetCompiler):
    version = 1
    patterns = (".link.src",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"Links/{task.stem}.script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        target = context.read(task.source).decode("utf-8").strip()
        builder = context.begin(self.outputs(task)[0])

        builder.reference(target, AssetKind.SCRIPT)
        builder.write_script(task.stem, "-- links")


class CopyFixtureCompiler(AssetCompiler):
    version = 1
    patterns = (".copy.src",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        context.begin(self.outputs(task)[0]).write_script(task.stem, "-- copy")


class DriverTest(unittest.TestCase):
    def setUp(self) -> None:
        temporary = tempfile.TemporaryDirectory(ignore_cleanup_errors=True)
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        self.source = root / "Source"
        self.output = root / "Output"
        self.cache = root / "Cache"

        self.source.mkdir()
        (self.source / "Header.inc").write_text("-- header\n")
        (self.source / "Alpha.script.src").write_text("print('alpha')\n")
        (self.source / "Beta.link.src").write_text("Alpha.script\n")

    def cook(self, force: bool = False) -> tuple[bool, RecordingSink]:
        sink = RecordingSink()
        driver = Driver(self.source, self.output, self.cache, TARGETS[DEFAULT_TARGET], [sink], 2)

        return driver.cook(force), sink

    def test_first_cook_compiles_both(self) -> None:
        ok, sink = self.cook()

        self.assertTrue(ok)
        self.assertEqual(
            {source: record.status for source, record in sink.by_source().items()},
            {"Alpha.script.src": Status.COOKED, "Beta.link.src": Status.COOKED},
        )
        self.assertTrue((self.output / "Alpha.script").is_file())
        self.assertTrue((self.output / "Links" / "Beta.script").is_file())
        self.assertTrue((self.output / "Assets.manifest").is_file())

    def test_second_cook_compiles_nothing(self) -> None:
        self.cook()
        ok, sink = self.cook()

        self.assertTrue(ok)
        self.assertEqual({record.status for record in sink.records}, {Status.UP_TO_DATE})
        self.assertEqual(len(sink.records), 2)

    def test_force_recompiles_everything(self) -> None:
        self.cook()
        ok, sink = self.cook(force=True)

        self.assertTrue(ok)
        self.assertEqual({record.reason for record in sink.records}, {Reason.FORCED})
        self.assertEqual({record.status for record in sink.records}, {Status.UNCHANGED})

    def test_changed_dependency_recompiles_one_task(self) -> None:
        self.cook()
        (self.source / "Header.inc").write_text("-- header, changed\n")
        ok, sink = self.cook()
        records = sink.by_source()

        self.assertTrue(ok)
        self.assertEqual(records["Alpha.script.src"].reason, Reason.DEPENDENCY_CHANGED)
        self.assertEqual(records["Alpha.script.src"].status, Status.COOKED)
        self.assertTrue(records["Alpha.script.src"].detail.endswith("Header.inc"))
        self.assertEqual(records["Beta.link.src"].status, Status.UP_TO_DATE)

    def test_deleted_source_removes_output_and_fails_referrer(self) -> None:
        self.cook()
        (self.source / "Alpha.script.src").unlink()
        ok, sink = self.cook()
        beta = sink.by_source()["Beta.link.src"]

        self.assertFalse(ok)
        self.assertFalse((self.output / "Alpha.script").exists())
        self.assertEqual(beta.status, Status.FAILED)
        self.assertEqual(beta.reason, Reason.REFERENCE_CHANGED)
        self.assertIn("CK1001", [diagnostic.code for diagnostic in beta.diagnostics])

    def test_duplicate_outputs(self) -> None:
        (self.source / "Alpha.copy.src").write_text("")
        ok, sink = self.cook()

        self.assertFalse(ok)
        self.assertEqual([diagnostic.code for diagnostic in sink.diagnostics].count("CK5001"), 2)
        self.assertFalse((self.output / "Alpha.script").exists())
        self.assertFalse((self.output / "Assets.manifest").exists())

    def test_planning_error_keeps_cooked_outputs(self) -> None:
        self.cook()
        (self.source / "Alpha.copy.src").write_text("")
        ok, _ = self.cook()

        self.assertFalse(ok)
        self.assertTrue((self.output / "Alpha.script").exists())
        self.assertTrue((self.output / "Assets.manifest").exists())

    def test_unknown_files_warn(self) -> None:
        (self.source / "Notes.txt").write_text("")
        ok, sink = self.cook()

        self.assertTrue(ok)
        self.assertEqual([diagnostic.code for diagnostic in sink.diagnostics], ["CK2002"])
