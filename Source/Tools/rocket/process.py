from __future__ import annotations

import functools
import re
import subprocess
import time
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from ._native import PREFIX
from .core import digest_bytes
from .diagnostics import CompilationError, Diagnostic, Severity, SourceLocation, error

_SEVERITIES = {"warning": Severity.WARNING, "note": Severity.INFO, "info": Severity.INFO, "message": Severity.INFO}


@dataclass(frozen=True, slots=True)
class ExternalTool:
    name: str
    executable: Path
    digest: str
    pattern: re.Pattern[str] | None


@functools.cache
def _digest(executable: Path, companions: tuple[str, ...]) -> str:
    data = executable.read_bytes()

    for companion in companions:
        data += (executable.parent / companion).read_bytes()

    return digest_bytes(data)


def find_tool(name: str, pattern: re.Pattern[str] | None = None, companions: Sequence[str] = ()) -> ExternalTool:
    executable = PREFIX / "bin" / "ThirdParty" / f"{name}.exe"

    for file in (executable, *(executable.parent / companion for companion in companions)):
        if not file.is_file():
            raise error("CK3002", f"external tool {name} is missing, expected {file}")

    return ExternalTool(name, executable, _digest(executable, tuple(companions)), pattern)


def _matched(match: re.Match[str], line: str) -> Diagnostic:
    groups = match.groupdict()
    file = groups.get("file")
    location = SourceLocation(Path(file), int(groups.get("line") or 0), int(groups.get("column") or 0)) if file else None
    severity = _SEVERITIES.get((groups.get("severity") or "error").lower(), Severity.ERROR)

    return Diagnostic(severity, "CK3001", groups.get("message") or line, location)


def run(tool: ExternalTool, arguments: Sequence[str | Path], cwd: Path | None = None) -> float:
    started = time.perf_counter()
    completed = subprocess.run(
        [str(tool.executable), *(str(argument) for argument in arguments)],
        cwd=cwd,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        encoding="utf-8",
        errors="replace",
    )
    elapsed = time.perf_counter() - started

    if completed.returncode == 0:
        return elapsed

    lines = [line for line in (completed.stdout + "\n" + completed.stderr).splitlines() if line.strip()]
    diagnostics: list[Diagnostic] = []

    if tool.pattern is not None:
        for line in lines:
            match = tool.pattern.search(line)

            if match is not None:
                diagnostics.append(_matched(match, line))

    if not diagnostics:
        tail = "\n".join(lines[-20:])
        diagnostics.append(Diagnostic(Severity.ERROR, "CK3001", f"{tool.name} exited with code {completed.returncode}\n{tail}"))

    raise CompilationError(*diagnostics)
