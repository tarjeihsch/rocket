from __future__ import annotations

import argparse
import importlib
import importlib.util
import sys
from abc import ABC, abstractmethod
from collections.abc import Sequence
from pathlib import Path
from typing import ClassVar

from .diagnostics import CompilationError, TerminalSink, error


def _is_abstract(cls: type) -> bool:
    return any(getattr(getattr(cls, name, None), "__isabstractmethod__", False) for name in dir(cls))


class Tool(ABC):
    name: ClassVar[str]
    registry: ClassVar[dict[str, type[Tool]]] = {}

    def __init_subclass__(cls) -> None:
        super().__init_subclass__()
        cls.name = cls.__name__

        if not _is_abstract(cls):
            Tool.registry[cls.name] = cls

    def configure(self, parser: argparse.ArgumentParser) -> None:
        pass

    @abstractmethod
    def run(self, arguments: argparse.Namespace) -> int: ...


def describe(tool: type[Tool]) -> str:
    return (sys.modules[tool.__module__].__doc__ or "").strip()


def load_plugins(directories: Sequence[Path]) -> None:
    for directory in directories:
        for path in sorted(directory.glob("*.py")):
            name = f"rocket.plugins.{path.stem}"
            spec = importlib.util.spec_from_file_location(name, path)

            if spec is None or spec.loader is None:
                raise error("CK9001", f"cannot load the plugin {path}")

            module = importlib.util.module_from_spec(spec)
            sys.modules[name] = module
            spec.loader.exec_module(module)


def _parser() -> argparse.ArgumentParser:
    parser = argparse.ArgumentParser(prog="rocket", description="Rocket tools. Run one with: python -m rocket <Tool> [arguments]")
    subparsers = parser.add_subparsers(title="tools", metavar="Tool")

    for name in sorted(Tool.registry):
        tool_class = Tool.registry[name]
        description = describe(tool_class)
        subparser = subparsers.add_parser(name, help=description, description=description)
        subparser.set_defaults(tool_class=tool_class)
        tool_class().configure(subparser)

    return parser


def main(argv: Sequence[str] | None = None) -> int:
    importlib.import_module(f"{__package__}.tools")

    arguments = list(sys.argv[1:] if argv is None else argv)
    preliminary = argparse.ArgumentParser(add_help=False, allow_abbrev=False)
    preliminary.add_argument("--plugin-dir", action="append", type=Path, default=[])
    known, _ = preliminary.parse_known_args(arguments)

    try:
        load_plugins(known.plugin_dir)

        parser = _parser()
        parsed = parser.parse_args(arguments)
        tool_class = getattr(parsed, "tool_class", None)

        if tool_class is None:
            parser.print_help()

            return 0

        return tool_class().run(parsed)
    except CompilationError as exception:
        sink = TerminalSink()

        for diagnostic in exception.diagnostics:
            sink.diagnostic(diagnostic)

        return 1
