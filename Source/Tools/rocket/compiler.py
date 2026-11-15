from __future__ import annotations

import argparse
import tempfile
from abc import abstractmethod
from collections.abc import Callable, Iterator, Mapping, Sequence
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import ClassVar, ContextManager

from . import assets, process
from ._native import NativeError
from .assets import BitmapFormat, Font, Links, LevelComponent, Material, Mesh, ShaderFormat, ShaderStage
from .cache import CompilationCache
from .core import AssetKind, SaveResult, digest_bytes, hash_name
from .diagnostics import Diagnostic, OutputRecord, Severity, SourceLocation, error
from .process import ExternalTool
from .schema import Schema
from .settings import Rules, T
from .targets import Target
from .tool import Tool

DRIVER_TOOL = "AssetCompilationTool"


@dataclass(frozen=True, slots=True)
class Output:
    path: str
    kind: AssetKind


@dataclass(frozen=True, slots=True)
class CompilationTask:
    source: Path
    relative: PurePosixPath
    stem: str


class AssetBuilder:
    def __init__(self, context: CompilationContext, output: Output) -> None:
        self.output = output
        self.path = context.root / output.path
        self._context = context
        self._dependencies: set[int] = set()
        self._streamed: set[int] = set()

    def reference(self, path: str, kind: AssetKind, location: SourceLocation | None = None, *, streamed: bool = False) -> int:
        location = location or SourceLocation(self._context.task.source)
        entry = self._context.index.get(path)

        if entry is None:
            raise error("CK1001", f"{path} is not cooked by any source", location)

        if entry[0] is not kind:
            raise error("CK1002", f"{path} is cooked as {entry[0].type_name}, not {kind.type_name}", location)

        identifier = hash_name(path)

        (self._streamed if streamed else self._dependencies).add(identifier)
        self._context.references.add(path)

        return identifier

    def write_bitmap(self, width: int, height: int, format: BitmapFormat, mip_count: int, texels: bytes) -> None:
        self._write(lambda links: assets.write_bitmap(self.path, width, height, format, mip_count, texels, links))

    def write_material(self, material: Material) -> None:
        self._write(lambda links: assets.write_material(self.path, material, links))

    def write_mesh(self, mesh: Mesh) -> None:
        self._write(lambda links: assets.write_mesh(self.path, mesh, links))

    def write_font(self, font: Font) -> None:
        self._write(lambda links: assets.write_font(self.path, font, links))

    def write_script(self, name: str, source: str) -> None:
        self._write(lambda links: assets.write_script(self.path, name, source, links))

    def write_shader(self, stage: ShaderStage, format: ShaderFormat, bytecode: bytes) -> None:
        self._write(lambda links: assets.write_shader(self.path, stage, format, bytecode, links))

    def write_level(self, max_actors: int, actor_count: int, components: Sequence[LevelComponent]) -> None:
        self._write(lambda links: assets.write_level(self.path, max_actors, actor_count, components, links))

    def _write(self, save: Callable[[Links], SaveResult]) -> None:
        context = self._context
        location = SourceLocation(context.task.source)

        if self.output.path in context.records:
            raise error("CK9001", f"{self.output.path} was written twice", location)

        try:
            result = save(Links(tuple(sorted(self._dependencies)), tuple(sorted(self._streamed))))
        except NativeError as exception:
            raise error("CK4001", f"{self.output.path}: {exception}", location) from exception

        data = self.path.read_bytes()
        context.records[self.output.path] = OutputRecord(self.output.path, hash_name(self.output.path), len(data), digest_bytes(data))
        context.results[self.output.path] = result


class CompilationContext:
    def __init__(
        self,
        task: CompilationTask,
        target: Target,
        rules: Rules,
        cache: CompilationCache,
        root: Path,
        index: Mapping[str, tuple[AssetKind, str]],
        compiler: AssetCompiler,
        declared: Sequence[Output],
        schema: Schema | None,
        schema_path: Path | None,
    ) -> None:
        self.task = task
        self.target = target
        self.rules = rules
        self.root = root
        self.index = index
        self.schema = schema
        self.schema_path = schema_path
        self.dependencies: dict[str, str] = {}
        self.references: set[str] = set()
        self.records: dict[str, OutputRecord] = {}
        self.results: dict[str, SaveResult] = {}
        self.diagnostics: list[Diagnostic] = []
        self.tool_duration = 0.0
        self._cache = cache
        self._compiler = compiler
        self._declared = frozenset(declared)

    def read(self, path: Path) -> bytes:
        data = path.read_bytes()

        if path != self.task.source:
            self.dependencies[str(path)] = digest_bytes(data)

        return data

    def depend(self, path: Path) -> None:
        if path != self.task.source:
            self.dependencies[str(path)] = self._cache.digest(path)

    def settings(self, defaults: T) -> T:
        return self.rules.resolve(self.task.relative, self._compiler.section, defaults)

    def tool(self, name: str) -> ExternalTool:
        if name not in self._compiler.tools:
            raise error("CK9001", f"{self._compiler.name} does not declare the tool {name}", SourceLocation(self.task.source))

        return self._compiler.find_tool(name)

    def run(self, tool: ExternalTool, arguments: Sequence[str | Path], cwd: Path | None = None) -> None:
        self.tool_duration += process.run(tool, arguments, cwd)

    def begin(self, output: Output) -> AssetBuilder:
        if output not in self._declared:
            raise error("CK9001", f"{output.path} is not an output the compiler declared", SourceLocation(self.task.source))

        return AssetBuilder(self, output)

    def warn(self, code: str, message: str, location: SourceLocation | None = None) -> None:
        self.diagnostics.append(Diagnostic(Severity.WARNING, code, message, location))

    def temporary_directory(self) -> ContextManager[Path]:
        return _temporary_directory()


@contextmanager
def _temporary_directory() -> Iterator[Path]:
    with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as directory:
        yield Path(directory)


class AssetCompiler(Tool):
    version: ClassVar[int]
    patterns: ClassVar[tuple[str, ...]]
    companions: ClassVar[tuple[str, ...]] = ()
    section: ClassVar[str] = ""
    tools: ClassVar[tuple[str, ...]] = ()

    @abstractmethod
    def outputs(self, task: CompilationTask) -> Sequence[Output]: ...

    @abstractmethod
    def compile(self, task: CompilationTask, context: CompilationContext) -> None: ...

    def find_tool(self, name: str) -> ExternalTool:
        return process.find_tool(name)

    def configure(self, parser: argparse.ArgumentParser) -> None:
        Tool.registry[DRIVER_TOOL]().configure(parser)

    def run(self, arguments: argparse.Namespace) -> int:
        arguments.only = type(self)

        return Tool.registry[DRIVER_TOOL]().run(arguments)
