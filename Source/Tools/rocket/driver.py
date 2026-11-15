from __future__ import annotations

import argparse
import os
import time
from collections import defaultdict
from collections.abc import Collection, Iterator, Mapping, Sequence
from concurrent.futures import ThreadPoolExecutor, as_completed
from dataclasses import dataclass, replace
from pathlib import Path, PurePosixPath

from . import assets
from ._native import NativeError
from .cache import CacheKey, CacheRecord, CompilationCache, explain, lock
from .channel import ChannelSink
from .compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from .core import AssetKind, DirectoryWatch, SaveResult, cooked_path
from .diagnostics import CompilationError, Diagnostic, Reason, Severity, Sink, SourceLocation, Status, TaskRecord, TerminalSink
from .report import ReportSink
from .schema import Schema, load_schema
from .settings import RULES_FILE, load_rules
from .targets import DEFAULT_TARGET, TARGETS, Target
from .tool import Tool

REPORT_FILE = "CookReport.json"
MANIFEST_FILE = "Assets.manifest"
_IGNORED_SUFFIXES = ("~", ".tmp", ".swp", ".bak")
_POLL_SECONDS = 0.05
_SETTLE_SECONDS = 0.1


def _ignored_name(name: str) -> bool:
    return name.startswith(".") or name == RULES_FILE or name.endswith(_IGNORED_SUFFIXES)


@dataclass(frozen=True, slots=True)
class Plan:
    tasks: Mapping[str, tuple[AssetCompiler, CompilationTask]]
    outputs: Mapping[str, tuple[AssetKind, str]]


@dataclass(frozen=True, slots=True)
class _Candidate:
    compiler: AssetCompiler
    task: CompilationTask
    outputs: tuple[Output, ...]


@dataclass(frozen=True, slots=True)
class _Job:
    compiler: AssetCompiler
    task: CompilationTask
    outputs: tuple[Output, ...]
    key: CacheKey
    reason: Reason
    detail: str


