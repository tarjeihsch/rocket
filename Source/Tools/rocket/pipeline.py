from __future__ import annotations

import argparse
import json
import os
import sys
import tempfile
import threading
import time
from abc import ABC, abstractmethod
from collections import defaultdict
from collections.abc import Iterator, Mapping, Sequence
from concurrent.futures import ThreadPoolExecutor, as_completed
from contextlib import contextmanager
from dataclasses import asdict, dataclass, fields, replace
from pathlib import Path, PurePosixPath
from typing import Any, ClassVar, Protocol, TypeVar

from . import native
from .types import (DEFAULT_TARGET, TARGETS, AssetKind, CacheKey, CacheRecord, CompilationError, CompilationTask, Diagnostic, Links, Output,
                    OutputRecord, Reason, Schema, Severity, SourceLocation, Status, Target, TaskRecord, error)
from .utils import ExternalTool, SourceDocument, digest_bytes, find_tool, parse_json, run_tool, write_atomic

if sys.platform == "win32":
    import msvcrt
else:
    import fcntl

RULES_FILE = "AssetRules.json"
REPORT_FILE = "CompilationReport.json"
_IGNORED_SUFFIXES = ("~", ".tmp", ".swp", ".bak")


class Tool(ABC):
    registry: ClassVar[dict[str, type[Tool]]] = {}

    def __init_subclass__(cls) -> None:
        super().__init_subclass__()
        Tool.registry[cls.__name__] = cls

    def configure(self, parser: argparse.ArgumentParser) -> None:
        pass

    @abstractmethod
    def run(self, arguments: argparse.Namespace) -> int: ...


class _Dataclass(Protocol):
    __dataclass_fields__: ClassVar[dict[str, Any]]


T = TypeVar("T", bound=_Dataclass)


@dataclass(frozen=True, slots=True)
class Rules:
    document: SourceDocument | None
    roots: tuple[str, ...]
    rules: tuple[tuple[str, Mapping[str, Any]], ...]

    def overrides(self, relative: PurePosixPath, section: str) -> dict[str, Any]:
        merged: dict[str, Any] = {}

        for pattern, sections in self.rules:
            if section in sections and relative.full_match(pattern):
                merged.update(sections[section].items())

        return merged

    def resolve(self, relative: PurePosixPath, section: str, defaults: T) -> T:
        changes = {}
        types = {item.name: type(getattr(defaults, item.name)) for item in fields(defaults)}

        for key, node in self.overrides(relative, section).items():
            expected = types.get(key)

            if expected is None:
                raise self.document.fail("CK2003", f"'{key}' is not a {section} setting", node)

            value = tuple(node.plain()) if expected is tuple and isinstance(node.value, list) else node.plain()
            value = float(value) if expected is float and type(value) is int else value

            if type(value) is not expected:
                raise self.document.fail("CK2003", f"the {section} setting '{key}' is a {expected.__name__}", node)

            changes[key] = value

        return replace(defaults, **changes)

    def fingerprint(self, relative: PurePosixPath, section: str) -> str:
        plain = {key: node.plain() for key, node in self.overrides(relative, section).items()}

        return digest_bytes(json.dumps(plain, sort_keys=True).encode("utf-8"))


def load_rules(source: Path, sections: set[str]) -> Rules:
    path = source / RULES_FILE

    if not path.is_file():
        return Rules(None, (), ())

    document = parse_json(path.read_bytes(), path)
    root = document.root
    roots = root.get("roots")
    rules = []

    if not isinstance(root.value, dict) or any(key not in ("roots", "rules") for key, _ in root.items()):
        raise document.fail("CK2003", "the rules are an object of 'roots' and 'rules'", root)

    for entry in root["rules"].value if "rules" in root else []:
        match = entry.get("match")

        if match is None or not isinstance(match.value, str):
            raise document.fail("CK2003", "a rule is an object with a 'match' glob", entry)

        for name, body in entry.items():
            if name != "match" and (name not in sections or not isinstance(body.value, dict)):
                raise document.fail("CK2003", f"'{name}' is not a settings section", body)

        rules.append((entry["match"].value, {name: body.value for name, body in entry.items() if name != "match"}))

    return Rules(document, tuple(node.value for node in roots.value) if roots else (), tuple(rules))


