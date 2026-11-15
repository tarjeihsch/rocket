"""Cooks a Lua script into a script asset."""

from __future__ import annotations

from collections.abc import Sequence

from ..compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..diagnostics import SourceLocation, error


class ScriptCompilationTool(AssetCompiler):
    version = 1
    patterns = (".lua",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + AssetKind.SCRIPT.extension, AssetKind.SCRIPT)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        try:
            source = context.read(task.source).decode("utf-8-sig")
        except UnicodeDecodeError as exception:
            raise error("CK2001", f"the script is not valid UTF-8: {exception}", SourceLocation(task.source)) from exception

        context.begin(self.outputs(task)[0]).write_script(str(task.relative), source)
