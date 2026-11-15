"""Compiles an HLSL shader to SPIR-V with DXC and cooks it into a shader asset."""

from __future__ import annotations

import re
from collections.abc import Sequence
from dataclasses import dataclass
from pathlib import Path

from .. import process
from .._native import PREFIX
from ..assets import ShaderFormat, ShaderStage
from ..compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..diagnostics import SourceLocation, error
from ..process import ExternalTool

_DIAGNOSTIC = re.compile(r"^(?P<file>.+?):(?P<line>\d+):(?P<column>\d+): (?P<severity>error|warning): (?P<message>.*)$")
_INCLUDE = re.compile(r'^\s*#\s*include\s+(?:"([^"]+)"|<([^>]+)>)', re.MULTILINE)


@dataclass(frozen=True, slots=True)
class _Stage:
    name: str
    stage: ShaderStage
    profile: str
    entry: str

    @property
    def suffix(self) -> str:
        return f".{self.name}.hlsl"


_STAGES = (
    _Stage("vert", ShaderStage.VERTEX, "vs_6_0", "VSMain"),
    _Stage("frag", ShaderStage.FRAGMENT, "ps_6_0", "PSMain"),
    _Stage("comp", ShaderStage.COMPUTE, "cs_6_0", "CSMain"),
)


@dataclass(frozen=True, slots=True)
class ShaderSettings:
    include_dirs: tuple[str, ...] = ("Shaders",)


def _stage_of(task: CompilationTask) -> _Stage:
    name = task.source.name.lower()

    return next(stage for stage in _STAGES if name.endswith(stage.suffix))


def _scan(context: CompilationContext, path: Path, text: str, directories: Sequence[Path], seen: set[Path]) -> None:
    for match in _INCLUDE.finditer(text):
        name = match.group(1) or match.group(2)

        for directory in (path.parent, *directories):
            candidate = directory / name

            if candidate.is_file():
                included = candidate.resolve()

                if included not in seen:
                    seen.add(included)
                    context.depend(included)
                    _scan(context, included, included.read_text(encoding="utf-8", errors="replace"), directories, seen)

                break


class ShaderCompilationTool(AssetCompiler):
    version = 1
    patterns = tuple(stage.suffix for stage in _STAGES)
    companions = (".hlsl", ".h")
    section = "shader"
    tools = ("dxc",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.{_stage_of(task).name}{AssetKind.SHADER.extension}", AssetKind.SHADER)]

    def find_tool(self, name: str) -> ExternalTool:
        return process.find_tool(name, _DIAGNOSTIC, ("dxcompiler.dll",))

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        location = SourceLocation(task.source)

        if context.target.shader_format != "spirv":
            raise error("CK2003", f"the target {context.target.name} needs {context.target.shader_format} shaders, and only spirv is compiled", location)

        settings = context.settings(ShaderSettings())
        stage = _stage_of(task)
        root = task.source.parents[len(task.relative.parts) - 1]
        directories = [task.source.parent, *(root / directory for directory in settings.include_dirs), PREFIX / "include" / "Graphics"]

        _scan(context, task.source, context.read(task.source).decode("utf-8-sig", errors="replace"), directories, {task.source})

        with context.temporary_directory() as directory:
            output = directory / "shader.spv"

            context.run(context.tool("dxc"), [
                "-spirv",
                "-fspv-target-env=vulkan1.2",
                "-T", stage.profile,
                "-E", stage.entry,
                *(argument for include in directories for argument in ("-I", include)),
                "-fvk-t-shift", "0", "0",
                "-fvk-u-shift", "1", "0",
                "-fvk-s-shift", "3", "0",
                "-Fo", output,
                task.source,
            ])

            bytecode = output.read_bytes()

        context.begin(self.outputs(task)[0]).write_shader(stage.stage, ShaderFormat.SPIRV, bytecode)
