from __future__ import annotations

import os
from collections.abc import Sequence

from ._native import lib, string
from .diagnostics import Diagnostic, Status, TaskRecord

CHANNEL_VARIABLE = "ROCKET_COOK_CHANNEL"


def _describe(record: TaskRecord) -> str:
    if record.reason is None:
        return ""

    words = record.reason.name.lower().replace("_", " ")

    return f"{words}: {record.detail}" if record.detail else words


class ChannelSink:
    @classmethod
    def from_environment(cls) -> ChannelSink | None:
        handle = os.environ.get(CHANNEL_VARIABLE)

        if not handle or not lib.Cook_OpenChannel(int(handle)):
            return None

        return cls()

    def task_started(self, source: str) -> None:
        lib.Cook_SendTaskStarted(string(source))

    def task_finished(self, record: TaskRecord) -> None:
        for diagnostic in record.diagnostics:
            self.diagnostic(diagnostic)

        lib.Cook_SendTaskFinished(string(record.source), record.status is Status.FAILED, string(_describe(record)), record.duration)

    def diagnostic(self, diagnostic: Diagnostic) -> None:
        location = diagnostic.location
        file = str(location.file) if location is not None else ""
        line = location.line if location is not None else 0
        column = location.column if location is not None else 0

        lib.Cook_SendDiagnostic(int(diagnostic.severity), string(file), line, column, string(diagnostic.code), string(diagnostic.message))

    def session_finished(self, records: Sequence[TaskRecord], duration: float) -> None:
        lib.Cook_SendSessionFinished(sum(1 for record in records if record.status is Status.FAILED), duration)