def explain(old: CacheKey | None, new: CacheKey) -> tuple[Reason, str] | None:
    if old is None:
        return Reason.NEW, ""

    for reason, name in ((Reason.TARGET_CHANGED, "target"), (Reason.COMPILER_CHANGED, "compiler"), (Reason.FORMAT_CHANGED, "formats"), (Reason.TOOL_CHANGED, "tools"), (Reason.SETTINGS_CHANGED, "settings"), (Reason.SOURCE_CHANGED, "source"), (Reason.DEPENDENCY_CHANGED, "dependencies")):
        before, after = getattr(old, name), getattr(new, name)

        if before != after:
            detail = next((key for key in sorted(before.keys() | after.keys()) if before.get(key) != after.get(key)), "") if isinstance(after, Mapping) else ""

            return reason, detail

    return None


def _load(data: Any, kind: type) -> Any:
    if data is None or not hasattr(kind, "__dataclass_fields__"):
        return data

    values = {}

    for item in fields(kind):
        value = data[item.name]
        annotation = str(item.type)

        if item.name == "location" and value is not None:
            value = SourceLocation(Path(value["file"]), value["line"], value["column"])
        elif item.name == "severity":
            value = Severity(value)
        elif annotation.startswith("tuple[OutputRecord"):
            value = tuple(OutputRecord(**entry) for entry in value)
        elif annotation.startswith("tuple[Diagnostic"):
            value = tuple(_load(entry, Diagnostic) for entry in value)
        elif annotation.startswith("tuple"):
            value = tuple(value)
        elif annotation == "CacheKey":
            value = CacheKey(**value)

        values[item.name] = value

    return kind(**values)


class CompilationCache:
    def __init__(self, directory: Path) -> None:
        directory.mkdir(parents=True, exist_ok=True)
        self.directory = directory
        self.warnings: list[Diagnostic] = []
        self._lock = threading.Lock()
        self.records: dict[str, CacheRecord] = self._read("Cache.json", lambda data: {source: _load(record, CacheRecord) for source, record in data.items()})
        self._digests: dict[str, list[Any]] = self._read("Digests.json", dict)

    def _read(self, name: str, convert: Any) -> Any:
        path = self.directory / name

        try:
            return convert(json.loads(path.read_text(encoding="utf-8")) if path.is_file() else {})
        except (OSError, ValueError, KeyError, TypeError, AttributeError) as exception:
            self.warnings.append(Diagnostic(Severity.WARNING, "CK9001", f"ignoring the unreadable cache file: {exception}", SourceLocation(path)))

            return {}

    def digest(self, path: Path) -> str:
        try:
            status = path.stat()
        except FileNotFoundError:
            return ""

        with self._lock:
            entry = self._digests.get(str(path))

        if entry is not None and entry[:2] == [status.st_mtime_ns, status.st_size]:
            return entry[2]

        value = digest_bytes(path.read_bytes())

        with self._lock:
            self._digests[str(path)] = [status.st_mtime_ns, status.st_size, value]

        return value

    def save(self) -> None:
        def plain(value: Any) -> Any:
            if isinstance(value, Path):
                return str(value)

            if isinstance(value, dict):
                return {key: plain(item) for key, item in value.items()}

            if isinstance(value, (list, tuple)):
                return [plain(item) for item in value]

            return value

        write_atomic(self.directory / "Cache.json", json.dumps({source: plain(asdict(record)) for source, record in sorted(self.records.items())}, indent=1))

        with self._lock:
            write_atomic(self.directory / "Digests.json", json.dumps(dict(sorted(self._digests.items())), indent=1))


