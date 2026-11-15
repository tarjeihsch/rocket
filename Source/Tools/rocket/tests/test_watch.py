from __future__ import annotations

import tempfile
import unittest
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from rocket.compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from rocket.core import AssetKind
from rocket.diagnostics import Reason, Status
from rocket.driver import Driver
from rocket.targets import DEFAULT_TARGET, TARGETS
from rocket.tests.test_driver import RecordingSink

RULES = '{"rules": [{"match": "SetA.set.src", "watch": {"prefix": "%s"}}]}'


@dataclass(frozen=True, slots=True)
class WatchSettings:
    prefix: str = ""


class WatchSettingsCompiler(AssetCompiler):
    version = 1
    patterns = (".set.src",)
    section = "watch"

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        settings = context.settings(WatchSettings())
        body = context.read(task.source).decode("utf-8")

        context.begin(self.outputs(task)[0]).write_script(task.stem, settings.prefix + body)


class WatchPairCompiler(AssetCompiler):
    version = 1
    patterns = (".pair.src",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.script", AssetKind.SCRIPT), Output(f"{task.stem}.Fixed.script", AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        variable, fixed = self.outputs(task)

        context.begin(variable).write_script(task.stem, context.read(task.source).decode("utf-8"))
        context.begin(fixed).write_script(f"{task.stem}.Fixed", "-- fixed")


class WatchTest(unittest.TestCase):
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
        (self.source / "SetA.set.src").write_text("-- a\n")
        (self.source / "SetB.set.src").write_text("-- b\n")
        (self.source / "Pair.pair.src").write_text("-- pair\n")
        (self.source / "AssetRules.json").write_text(RULES % "one ")

    def start(self) -> tuple[Driver, RecordingSink]:
        sink = RecordingSink()
        driver = Driver(self.source, self.output, self.cache, TARGETS[DEFAULT_TARGET], [sink], 2)

        self.assertTrue(driver.cook())

        sink.records.clear()
        sink.diagnostics.clear()

        return driver, sink

    def manifest(self) -> bytes:
        return (self.output / "Assets.manifest").read_bytes()

    def test_changed_source_recooks_only_that_task(self) -> None:
        driver, sink = self.start()
        manifest = self.manifest()

        (self.source / "Alpha.script.src").write_text("print('alpha, edited')\n")

        self.assertTrue(driver.update({self.source / "Alpha.script.src"}, set()))
        self.assertEqual({record.source: (record.status, record.reason) for record in sink.records}, {"Alpha.script.src": (Status.COOKED, Reason.SOURCE_CHANGED)})
        self.assertNotEqual(self.manifest(), manifest)

    def test_changed_dependency_recooks_its_tasks(self) -> None:
        driver, sink = self.start()

        (self.source / "Header.inc").write_text("-- header, changed\n")

        self.assertTrue(driver.update({self.source / "Header.inc"}, set()))
        self.assertEqual(sorted(sink.by_source()), ["Alpha.script.src"])
        self.assertEqual(sink.by_source()["Alpha.script.src"].reason, Reason.DEPENDENCY_CHANGED)
        self.assertEqual(sink.by_source()["Alpha.script.src"].detail, "Header.inc")

    def test_changed_rules_recook_the_tasks_whose_settings_changed(self) -> None:
        driver, sink = self.start()

        (self.source / "AssetRules.json").write_text(RULES % "two ")

        self.assertTrue(driver.update({self.source / "AssetRules.json"}, set()))
        self.assertEqual({record.source: record.reason for record in sink.records}, {"SetA.set.src": Reason.SETTINGS_CHANGED})

    def test_new_source_becomes_a_task(self) -> None:
        driver, sink = self.start()
        manifest = self.manifest()

        (self.source / "Gamma.script.src").write_text("print('gamma')\n")

        self.assertTrue(driver.update({self.source / "Gamma.script.src"}, set()))
        self.assertEqual({record.source: (record.status, record.reason) for record in sink.records}, {"Gamma.script.src": (Status.COOKED, Reason.NEW)})
        self.assertTrue((self.output / "Gamma.script").is_file())
        self.assertNotEqual(self.manifest(), manifest)

    def test_removed_source_drops_its_outputs_and_fails_its_referrer(self) -> None:
        driver, sink = self.start()

        (self.source / "Alpha.script.src").unlink()

        self.assertFalse(driver.update(set(), {self.source / "Alpha.script.src"}))
        self.assertFalse((self.output / "Alpha.script").exists())
        self.assertEqual(sorted(sink.by_source()), ["Beta.link.src"])
        self.assertEqual(sink.by_source()["Beta.link.src"].status, Status.FAILED)
        self.assertEqual(sink.by_source()["Beta.link.src"].reason, Reason.REFERENCE_CHANGED)
        self.assertIn("CK1001", [diagnostic.code for diagnostic in sink.by_source()["Beta.link.src"].diagnostics])

    def test_other_files_change_nothing(self) -> None:
        driver, sink = self.start()
        manifest = self.manifest()

        (self.source / "Notes.txt").write_text("notes\n")

        self.assertTrue(driver.update({self.source / "Notes.txt"}, set()))
        self.assertEqual(sink.records, [])
        self.assertEqual(sink.diagnostics, [])
        self.assertEqual(self.manifest(), manifest)

    def test_source_saved_without_edits_compiles_nothing(self) -> None:
        driver, sink = self.start()
        manifest = self.manifest()

        (self.source / "Alpha.script.src").write_text("print('alpha')\n")

        self.assertTrue(driver.update({self.source / "Alpha.script.src"}, set()))
        self.assertEqual(sink.records, [])
        self.assertEqual(self.manifest(), manifest)

    def test_output_with_the_same_bytes_is_not_rewritten(self) -> None:
        driver, sink = self.start()
        fixed = self.output / "Pair.Fixed.script"
        variable = self.output / "Pair.script"
        fixed_time = fixed.stat().st_mtime_ns
        variable_bytes = variable.read_bytes()

        (self.source / "Pair.pair.src").write_text("-- pair, edited\n")

        self.assertTrue(driver.update({self.source / "Pair.pair.src"}, set()))
        self.assertEqual(sink.by_source()["Pair.pair.src"].status, Status.COOKED)
        self.assertEqual(fixed.stat().st_mtime_ns, fixed_time)
        self.assertNotEqual(variable.read_bytes(), variable_bytes)

    def test_failed_task_keeps_its_old_outputs(self) -> None:
        driver, sink = self.start()
        linked = self.output / "Links" / "Beta.script"
        linked_bytes = linked.read_bytes()

        (self.source / "Beta.link.src").write_text("Missing.script\n")

        self.assertFalse(driver.update({self.source / "Beta.link.src"}, set()))
        self.assertEqual(sink.by_source()["Beta.link.src"].status, Status.FAILED)
        self.assertIn("CK1001", [diagnostic.code for diagnostic in sink.by_source()["Beta.link.src"].diagnostics])
        self.assertEqual(linked.read_bytes(), linked_bytes)

    def test_failed_task_is_retried_when_its_reference_appears(self) -> None:
        driver, sink = self.start()

        (self.source / "Beta.link.src").write_text("Missing.script\n")
        driver.update({self.source / "Beta.link.src"}, set())
        sink.records.clear()

        (self.source / "Missing.script.src").write_text("print('missing')\n")

        self.assertTrue(driver.update({self.source / "Missing.script.src"}, set()))
        self.assertEqual({record.source: record.status for record in sink.records}, {"Missing.script.src": Status.COOKED, "Beta.link.src": Status.COOKED})