class Driver:
    def __init__(
        self,
        source: Path,
        output: Path,
        cache: Path,
        target: Target,
        sinks: Sequence[Sink],
        jobs: int,
        only: type[AssetCompiler] | None = None,
        schema: Path | None = None,
    ) -> None:
        self.source = source.resolve()
        self.output = output.resolve()
        self.cache_directory = cache.resolve()
        self.target = target
        self.sinks = sinks
        self.jobs = jobs
        self.only = only
        self.schema_path = schema.resolve() if schema is not None else None
        self.schema: Schema | None = load_schema(self.schema_path) if self.schema_path is not None else None
        self.rules = load_rules(self.source)
        self.compilers = tuple(
            tool_class()
            for _, tool_class in sorted(Tool.registry.items())
            if issubclass(tool_class, AssetCompiler)
        )
        self._errors = 0
        self._current: Plan | None = None
        self._candidates: dict[str, _Candidate] = {}
        self._failures: dict[str, tuple[Diagnostic, ...]] = {}
        self._failed: dict[str, Mapping[str, str]] = {}

    def plan(self) -> Plan:
        plan, diagnostics = self._plan()

        for diagnostic in diagnostics:
            self._emit(diagnostic)

        return plan

    def cook(self, force: bool = False) -> bool:
        started = time.perf_counter()
        self._errors = 0

        with lock(self.cache_directory):
            cache = CompilationCache(self.cache_directory)
            plan, diagnostics = self._plan()
            diagnostics = [*cache.warnings, *diagnostics]
            valid = not any(diagnostic.severity is Severity.ERROR for diagnostic in diagnostics)

            if valid:
                diagnostics += self._remove_orphans(plan)

            for diagnostic in diagnostics:
                self._emit(diagnostic)

            for source in cache.sources():
                if source not in plan.tasks:
                    cache.remove(source)

            records = self._cook_tasks(plan, cache, force)

            if valid:
                self._write_registry(plan)

            cache.save()

            for sink in self.sinks:
                sink.session_finished(records, time.perf_counter() - started)

        return self._errors == 0 and all(record.status is not Status.FAILED for record in records)

    def explain(self, source: str) -> bool:
        source = self._relative(source)

        with lock(self.cache_directory):
            cache = CompilationCache(self.cache_directory)
            plan, diagnostics = self._plan()

            for diagnostic in (*cache.warnings, *diagnostics):
                self._emit(diagnostic)

            entry = plan.tasks.get(source)

            if entry is None:
                self._emit(Diagnostic(Severity.ERROR, "CK2002", f"{source} is not a source file of this plan", SourceLocation(self.source / source)))

                return False

            compiler, task = entry
            outputs = tuple(self._declared(plan)[source])
            previous = cache.get(source)

            try:
                key = self._key(compiler, task, outputs, previous, cache)
            except CompilationError as exception:
                for diagnostic in exception.diagnostics:
                    self._emit(diagnostic)

                return False

            lines = [source]

            if previous is None:
                lines.append("not cached")
            else:
                stored = previous.key
                lines += [f"  source      {stored.source}", f"  settings    {stored.settings}", f"  compiler    {stored.compiler}", f"  target      {stored.target}"]
                lines += [f"  format      {name} {version}" for name, version in stored.formats.items()]
                lines += [f"  tool        {name} {digest}" for name, digest in stored.tools.items()]
                lines += [f"  dependency  {path} {digest}" for path, digest in stored.dependencies.items()]

            stale = self._stale(previous, key, plan, False)

            if stale is None:
                lines.append("up to date")
            else:
                lines.append(f"would cook: {stale[0].name.lower().replace('_', ' ')} {stale[1]}".rstrip())

            for line in lines:
                self._emit(Diagnostic(Severity.INFO, "", line))

        return True

    def update(self, changed: Collection[Path], removed: Collection[Path]) -> bool:
        started = time.perf_counter()
        self._errors = 0
        previous = self._current if self._current is not None else self._plan()[0]

        with lock(self.cache_directory):
            cache = CompilationCache(self.cache_directory)
            diagnostics: list[Diagnostic] = list(cache.warnings)
            relatives = sorted({relative for path in (*changed, *removed) if (relative := self._inside(path)) is not None})
            rules_changed = False

            if RULES_FILE in relatives:
                rule_diagnostics = self._reload_rules()
                diagnostics += rule_diagnostics
                rules_changed = not rule_diagnostics

            affected: set[str] = set()

            for relative in relatives:
                diagnostics += self._reconsider(relative, affected)

            plan, claims = self._assemble(self._candidates)
            diagnostics += claims
            self._current = plan

            changed_outputs = set(plan.outputs.keys() ^ previous.outputs.keys())
            gone = set(previous.outputs.keys() - plan.outputs.keys())
            failures = (diagnostic for failure in self._failures.values() for diagnostic in failure)
            valid = not any(diagnostic.severity is Severity.ERROR for diagnostic in (*diagnostics, *failures))

            if valid and gone:
                diagnostics += self._remove_orphans(plan)

            for diagnostic in diagnostics:
                self._emit(diagnostic)

            for source in cache.sources():
                if source not in plan.tasks:
                    cache.remove(source)

            if rules_changed:
                affected.update(plan.tasks)

            dependents = {self._normal(self.source / relative) for relative in relatives}

            for source in plan.tasks:
                record = cache.get(source)
                recorded = record.key.dependencies if record is not None else self._failed.get(source)

                if recorded is None:
                    continue

                if not dependents.isdisjoint(map(self._normal, recorded)):
                    affected.add(source)
                elif changed_outputs and (record is None or not changed_outputs.isdisjoint(record.references)):
                    affected.add(source)

            records = self._cook_tasks(plan, cache, False, affected)

            if valid and (changed_outputs or any(record.status is Status.COOKED for record in records)):
                self._write_registry(plan)

            cache.save()

            if records:
                for sink in self.sinks:
                    sink.session_finished(records, time.perf_counter() - started)

        return self._errors == 0 and all(record.status is not Status.FAILED for record in records)

    def watch(self, force: bool = False) -> None:
        changed: set[Path] = set()
        removed: set[Path] = set()
        watcher = DirectoryWatch(self.source)
        self.cook(force)
        last_event = time.monotonic()

        try:
            while True:
                time.sleep(_POLL_SECONDS)
                created, deleted = watcher.poll()

                for relative in created:
                    removed.discard(self.source / relative)
                    changed.add(self.source / relative)

                for relative in deleted:
                    changed.discard(self.source / relative)
                    removed.add(self.source / relative)

                if created or deleted:
                    last_event = time.monotonic()
                elif (changed or removed) and time.monotonic() - last_event >= _SETTLE_SECONDS:
                    self.update(changed, removed)
                    changed.clear()
                    removed.clear()
        except KeyboardInterrupt:
            pass
        finally:
            watcher.close()

    def _emit(self, diagnostic: Diagnostic) -> None:
        if diagnostic.severity is Severity.ERROR:
            self._errors += 1

        for sink in self.sinks:
            sink.diagnostic(diagnostic)

    def _forward(self, record: TaskRecord) -> TaskRecord:
        for sink in self.sinks:
            sink.task_finished(record)

        return record

    def _relative(self, value: str) -> str:
        path = Path(value)

        if path.is_absolute():
            try:
                return path.resolve().relative_to(self.source).as_posix()
            except ValueError:
                return value

        return path.as_posix()

    def _discover(self) -> Iterator[Path]:
        for directory, directories, names in os.walk(self.source):
            directories[:] = sorted(name for name in directories if not name.startswith("."))

            for name in sorted(names):
                if _ignored_name(name):
                    continue

                yield Path(directory, name)

    def _match(self, name: str) -> tuple[AssetCompiler, str] | None:
        lowered = name.lower()
        best: tuple[AssetCompiler, str] | None = None

        for compiler in self.compilers:
            for pattern in compiler.patterns:
                if lowered.endswith(pattern.lower()) and (best is None or len(pattern) > len(best[1])):
                    best = (compiler, pattern)

        return best

    def _is_companion(self, name: str) -> bool:
        lowered = name.lower()

        return any(lowered.endswith(suffix.lower()) for compiler in self.compilers for suffix in compiler.companions)

    def _inside(self, path: Path) -> str | None:
        try:
            return path.resolve().relative_to(self.source).as_posix()
        except ValueError:
            return None

    @staticmethod
    def _normal(path: str | Path) -> str:
        return os.path.normcase(os.path.normpath(str(path)))

    def _skipped(self, relative: str) -> bool:
        *folders, name = relative.split("/")

        return any(folder.startswith(".") for folder in folders) or _ignored_name(name)

    def _reload_rules(self) -> list[Diagnostic]:
        try:
            rules = load_rules(self.source)
            rules.check_sections({compiler.section for compiler in self.compilers if compiler.section})
        except CompilationError as exception:
            return list(exception.diagnostics)

        self.rules = rules

        return []

    def _prepare(self, path: Path, found: tuple[AssetCompiler, str]) -> tuple[_Candidate | None, tuple[Diagnostic, ...]]:
        compiler, pattern = found
        relative = PurePosixPath(path.relative_to(self.source).as_posix())
        task = CompilationTask(path, relative, relative.as_posix()[:-len(pattern)])

        try:
            return _Candidate(compiler, task, tuple(compiler.outputs(task))), ()
        except CompilationError as exception:
            return None, exception.diagnostics
        except Exception as exception:
            return None, (Diagnostic(Severity.ERROR, "CK9001", f"{type(exception).__name__}: {exception}", SourceLocation(path)),)

    def _reconsider(self, relative: str, affected: set[str]) -> list[Diagnostic]:
        path = self.source / relative
        folder = relative + "/"

        self._failures.pop(relative, None)

        if not path.exists():
            for table in (self._candidates, self._failures):
                for source in [source for source in table if source == relative or source.startswith(folder)]:
                    del table[source]

            return []

        found = self._match(path.name) if path.is_file() and not self._skipped(relative) else None

        if found is None:
            if path.is_file():
                self._candidates.pop(relative, None)

            return []

        candidate, failure = self._prepare(path, found)

        if candidate is None:
            self._candidates.pop(relative, None)
            self._failures[relative] = failure

            return list(failure)

        self._candidates[relative] = candidate
        affected.add(relative)

        return []

    def _plan(self) -> tuple[Plan, list[Diagnostic]]:
        diagnostics: list[Diagnostic] = []
        candidates: dict[str, _Candidate] = {}
        failures: dict[str, tuple[Diagnostic, ...]] = {}

        if not self.source.is_dir():
            diagnostics.append(Diagnostic(Severity.ERROR, "CK2003", "the source directory does not exist", SourceLocation(self.source)))

        try:
            self.rules.check_sections({compiler.section for compiler in self.compilers if compiler.section})
        except CompilationError as exception:
            diagnostics.extend(exception.diagnostics)

        for path in self._discover():
            found = self._match(path.name)

            if found is None:
                if not self._is_companion(path.name):
                    diagnostics.append(Diagnostic(Severity.WARNING, "CK2002", "no compiler handles this file", SourceLocation(path)))

                continue

            candidate, failure = self._prepare(path, found)
            relative = path.relative_to(self.source).as_posix()

            if candidate is None:
                failures[relative] = failure
                diagnostics.extend(failure)
            else:
                candidates[relative] = candidate

        self._candidates = candidates
        self._failures = failures

        plan, claims = self._assemble(candidates)
        self._current = plan

        return plan, [*diagnostics, *claims]

    def _assemble(self, candidates: Mapping[str, _Candidate]) -> tuple[Plan, list[Diagnostic]]:
        diagnostics: list[Diagnostic] = []
        claims: dict[str, list[str]] = defaultdict(list)

        for source, candidate in candidates.items():
            for output in candidate.outputs:
                claims[output.path].append(source)

        excluded: set[str] = set()

        for path, sources in claims.items():
            if len(sources) > 1:
                excluded.update(sources)

                for source in sorted(set(sources)):
                    diagnostics.append(Diagnostic(Severity.ERROR, "CK5001", f"{path} is cooked by {', '.join(sorted(set(sources)))}", SourceLocation(candidates[source].task.source)))

        tasks = {source: (candidate.compiler, candidate.task) for source, candidate in candidates.items() if source not in excluded}
        index = {
            output.path: (output.kind, source)
            for source, candidate in candidates.items()
            if source not in excluded
            for output in candidate.outputs
        }

        return Plan(tasks, index), diagnostics

    def _declared(self, plan: Plan) -> dict[str, list[Output]]:
        declared: dict[str, list[Output]] = defaultdict(list)

        for path, (kind, source) in plan.outputs.items():
            declared[source].append(Output(path, kind))

        return declared

    def _remove_orphans(self, plan: Plan) -> list[Diagnostic]:
        diagnostics: list[Diagnostic] = []

        if not self.output.is_dir():
            return diagnostics

        for directory, _, names in os.walk(self.output, topdown=False):
            for name in names:
                path = Path(directory, name)
                relative = cooked_path(path.relative_to(self.output).as_posix())

                if AssetKind.of(relative) is None or relative in plan.outputs:
                    continue

                try:
                    path.unlink()
                except OSError as exception:
                    diagnostics.append(Diagnostic(Severity.WARNING, "CK9001", f"cannot delete the orphan: {exception}", SourceLocation(path)))

            folder = Path(directory)

            if folder != self.output and not any(folder.iterdir()):
                folder.rmdir()

        return diagnostics

    def _key(self, compiler: AssetCompiler, task: CompilationTask, outputs: Sequence[Output], previous: CacheRecord | None, cache: CompilationCache) -> CacheKey:
        recorded = previous.key.dependencies if previous is not None else {}

        return CacheKey(
            source=cache.digest(task.source),
            dependencies={path: cache.digest(Path(path)) for path in recorded},
            settings=self.rules.fingerprint(task.relative, compiler.section),
            compiler=f"{compiler.name}:{compiler.version}",
            formats={output.kind.type_name: output.kind.version for output in outputs},
            tools={name: compiler.find_tool(name).digest for name in compiler.tools},
            target=self.target.name,
        )

    def _stale(self, previous: CacheRecord | None, key: CacheKey, plan: Plan, force: bool) -> tuple[Reason, str] | None:
        if force:
            return Reason.FORCED, ""

        reason = explain(previous.key if previous is not None else None, key)

        if reason is not None and reason[0] is Reason.DEPENDENCY_CHANGED:
            return reason[0], self._relative(reason[1])

        if reason is not None or previous is None:
            return reason

        for output in previous.outputs:
            try:
                size = (self.output / output.path).stat().st_size
            except OSError:
                size = -1

            if size != output.size:
                return Reason.OUTPUT_MISSING, output.path

        for reference in previous.references:
            entry = plan.outputs.get(reference)

            if entry is None or entry[0] is not AssetKind.of(reference):
                return Reason.REFERENCE_CHANGED, reference

        return None

    def _cook_tasks(self, plan: Plan, cache: CompilationCache, force: bool, affected: Collection[str] | None = None) -> list[TaskRecord]:
        declared = self._declared(plan)
        records: list[TaskRecord] = []
        jobs: list[_Job] = []

        self._failed = {source: dependencies for source, dependencies in self._failed.items() if source in plan.tasks}

        for source, (compiler, task) in plan.tasks.items():
            if self.only is not None and not isinstance(compiler, self.only):
                continue

            if affected is not None and source not in affected:
                continue

            outputs = tuple(declared[source])
            previous = cache.get(source)

            try:
                key = self._key(compiler, task, outputs, previous, cache)
            except CompilationError as exception:
                cache.remove(source)
                self._failed[source] = {}
                records.append(self._forward(TaskRecord(source, compiler.name, Status.FAILED, Reason.TOOL_CHANGED, "", 0.0, 0.0, (), exception.diagnostics)))

                continue

            stale = self._stale(previous, key, plan, force)

            if stale is not None:
                jobs.append(_Job(compiler, task, outputs, key, *stale))
            elif previous is not None and affected is None:
                records.append(self._forward(TaskRecord(source, compiler.name, Status.UP_TO_DATE, None, "", 0.0, 0.0, previous.outputs, previous.diagnostics, previous.references)))

        with ThreadPoolExecutor(max_workers=max(1, self.jobs)) as pool:
            futures = []

            for job in jobs:
                for sink in self.sinks:
                    sink.task_started(job.task.relative.as_posix())

                futures.append(pool.submit(self._compile, job, plan, cache))

            for future in as_completed(futures):
                record, cache_record, dependencies = future.result()

                if cache_record is None:
                    cache.remove(record.source)
                    self._failed[record.source] = dependencies
                else:
                    cache.put(record.source, cache_record)
                    self._failed.pop(record.source, None)

                records.append(self._forward(record))

        return records

    def _compile(self, job: _Job, plan: Plan, cache: CompilationCache) -> tuple[TaskRecord, CacheRecord | None, Mapping[str, str]]:
        started = time.perf_counter()
        context = CompilationContext(job.task, self.target, self.rules, cache, self.output, plan.outputs, job.compiler, job.outputs, self.schema, self.schema_path)
        location = SourceLocation(job.task.source)
        failure: tuple[Diagnostic, ...] | None = None

        try:
            job.compiler.compile(job.task, context)
            missing = [output.path for output in job.outputs if output.path not in context.records]

            if missing:
                raise CompilationError(Diagnostic(Severity.ERROR, "CK9001", f"{job.compiler.name} did not write {', '.join(missing)}", location))
        except CompilationError as exception:
            failure = exception.diagnostics
        except Exception as exception:
            failure = (Diagnostic(Severity.ERROR, "CK9001", f"{type(exception).__name__}: {exception}", location),)

        diagnostics = (*context.diagnostics, *(failure or ()))
        duration = time.perf_counter() - started
        source = job.task.relative.as_posix()

        if failure is not None:
            return TaskRecord(source, job.compiler.name, Status.FAILED, job.reason, job.detail, duration, context.tool_duration, (), diagnostics), None, context.dependencies

        outputs = tuple(context.records[output.path] for output in job.outputs)
        references = tuple(sorted(context.references))
        unchanged = bool(outputs) and all(context.results[output.path] is SaveResult.UNCHANGED for output in job.outputs)
        status = Status.UNCHANGED if unchanged else Status.COOKED
        record = CacheRecord(replace(job.key, dependencies=dict(context.dependencies)), outputs, references, diagnostics)

        return TaskRecord(source, job.compiler.name, status, job.reason, job.detail, duration, context.tool_duration, outputs, diagnostics, references), record, context.dependencies

    def _write_registry(self, plan: Plan) -> None:
        paths = sorted(path for path in plan.outputs if (self.output / path).is_file())

        try:
            assets.write_registry(self.output, paths)
        except NativeError as exception:
            self._emit(Diagnostic(Severity.ERROR, "CK5002", str(exception), SourceLocation(self.output / MANIFEST_FILE)))


