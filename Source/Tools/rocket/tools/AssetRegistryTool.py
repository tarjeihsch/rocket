"""Rewrites Assets.manifest from the cooked files of a folder."""

from __future__ import annotations

import argparse
from pathlib import Path

from .. import assets
from .._native import NativeError
from ..core import AssetKind, cooked_path
from ..diagnostics import Diagnostic, Severity, SourceLocation, TerminalSink
from ..driver import MANIFEST_FILE
from ..tool import Tool


class AssetRegistryTool(Tool):
    def configure(self, parser: argparse.ArgumentParser) -> None:
        parser.add_argument("--output", type=Path, required=True, help="cooked root")

    def run(self, arguments: argparse.Namespace) -> int:
        output = arguments.output.resolve()
        paths = sorted(
            cooked_path(path.relative_to(output).as_posix())
            for path in output.rglob("*")
            if path.is_file() and AssetKind.of(path.name) is not None
        )

        try:
            assets.write_registry(output, paths)
        except NativeError as exception:
            TerminalSink().diagnostic(Diagnostic(Severity.ERROR, "CK5002", str(exception), SourceLocation(output / MANIFEST_FILE)))

            return 1

        return 0
