from __future__ import annotations

import argparse
import re
from pathlib import Path

from .pipeline import Tool
from .types import error

_HERE = Path(__file__).resolve()
PREFIX = _HERE.parents[2]
TEMPLATES = next((parent / "Templates" for parent in _HERE.parents[2:4] if (parent / "Templates").is_dir()), PREFIX / "Templates")
NAME = re.compile(r"[A-Za-z][A-Za-z0-9_]*")


def available_templates(root: Path | None = None) -> dict[str, Path]:
    directory = TEMPLATES if root is None else root

    if not directory.is_dir():
        return {}

    return {path.name: path for path in sorted(directory.iterdir()) if path.is_dir() and not path.name.startswith(".")}


def create_project(output: Path, name: str, prefix: Path, template: str) -> None:
    if not NAME.fullmatch(name):
        raise error("CK9001", f"'{name}' is not a project name, which starts with a letter and has only letters, digits and underscores")

    if output.exists() and any(output.iterdir()):
        raise error("CK9001", f"{output} is not empty")

    templates = available_templates()

    if not templates:
        raise error("CK9001", f"no project templates found in {TEMPLATES}")

    if template not in templates:
        raise error("CK9001", f"unknown template '{template}', available templates: {', '.join(templates)}")

    source_root = templates[template]
    tokens = {"{{Name}}": name, "{{RocketPrefix}}": prefix.as_posix()}

    # Bytes in and out, so every file keeps the line endings of the template.
    for source in (path for path in source_root.rglob("*") if path.is_file()):
        data = source.read_bytes()

        try:
            text = data.decode()
        except UnicodeDecodeError:
            pass
        else:
            for token, value in tokens.items():
                text = text.replace(token, value)

            data = text.encode()

        target = output / source.relative_to(source_root)
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)


class ProjectCreationTool(Tool):
    """Creates a game project from a Rocket template: a Main program, a Game library and an Assets folder."""

    def configure(self, parser: argparse.ArgumentParser) -> None:
        templates = available_templates()
        parser.add_argument("--template", choices=sorted(templates) or None, help="project template, asked for if left out")
        parser.add_argument("--name", help="project name, asked for if left out")
        parser.add_argument("--output", type=Path, help="empty or new folder the project is created in, asked for if left out")

    def run(self, arguments: argparse.Namespace) -> int:
        if not (PREFIX / "cmake" / "RocketConfig.cmake").is_file():
            raise error("CK9001", f"{PREFIX} is not an installed Rocket, which the project builds against")

        templates = available_templates()

        if not templates:
            raise error("CK9001", f"no project templates found in {TEMPLATES}")

        template = arguments.template or input(f"Template ({', '.join(templates)}): ").strip()
        name = arguments.name or input("Project name: ")
        output = arguments.output or Path(input("Output folder: "))

        create_project(output, name, PREFIX, template)
        print(f"Created {name} from {template} in {output.resolve()}")

        return 0