def add_arguments(parser: argparse.ArgumentParser) -> None:
    parser.add_argument("--source", type=Path, required=True, help="source root")
    parser.add_argument("--output", type=Path, required=True, help="cooked root")
    parser.add_argument("--cache", type=Path, required=True, help="cache and report directory")
    parser.add_argument("--target", choices=sorted(TARGETS), default=DEFAULT_TARGET)
    parser.add_argument("--schema", type=Path, help="component schema the game exported, which levels are cooked against")
    parser.add_argument("--plugin-dir", action="append", type=Path, default=[], help="directory of compiler plugins, repeatable")
    parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="parallel compilations")
    parser.add_argument("--force", action="store_true", help="recook everything")
    parser.add_argument("--explain", metavar="PATH", help="print the stored key of one source and what would invalidate it; cook nothing")
    parser.add_argument("--watch", action="store_true", help="after cooking, stay alive and recook the sources that change")
    parser.set_defaults(only=None)


def run_driver(arguments: argparse.Namespace) -> int:
    target = TARGETS[arguments.target]
    rules = load_rules(arguments.source.resolve())
    sinks: list[Sink] = [TerminalSink(), ReportSink(arguments.cache / REPORT_FILE, rules, target.name)]
    channel = ChannelSink.from_environment()

    if channel is not None:
        sinks.append(channel)

    driver = Driver(arguments.source, arguments.output, arguments.cache, target, sinks, arguments.jobs, arguments.only, arguments.schema)

    if arguments.explain is not None:
        return 0 if driver.explain(arguments.explain) else 1

    if arguments.watch:
        driver.watch(arguments.force)

        return 0

    return 0 if driver.cook(arguments.force) else 1
