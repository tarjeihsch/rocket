from __future__ import annotations

import argparse
import re
from pathlib import Path

from .pipeline import Tool
from .types import error

TEMPLATE = Path(__file__).parent / "templates" / "Empty"
PREFIX = Path(__file__).resolve().parents[2]
NAME = re.compile(r"[A-Za-z][A-Za-z0-9_]*")


def create_project(output: Path, name: str, prefix: Path) -> None:
    if not NAME.fullmatch(name):
        raise error("CK9001", f"'{name}' is not a project name, which starts with a letter and has only letters, digits and underscores")

    if output.exists() and any(output.iterdir()):
        raise error("CK9001", f"{output} is not empty")

    tokens = {"{{Name}}": name, "{{RocketPrefix}}": prefix.as_posix()}

    # Bytes in and out, so every file keeps the line endings of the template.
    for source in (path for path in TEMPLATE.rglob("*") if path.is_file()):
        text = source.read_bytes().decode()

        for token, value in tokens.items():
            text = text.replace(token, value)

        target = output / source.relative_to(TEMPLATE)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(text.encode())


class ProjectCreationTool(Tool):
    """Creates an empty game on the Rocket it is run from: a Main program, a Game library and an Assets folder."""

    def configure(self, parser: argparse.ArgumentParser) -> None:
        parser.add_argument("--name", help="project name, asked for if left out")
        parser.add_argument("--output", type=Path, help="empty or new folder the project is created in, asked for if left out")

    def run(self, arguments: argparse.Namespace) -> int:
        if not (PREFIX / "cmake" / "RocketConfig.cmake").is_file():
            raise error("CK9001", f"{PREFIX} is not an installed Rocket, which the project builds against")

        name = arguments.name or input("Project name: ")
        output = arguments.output or Path(input("Output folder: "))

        create_project(output, name, PREFIX)
        print(f"Created {name} in {output.resolve()}")

        return 0
