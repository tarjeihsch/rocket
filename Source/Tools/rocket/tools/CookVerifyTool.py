"""Compares two cooked trees and reports every difference without writing anything."""

from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np

from ..diagnostics import Diagnostic, Severity, SourceLocation, TerminalSink
from ..driver import MANIFEST_FILE
from ..tool import Tool

_FLOAT_KINDS = (".model", ".level")


def _files(root: Path, registry: bool) -> dict[str, Path]:
    return {
        path.relative_to(root).as_posix(): path
        for path in sorted(root.rglob("*"))
        if path.is_file() and (registry or path.name != MANIFEST_FILE)
    }


def _ordered(bits: np.ndarray) -> np.ndarray:
    wide = bits.astype(np.int64)

    return np.where(wide < 0, -(2**31) - wide, wide)


def _float_difference(first: bytes, second: bytes, offset: int) -> str:
    start = offset // 4 * 4
    words = (min(len(first), len(second)) - start) // 4

    if words <= 0:
        return ""

    left = np.frombuffer(first, dtype=np.int32, count=words, offset=start)
    right = np.frombuffer(second, dtype=np.int32, count=words, offset=start)
    differing = int(np.count_nonzero(left != right))
    ulps = int(np.abs(_ordered(left) - _ordered(right)).max())

    return f"; as float32 from byte {start}: {differing} of {words} words differ, largest difference {ulps} ulps"


def _compare(first: bytes, second: bytes, extension: str) -> str:
    left = np.frombuffer(first, dtype=np.uint8)
    right = np.frombuffer(second, dtype=np.uint8)
    common = min(len(left), len(right))
    forward = np.flatnonzero(left[:common] != right[:common])
    offset = int(forward[0]) if forward.size else common
    backward = np.flatnonzero(left[::-1][:common] != right[::-1][:common])
    suffix = int(backward[0]) if backward.size else common
    message = f"first difference at byte {offset}, sizes {len(first)} and {len(second)}, {suffix} trailing bytes equal"

    if extension in _FLOAT_KINDS:
        message += _float_difference(first, second, offset)

    return message


class CookVerifyTool(Tool):
    def configure(self, parser: argparse.ArgumentParser) -> None:
        parser.add_argument("--baseline", type=Path, required=True, help="cooked tree to compare against")
        parser.add_argument("--cooked", type=Path, required=True, help="cooked tree under test")
        parser.add_argument("--registry", action="store_true", help="also compare Assets.manifest")
        parser.add_argument("--shaders", type=Path, help="directory of X.<stage>.spv files the cooked Shaders/X.<stage>.shader must end with")

    def run(self, arguments: argparse.Namespace) -> int:
        sink = TerminalSink()
        failures = 0
        passed = 0

        def fail(message: str, path: Path) -> None:
            nonlocal failures
            failures += 1
            sink.diagnostic(Diagnostic(Severity.ERROR, "", message, SourceLocation(path)))

        baseline = _files(arguments.baseline, arguments.registry)
        cooked = _files(arguments.cooked, arguments.registry)

        for name in sorted(baseline.keys() - cooked.keys()):
            fail(f"{name} exists only in the baseline", baseline[name])

        for name in sorted(cooked.keys() - baseline.keys()):
            fail(f"{name} exists only in the cooked tree", cooked[name])

        for name in sorted(baseline.keys() & cooked.keys()):
            first = baseline[name].read_bytes()
            second = cooked[name].read_bytes()

            if first == second:
                passed += 1
            else:
                fail(_compare(first, second, Path(name).suffix), cooked[name])

        if arguments.shaders is not None:
            for spv in sorted(arguments.shaders.rglob("*.spv")):
                shader = arguments.cooked / "Shaders" / spv.relative_to(arguments.shaders).with_suffix(".shader")

                if not shader.is_file():
                    fail(f"{shader.name} is missing for {spv.name}", shader)
                elif shader.read_bytes().endswith(spv.read_bytes()):
                    passed += 1
                else:
                    fail(f"{shader.name} does not end with the bytes of {spv.name}", shader)

        sink.diagnostic(Diagnostic(Severity.INFO, "", f"{passed} passed, {failures} failed"))

        return 0 if failures == 0 else 1
