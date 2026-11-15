from __future__ import annotations

import json
import sys
import threading
from collections.abc import Callable, Iterable, Iterator, Mapping
from contextlib import contextmanager
from dataclasses import asdict, dataclass
from pathlib import Path
from typing import Any

from .core import digest_bytes, write_atomic
from .diagnostics import (
    Diagnostic,
    OutputRecord,
    Reason,
    Severity,
    SourceLocation,
    diagnostic_from_json,
    diagnostic_to_json,
    output_from_json,
    output_to_json,
)

if sys.platform == "win32":
    import msvcrt
else:
    import fcntl


@dataclass(frozen=True, slots=True)
class CacheKey:
    source: str
    dependencies: Mapping[str, str]
    settings: str
    compiler: str
    formats: Mapping[str, int]
    tools: Mapping[str, str]
    target: str


@dataclass(frozen=True, slots=True)
class CacheRecord:
    key: CacheKey
    outputs: tuple[OutputRecord, ...]
    references: tuple[str, ...]
    diagnostics: tuple[Diagnostic, ...]


def _first_difference(old: Mapping[str, Any], new: Mapping[str, Any]) -> str:
    for name in sorted(old.keys() | new.keys()):
        if old.get(name) != new.get(name):
            return name

    return ""


def explain(old: CacheKey | None, new: CacheKey) -> tuple[Reason, str] | None:
    if old is None:
        return Reason.NEW, ""

    if old.target != new.target:
        return Reason.TARGET_CHANGED, f"{old.target} -> {new.target}"

    if old.compiler != new.compiler:
        return Reason.COMPILER_CHANGED, f"{old.compiler} -> {new.compiler}"

    if old.formats != new.formats:
        return Reason.FORMAT_CHANGED, _first_difference(old.formats, new.formats)

    if old.tools != new.tools:
        return Reason.TOOL_CHANGED, _first_difference(old.tools, new.tools)

    if old.settings != new.settings:
        return Reason.SETTINGS_CHANGED, ""

    if old.source != new.source:
        return Reason.SOURCE_CHANGED, ""

    if old.dependencies != new.dependencies:
        return Reason.DEPENDENCY_CHANGED, _first_difference(old.dependencies, new.dependencies)

    return None


def _record_to_json(record: CacheRecord) -> dict[str, Any]:
    return {
        "key": asdict(record.key),
        "outputs": [output_to_json(output) for output in record.outputs],
        "references": list(record.references),
        "diagnostics": [diagnostic_to_json(diagnostic) for diagnostic in record.diagnostics],
    }


def _record_from_json(data: dict[str, Any]) -> CacheRecord:
    return CacheRecord(
        CacheKey(**data["key"]),
        tuple(output_from_json(output) for output in data["outputs"]),
        tuple(data["references"]),
        tuple(diagnostic_from_json(diagnostic) for diagnostic in data["diagnostics"]),
    )


def _memo_from_json(data: list[Any]) -> tuple[int, int, str]:
    return int(data[0]), int(data[1]), str(data[2])


class CompilationCache:
    def __init__(self, directory: Path) -> None:
        directory.mkdir(parents=True, exist_ok=True)

        self.directory = directory
        self.warnings: list[Diagnostic] = []
        self._lock = threading.Lock()
        self._records: dict[str, CacheRecord] = self._load("Cache.json", _record_from_json)
        self._memo: dict[str, tuple[int, int, str]] = self._load("Digests.json", _memo_from_json)

    def _load[V](self, name: str, convert: Callable[[Any], V]) -> dict[str, V]:
        path = self.directory / name

        if not path.is_file():
            return {}

        try:
            data = json.loads(path.read_text(encoding="utf-8"))

            return {key: convert(value) for key, value in data.items()}
        except (OSError, ValueError, KeyError, TypeError, AttributeError, IndexError) as exception:
            self.warnings.append(Diagnostic(Severity.WARNING, "CK9001", f"ignoring the unreadable cache file: {exception}", SourceLocation(path)))

            return {}

    def digest(self, path: Path) -> str:
        try:
            status = path.stat()
        except FileNotFoundError:
            return ""

        key = str(path)

        with self._lock:
            entry = self._memo.get(key)

        if entry is not None and entry[0] == status.st_mtime_ns and entry[1] == status.st_size:
            return entry[2]

        value = digest_bytes(path.read_bytes())

        with self._lock:
            self._memo[key] = (status.st_mtime_ns, status.st_size, value)

        return value

    def get(self, source: str) -> CacheRecord | None:
        return self._records.get(source)

    def put(self, source: str, record: CacheRecord) -> None:
        self._records[source] = record

    def remove(self, source: str) -> None:
        self._records.pop(source, None)

    def sources(self) -> Iterable[str]:
        return tuple(self._records)

    def save(self) -> None:
        records = {source: _record_to_json(record) for source, record in sorted(self._records.items())}
        write_atomic(self.directory / "Cache.json", json.dumps(records, indent=1))

        with self._lock:
            memo = {path: list(entry) for path, entry in sorted(self._memo.items())}

        write_atomic(self.directory / "Digests.json", json.dumps(memo, indent=1))


@contextmanager
def lock(directory: Path) -> Iterator[None]:
    directory.mkdir(parents=True, exist_ok=True)

    with open(directory / "Cook.lock", "a+b") as file:
        if sys.platform == "win32":
            while True:
                file.seek(0)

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
            if sys.platform == "win32":
                file.seek(0)
                msvcrt.locking(file.fileno(), msvcrt.LK_UNLCK, 1)
            else:
                fcntl.flock(file.fileno(), fcntl.LOCK_UN)
