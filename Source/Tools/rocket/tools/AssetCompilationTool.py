"""Cooks every authored asset under a source root into the cooked folder."""

from __future__ import annotations

import argparse

from ..driver import add_arguments, run_driver
from ..tool import Tool


class AssetCompilationTool(Tool):
    def configure(self, parser: argparse.ArgumentParser) -> None:
        add_arguments(parser)

    def run(self, arguments: argparse.Namespace) -> int:
        return run_driver(arguments)