@contextmanager
def cache_lock(directory: Path) -> Iterator[None]:
    directory.mkdir(parents=True, exist_ok=True)

    with open(directory / "AssetCompiler.lock", "a+b") as file:
        file.seek(0)

        if sys.platform == "win32":
            while True:
                try:
                    msvcrt.locking(file.fileno(), msvcrt.LK_LOCK, 1)
                    break
                except OSError:
                    continue
        else:
            fcntl.flock(file.fileno(), fcntl.LOCK_EX)

        try:
            yield
        finally:
            file.seek(0)

            if sys.platform == "win32":
                msvcrt.locking(file.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(file.fileno(), fcntl.LOCK_UN)


class AssetBuilder:
    def __init__(self, context: CompilationContext, output: Output) -> None:
        self.output = output
        self.path = context.root / output.path
        self._context = context
        self._dependencies: set[int] = set()
        self._streamed: set[int] = set()

    def reference(self, path: str, kind: AssetKind, location: SourceLocation | None = None, *, streamed: bool = False) -> int:
        entry = self._context.index.get(path)
        location = location or SourceLocation(self._context.task.source)

        if entry is None:
            raise error("CK1001", f"{path} is not compiled from any source", location)

        if entry[0] is not kind:
            raise error("CK1002", f"{path} is a {entry[0].type_name}, not a {kind.type_name}", location)

        identifier = native.hash_name(path)
        (self._streamed if streamed else self._dependencies).add(identifier)
        self._context.references.add(path)

        return identifier

    def write(self, writer: Any, *arguments: Any) -> None:
        context = self._context

        if self.output.path in context.records:
            raise error("CK9001", f"{self.output.path} was written twice", SourceLocation(context.task.source))

        try:
            result = writer(self.path, *arguments, Links(tuple(sorted(self._dependencies)), tuple(sorted(self._streamed))))
        except native.NativeError as exception:
            raise error("CK4001", f"{self.output.path}: {exception}", SourceLocation(context.task.source)) from exception

        data = self.path.read_bytes()
        context.records[self.output.path] = OutputRecord(self.output.path, len(data), digest_bytes(data))
        context.unchanged[self.output.path] = result is native.SaveResult.UNCHANGED


class CompilationContext:
    def __init__(self, driver: Driver, compiler: AssetCompiler, task: CompilationTask, outputs: Sequence[Output], cache: CompilationCache) -> None:
        self.task = task
        self.target = driver.target
        self.root = driver.output
        self.index = driver.plan.outputs
        self.schema = driver.schema
        self.schema_path = driver.schema_path
        self.dependencies: dict[str, str] = {}
        self.references: set[str] = set()
        self.records: dict[str, OutputRecord] = {}
        self.unchanged: dict[str, bool] = {}
        self.diagnostics: list[Diagnostic] = []
        self.tool_duration = 0.0
        self._rules = driver.rules[task.mount]
        self._cache = cache
        self._compiler = compiler
        self._outputs = frozenset(outputs)

    def read(self, path: Path) -> bytes:
        data = path.read_bytes()

        if path != self.task.source:
            self.dependencies[str(path)] = digest_bytes(data)

        return data

    def depend(self, path: Path) -> None:
        self.dependencies[str(path)] = self._cache.digest(path)

    def settings(self, defaults: T) -> T:
        return self._rules.resolve(self.task.relative, self._compiler.section, defaults)

    def run(self, tool: str, arguments: Sequence[str | Path]) -> None:
        if tool not in self._compiler.tools:
            raise error("CK9001", f"{type(self._compiler).__name__} does not declare the tool {tool}")

        self.tool_duration += run_tool(self._compiler.find_tool(tool), arguments)

    def begin(self, output: Output) -> AssetBuilder:
        if output not in self._outputs:
            raise error("CK9001", f"{output.path} is not an output the compiler declared", SourceLocation(self.task.source))

        return AssetBuilder(self, output)

    def warn(self, code: str, message: str, location: SourceLocation | None = None) -> None:
        self.diagnostics.append(Diagnostic(Severity.WARNING, code, message, location))

    @contextmanager
    def temporary_directory(self) -> Iterator[Path]:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as directory:
            yield Path(directory)


class AssetCompiler(ABC):
    registry: ClassVar[list[type[AssetCompiler]]] = []
    version: ClassVar[int]
    patterns: ClassVar[tuple[str, ...]]
    companions: ClassVar[tuple[str, ...]] = ()
    section: ClassVar[str] = ""
    tools: ClassVar[tuple[str, ...]] = ()

    def __init_subclass__(cls) -> None:
        super().__init_subclass__()
        AssetCompiler.registry.append(cls)

    def find_tool(self, name: str) -> ExternalTool:
        return find_tool(name)

    @abstractmethod
    def outputs(self, task: CompilationTask) -> Sequence[Output]: ...

    @abstractmethod
    def compile(self, task: CompilationTask, context: CompilationContext) -> None: ...


def _location(diagnostic: Diagnostic) -> str:
    location = diagnostic.location

    if location is None:
        return "rocket"

    position = f"({location.line},{location.column})" if location.column else f"({location.line})" if location.line else ""

    return f"{location.file}{position}"


class TerminalSink:
    def diagnostic(self, diagnostic: Diagnostic) -> None:
        severity = ("message", "warning", "error")[diagnostic.severity]
        code = f" {diagnostic.code}" if diagnostic.code else ""
        sys.stderr.write(f"{_location(diagnostic)}: {severity}{code}: {diagnostic.message}\n")

    def task_finished(self, record: TaskRecord, replay: bool) -> None:
        if record.status is not Status.UP_TO_DATE or replay:
            for diagnostic in record.diagnostics:
                self.diagnostic(diagnostic)

        if record.status is not Status.UP_TO_DATE:
            reason = record.reason.name.lower().replace("_", " ") if record.reason else ""
            detail = f": {record.detail}" if record.detail else ""
            verb = "Failed" if record.status is Status.FAILED else "Compiled"
            sys.stderr.write(f"{verb} {record.source} ({reason}{detail}, {record.duration:.2f} s)\n")

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None:
        compiled = [record for record in records if record.status is Status.COMPILED]
        failed = sum(record.status is Status.FAILED for record in records)
        sys.stderr.write(f"Compilation finished in {duration:.2f} s: {len(compiled)} compiled, {len(records) - len(compiled) - failed} up to date, {failed} failed\n")

        if compiled:
            slowest = sorted(compiled, key=lambda record: record.duration, reverse=True)[:5]
            largest = sorted((output for record in compiled for output in record.outputs), key=lambda output: output.size, reverse=True)[:5]
            sys.stderr.write("Slowest: " + ", ".join(f"{record.source} {record.duration:.2f} s" for record in slowest) + "\n")
            sys.stderr.write("Largest: " + ", ".join(f"{output.path} {output.size / 1024:.1f} KiB" for output in largest) + "\n")
        sys.stderr.flush()


class Driver:
    def __init__(self, mounts: Mapping[str, Path], output: Path, cache: Path, target: Target, schema: Path | None = None, jobs: int = os.cpu_count() or 1, package: Path | None = None) -> None:
        self.mounts = {name: root.resolve() for name, root in mounts.items()}
        self.output = output.resolve()
        self.package = package.resolve() if package else None
        self.cache_directory = cache.resolve()
        self.target = target
        self.schema_path = schema.resolve() if schema else None
        self.schema: Schema | None = None
        self.jobs = jobs
        self.compilers = [compiler() for compiler in AssetCompiler.registry]
        self.sink = TerminalSink()
        self.errors = 0

    def cook(self, force: bool = False, replay: bool = True) -> bool:
        started = time.perf_counter()
        self.errors = 0

        with cache_lock(self.cache_directory):
            cache = CompilationCache(self.cache_directory)
            diagnostics = list(cache.warnings)

            try:
                self.rules = {name: load_rules(root, {compiler.section for compiler in self.compilers if compiler.section}) for name, root in self.mounts.items()}
                self.schema = native.load_schema(self.schema_path) if self.schema_path else None
            except CompilationError as exception:
                self.rules = {name: Rules(None, (), ()) for name in self.mounts}
                diagnostics.extend(exception.diagnostics)

            self.plan, tasks = self._plan(diagnostics)
            valid = not any(diagnostic.severity is Severity.ERROR for diagnostic in diagnostics)

            if valid:
                self._remove_orphans(diagnostics)

            for diagnostic in diagnostics:
                self._emit(diagnostic)

            for source in [source for source in cache.records if source not in tasks]:
                del cache.records[source]

            records = self._compile_all(tasks, cache, force, replay)

            if valid:
                try:
                    native.write_registry(self.output, sorted(path for path in self.plan.outputs if (self.output / path).is_file()))

                    if self.package:
                        native.write_package(self.output, self.package)
                except native.NativeError as exception:
                    self._emit(Diagnostic(Severity.ERROR, "CK5002", str(exception), SourceLocation(self.output / "Assets.manifest")))

            cache.save()
            self._report(records, time.perf_counter() - started)

        return self.errors == 0 and all(record.status is not Status.FAILED for record in records)

    def watch(self, force: bool = False) -> None:
        watchers = [native.DirectoryWatch(root) for root in self.mounts.values()]
        self.cook(force)
        changed_at: float | None = None

        try:
            while True:
                time.sleep(0.05)

                if any(watcher.poll() for watcher in watchers):
                    changed_at = time.monotonic()
                elif changed_at is not None and time.monotonic() - changed_at >= 0.1:
                    changed_at = None
                    self.cook(replay=False)
        except KeyboardInterrupt:
            pass

    def _emit(self, diagnostic: Diagnostic) -> None:
        self.errors += diagnostic.severity is Severity.ERROR
        self.sink.diagnostic(diagnostic)

    def _match(self, name: str) -> tuple[AssetCompiler, str] | None:
        lowered = name.lower()
        matches = [(compiler, pattern) for compiler in self.compilers for pattern in compiler.patterns if lowered.endswith(pattern.lower())]

        return max(matches, key=lambda match: len(match[1]), default=None)

    def _plan(self, diagnostics: list[Diagnostic]) -> tuple[Any, dict[str, tuple[AssetCompiler, CompilationTask, tuple[Output, ...]]]]:
        candidates = {}
        companions = tuple(suffix.lower() for compiler in self.compilers for suffix in compiler.companions)

        # A mount names the paths cooked from its root, so Game/Scripts/Main.lua is
        # cooked to Game/Scripts/Main.script, and no two mounts cook the same path.
        for mount, root in self.mounts.items():
            for directory, directories, names in os.walk(root):
                directories[:] = sorted(name for name in directories if not name.startswith("."))

                for name in sorted(names):
                    path = Path(directory, name)

                    if name.startswith(".") or name == RULES_FILE or name.endswith(_IGNORED_SUFFIXES):
                        continue

                    if (found := self._match(name)) is None:
                        if not name.lower().endswith(companions):
                            diagnostics.append(Diagnostic(Severity.WARNING, "CK2002", "no compiler handles this file", SourceLocation(path)))
                        continue

                    compiler, pattern = found
                    relative = PurePosixPath(path.relative_to(root).as_posix())
                    task = CompilationTask(path, mount, relative, f"{mount}/{relative}"[:-len(pattern)])

                    try:
                        candidates[task.name] = (compiler, task, tuple(compiler.outputs(task)))
                    except CompilationError as exception:
                        diagnostics.extend(exception.diagnostics)
                    except Exception as exception:
                        diagnostics.append(Diagnostic(Severity.ERROR, "CK9001", f"{type(exception).__name__}: {exception}", SourceLocation(path)))

        claims = defaultdict(list)

        for source, (_, _, outputs) in candidates.items():
            for output in outputs:
                claims[output.path].append(source)

        excluded = {source for sources in claims.values() if len(sources) > 1 for source in sources}

        for path, sources in claims.items():
            for source in sources if len(sources) > 1 else ():
                diagnostics.append(Diagnostic(Severity.ERROR, "CK5001", f"{path} is compiled by {', '.join(sources)}", SourceLocation(candidates[source][1].source)))

        tasks = {source: candidate for source, candidate in candidates.items() if source not in excluded}
        outputs = {output.path: (output.kind, source) for source, (_, _, declared) in tasks.items() for output in declared}

        return _Plan(outputs), tasks

    def _remove_orphans(self, diagnostics: list[Diagnostic]) -> None:
        for directory, _, names in os.walk(self.output, topdown=False):
            for name in names:
                path = Path(directory, name)
                relative = path.relative_to(self.output).as_posix()

                if AssetKind.of(relative) is not None and relative not in self.plan.outputs:
                    try:
                        path.unlink()
                    except OSError as exception:
                        diagnostics.append(Diagnostic(Severity.WARNING, "CK9001", f"cannot delete the orphan: {exception}", SourceLocation(path)))

            if Path(directory) != self.output and not any(Path(directory).iterdir()):
                Path(directory).rmdir()

    def _key(self, compiler: AssetCompiler, task: CompilationTask, outputs: Sequence[Output], previous: CacheRecord | None, cache: CompilationCache) -> CacheKey:
        return CacheKey(
            source=cache.digest(task.source),
            dependencies={path: cache.digest(Path(path)) for path in (previous.key.dependencies if previous else {})},
            settings=self.rules[task.mount].fingerprint(task.relative, compiler.section),
            compiler=f"{type(compiler).__name__}:{compiler.version}",
            formats={output.kind.type_name: native.asset_version(output.kind) for output in outputs},
            tools={name: compiler.find_tool(name).digest for name in compiler.tools},
            target=self.target.name,
        )

    def _stale(self, previous: CacheRecord | None, key: CacheKey, force: bool) -> tuple[Reason, str] | None:
        if force:
            return Reason.FORCED, ""

        if (reason := explain(previous.key if previous else None, key)) is not None:
            return reason

        for output in previous.outputs:
            path = self.output / output.path

            if not path.is_file() or path.stat().st_size != output.size:
                return Reason.OUTPUT_MISSING, output.path

        for reference in previous.references:
            if self.plan.outputs.get(reference, (None,))[0] is not AssetKind.of(reference):
                return Reason.REFERENCE_CHANGED, reference

        return None

    def _compile_all(self, tasks: Mapping[str, Any], cache: CompilationCache, force: bool, replay: bool) -> list[TaskRecord]:
        records = []
        jobs = []

        for source, (compiler, task, outputs) in tasks.items():
            previous = cache.records.get(source)

            try:
                key = self._key(compiler, task, outputs, previous, cache)
            except CompilationError as exception:
                cache.records.pop(source, None)
                records.append(TaskRecord(source, type(compiler).__name__, Status.FAILED, Reason.TOOL_CHANGED, "", 0.0, 0.0, (), (), exception.diagnostics))
                self.sink.task_finished(records[-1], replay)
                continue

            if (stale := self._stale(previous, key, force)) is not None:
                jobs.append((compiler, task, outputs, key, *stale))
            else:
                records.append(TaskRecord(source, type(compiler).__name__, Status.UP_TO_DATE, None, "", 0.0, 0.0, previous.outputs, previous.references, previous.diagnostics))
                self.sink.task_finished(records[-1], replay)

        with ThreadPoolExecutor(max_workers=max(1, self.jobs)) as pool:
            for future in as_completed([pool.submit(self._compile, cache, *job) for job in jobs]):
                record, cache_record = future.result()

                if cache_record is None:
                    cache.records.pop(record.source, None)
                else:
                    cache.records[record.source] = cache_record

                records.append(record)
                self.sink.task_finished(record, replay)

        return records

    def _compile(self, cache: CompilationCache, compiler: AssetCompiler, task: CompilationTask, outputs: tuple[Output, ...], key: CacheKey, reason: Reason, detail: str) -> tuple[TaskRecord, CacheRecord | None]:
        started = time.perf_counter()
        context = CompilationContext(self, compiler, task, outputs, cache)
        failure: tuple[Diagnostic, ...] = ()

        try:
            compiler.compile(task, context)

            if missing := [output.path for output in outputs if output.path not in context.records]:
                raise error("CK9001", f"{type(compiler).__name__} did not write {', '.join(missing)}", SourceLocation(task.source))
        except CompilationError as exception:
            failure = exception.diagnostics
        except Exception as exception:
            failure = (Diagnostic(Severity.ERROR, "CK9001", f"{type(exception).__name__}: {exception}", SourceLocation(task.source)),)

        root = self.mounts[task.mount]
        diagnostics = (*context.diagnostics, *failure)
        relative_detail = Path(detail).relative_to(root).as_posix() if detail and Path(detail).is_relative_to(root) else detail
        common = (task.name, type(compiler).__name__)
        timing = (relative_detail, time.perf_counter() - started, context.tool_duration)

        if failure:
            return TaskRecord(*common, Status.FAILED, reason, *timing, (), (), diagnostics), None

        written = tuple(context.records[output.path] for output in outputs)
        references = tuple(sorted(context.references))
        status = Status.UNCHANGED if all(context.unchanged.values()) else Status.COMPILED
        record = CacheRecord(replace(key, dependencies=dict(context.dependencies)), written, references, diagnostics)

        return TaskRecord(*common, status, reason, *timing, written, references, diagnostics), record

    def _report(self, records: Sequence[TaskRecord], duration: float) -> None:
        owners = {output.path: record for record in records for output in record.outputs}
        roots = [f"{mount}/{root}" for mount, rules in self.rules.items() for root in rules.roots]
        pending = [output.path for record in records if any(PurePosixPath(record.source).full_match(root) for root in roots) for output in record.outputs]
        reached: set[str] = set()

        while pending:
            if (path := pending.pop()) not in reached:
                reached.add(path)
                pending.extend(owners[path].references if path in owners else ())

        tasks = [
            {**asdict(record), "status": record.status.name.lower(), "reason": record.reason.name.lower() if record.reason else None, "diagnostics": [f"{_location(diagnostic)}: {diagnostic.code}: {diagnostic.message}" for diagnostic in record.diagnostics]}
            for record in sorted(records, key=lambda record: record.source)
        ]
        report = {
            "target": self.target.name,
            "duration": round(duration, 3),
            "counts": {status.name.lower(): sum(record.status is status for record in records) for status in Status},
            "tasks": tasks,
            "unreferenced": sorted(path for path in owners if path not in reached) if roots else [],
        }

        write_atomic(self.cache_directory / REPORT_FILE, json.dumps(report, indent=2))
        self.sink.session_finished(records, duration)


@dataclass(frozen=True, slots=True)
class _Plan:
    outputs: Mapping[str, tuple[AssetKind, str]]


def _mount(value: str) -> tuple[str, Path]:
    name, separator, root = value.partition("=")

    if not name or not separator or not root:
        raise argparse.ArgumentTypeError(f"{value} is not NAME=PATH")

    return name, Path(root)


class AssetCompilationTool(Tool):
    """Compiles every authored asset under the source roots it mounts into the cooked folder."""

    def configure(self, parser: argparse.ArgumentParser) -> None:
        parser.add_argument("--mount", action="append", type=_mount, required=True, help="source root mounted as NAME=PATH, repeatable")
        parser.add_argument("--output", type=Path, required=True, help="cooked root")
        parser.add_argument("--package", type=Path, help="package file the cooked root is packed into")
        parser.add_argument("--cache", type=Path, required=True, help="cache and report directory")
        parser.add_argument("--target", choices=sorted(TARGETS), default=DEFAULT_TARGET)
        parser.add_argument("--schema", type=Path, help="component schema the game exported, which levels are compiled against")
        parser.add_argument("--plugin-dir", action="append", type=Path, default=[], help="directory of compiler plugins, repeatable")
        parser.add_argument("--jobs", type=int, default=os.cpu_count() or 1, help="parallel compilations")
        parser.add_argument("--force", action="store_true", help="recompile everything")
        parser.add_argument("--watch", action="store_true", help="after compiling, recompile the sources that change until stopped")

    def run(self, arguments: argparse.Namespace) -> int:
        mounts = dict(arguments.mount)

        if len(mounts) != len(arguments.mount):
            raise error("CK9001", "a mount name is given twice")

        driver = Driver(mounts, arguments.output, arguments.cache, TARGETS[arguments.target], arguments.schema, arguments.jobs, arguments.package)

        if arguments.watch:
            driver.watch(arguments.force)

            return 0

        return 0 if driver.cook(arguments.force) else 1
