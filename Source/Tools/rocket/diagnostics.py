from __future__ import annotations

import sys
from collections.abc import Sequence
from dataclasses import dataclass
from enum import Enum, IntEnum, auto
from pathlib import Path
from typing import Any, Protocol


class Severity(IntEnum):
    INFO = 0
    WARNING = 1
    ERROR = 2


@dataclass(frozen=True, slots=True)
class SourceLocation:
    file: Path
    line: int = 0
    column: int = 0


@dataclass(frozen=True, slots=True)
class Diagnostic:
    severity: Severity
    code: str
    message: str
    location: SourceLocation | None = None


class CompilationError(Exception):
    def __init__(self, *diagnostics: Diagnostic) -> None:
        super().__init__("; ".join(diagnostic.message for diagnostic in diagnostics))
        self.diagnostics: tuple[Diagnostic, ...] = diagnostics


def error(code: str, message: str, location: SourceLocation | None = None) -> CompilationError:
    return CompilationError(Diagnostic(Severity.ERROR, code, message, location))


class Reason(Enum):
    NEW = auto()
    SOURCE_CHANGED = auto()
    DEPENDENCY_CHANGED = auto()
    SETTINGS_CHANGED = auto()
    COMPILER_CHANGED = auto()
    FORMAT_CHANGED = auto()
    TOOL_CHANGED = auto()
    TARGET_CHANGED = auto()
    OUTPUT_MISSING = auto()
    REFERENCE_CHANGED = auto()
    FORCED = auto()


class Status(Enum):
    COOKED = auto()
    UP_TO_DATE = auto()
    UNCHANGED = auto()
    FAILED = auto()


@dataclass(frozen=True, slots=True)
class OutputRecord:
    path: str
    asset_id: int
    size: int
    digest: str


@dataclass(frozen=True, slots=True)
class TaskRecord:
    source: str
    compiler: str
    status: Status
    reason: Reason | None
    detail: str
    duration: float
    tool_duration: float
    outputs: tuple[OutputRecord, ...]
    diagnostics: tuple[Diagnostic, ...]
    references: tuple[str, ...] = ()


class Sink(Protocol):
    def task_started(self, source: str) -> None: ...

    def task_finished(self, record: TaskRecord) -> None: ...

    def diagnostic(self, diagnostic: Diagnostic) -> None: ...

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None: ...


def counts(records: Sequence[TaskRecord]) -> dict[str, int]:
    return {status.name.lower(): sum(1 for record in records if record.status is status) for status in Status}


def diagnostic_to_json(diagnostic: Diagnostic) -> dict[str, Any]:
    location = diagnostic.location

    return {
        "severity": diagnostic.severity.name.lower(),
        "code": diagnostic.code,
        "message": diagnostic.message,
        "location": None if location is None else {"file": str(location.file), "line": location.line, "column": location.column},
    }


def diagnostic_from_json(data: dict[str, Any]) -> Diagnostic:
    location = data["location"]

    return Diagnostic(
        Severity[data["severity"].upper()],
        data["code"],
        data["message"],
        None if location is None else SourceLocation(Path(location["file"]), location["line"], location["column"]),
    )


def output_to_json(output: OutputRecord) -> dict[str, Any]:
    return {"path": output.path, "id": f"{output.asset_id:016x}", "size": output.size, "digest": output.digest}


def output_from_json(data: dict[str, Any]) -> OutputRecord:
    return OutputRecord(data["path"], int(data["id"], 16), data["size"], data["digest"])


def format_diagnostic(diagnostic: Diagnostic) -> str:
    location = diagnostic.location
    words = {Severity.INFO: "message", Severity.WARNING: "warning", Severity.ERROR: "error"}

    if location is None:
        prefix = "rocket"
    elif location.line == 0:
        prefix = str(location.file)
    elif location.column == 0:
        prefix = f"{location.file}({location.line})"
    else:
        prefix = f"{location.file}({location.line},{location.column})"

    code = f" {diagnostic.code}" if diagnostic.code else ""

    return f"{prefix}: {words[diagnostic.severity]}{code}: {diagnostic.message}"


def format_size(size: int) -> str:
    if size < 1024:
        return f"{size} B"

    if size < 1024 * 1024:
        return f"{size / 1024:.1f} KiB"

    return f"{size / (1024 * 1024):.1f} MiB"


def _write(text: str) -> None:
    sys.stderr.write(text + "\n")


class TerminalSink:
    def task_started(self, source: str) -> None:
        pass

    def task_finished(self, record: TaskRecord) -> None:
        for diagnostic in record.diagnostics:
            self.diagnostic(diagnostic)

        if record.status is Status.COOKED or record.status is Status.FAILED:
            verb = "Cooked" if record.status is Status.COOKED else "Failed"
            reason = record.reason.name.lower().replace("_", " ") if record.reason is not None else ""
            _write(f"{verb} {record.source} ({reason}, {record.duration:.2f} s)")

    def diagnostic(self, diagnostic: Diagnostic) -> None:
        _write(format_diagnostic(diagnostic))

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None:
        totals = counts(records)
        line = f"Cook finished in {duration:.2f} s: {totals['cooked']} cooked, {totals['up_to_date']} up to date, {totals['failed']} failed"

        if totals["unchanged"]:
            line += f", {totals['unchanged']} unchanged"

        _write(line)

        cooked = [record for record in records if record.status is Status.COOKED]

        if not cooked:
            return

        slowest = sorted(cooked, key=lambda record: record.duration, reverse=True)[:5]
        _write("Slowest: " + ", ".join(f"{record.source} {record.duration:.2f} s" for record in slowest))

        largest = sorted((output for record in cooked for output in record.outputs), key=lambda output: output.size, reverse=True)[:5]

        if largest:
            _write("Largest: " + ", ".join(f"{output.path} {format_size(output.size)}" for output in largest))
