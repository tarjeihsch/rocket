from __future__ import annotations

import json
from collections.abc import Sequence
from pathlib import Path, PurePosixPath
from typing import Any

from .core import write_atomic
from .diagnostics import Diagnostic, TaskRecord, counts, diagnostic_to_json, output_to_json
from .settings import Rules


def _task_to_json(record: TaskRecord) -> dict[str, Any]:
    return {
        "source": record.source,
        "compiler": record.compiler,
        "status": record.status.name.lower(),
        "reason": record.reason.name.lower() if record.reason is not None else None,
        "detail": record.detail,
        "duration": round(record.duration, 3),
        "tool_duration": round(record.tool_duration, 3),
        "outputs": [output_to_json(output) for output in record.outputs],
        "diagnostics": [diagnostic_to_json(diagnostic) for diagnostic in record.diagnostics],
    }


class ReportSink:
    def __init__(self, path: Path, rules: Rules, target: str) -> None:
        self._path = path
        self._rules = rules
        self._target = target

    def task_started(self, source: str) -> None:
        pass

    def task_finished(self, record: TaskRecord) -> None:
        pass

    def diagnostic(self, diagnostic: Diagnostic) -> None:
        pass

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None:
        report = {
            "target": self._target,
            "duration": round(duration, 3),
            "counts": counts(records),
            "tasks": [_task_to_json(record) for record in sorted(records, key=lambda record: record.source)],
            "unreferenced": self._unreferenced(records),
        }

        write_atomic(self._path, json.dumps(report, indent=4))

    def _unreferenced(self, records: Sequence[TaskRecord]) -> list[str]:
        if not self._rules.roots:
            return []

        owners = {output.path: record for record in records for output in record.outputs}
        pending = [
            output.path
            for record in records
            if any(PurePosixPath(record.source).full_match(root) for root in self._rules.roots)
            for output in record.outputs
        ]
        reached: set[str] = set()

        while pending:
            path = pending.pop()

            if path in reached:
                continue

            reached.add(path)

            owner = owners.get(path)

            if owner is not None:
                pending.extend(owner.references)

        return sorted(path for path in owners if path not in reached)
