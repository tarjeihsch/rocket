from __future__ import annotations

import argparse
import importlib.util
import sys
from pathlib import Path

from . import compilers, projects  # noqa: F401
from .pipeline import Tool
from .types import CompilationError


def load_plugins(directories: list[Path]) -> None:
    for directory in directories:
        for path in sorted(directory.glob("*.py")):
            spec = importlib.util.spec_from_file_location(f"rocket.plugins.{path.stem}", path)
            module = importlib.util.module_from_spec(spec)
            sys.modules[spec.name] = module
            spec.loader.exec_module(module)


def main(argv: list[str]) -> int:
    plugins = argparse.ArgumentParser(add_help=False)
    plugins.add_argument("--plugin-dir", action="append", type=Path, default=[])
    load_plugins(plugins.parse_known_args(argv)[0].plugin_dir)

    parser = argparse.ArgumentParser(prog="rocket", description="Rocket tools. Run one with: python -m rocket <Tool> [arguments]")
    subparsers = parser.add_subparsers(title="tools", metavar="Tool", dest="tool")

    for name, tool in sorted(Tool.registry.items()):
        tool().configure(subparsers.add_parser(name, help=tool.__doc__, description=tool.__doc__))

    arguments = parser.parse_args(argv)

    if arguments.tool is None:
        parser.print_help()
        return 0

    try:
        return Tool.registry[arguments.tool]().run(arguments)
    except CompilationError as exception:
        for diagnostic in exception.diagnostics:
            sys.stderr.write(f"rocket: error {diagnostic.code}: {diagnostic.message}\n")

        return 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
