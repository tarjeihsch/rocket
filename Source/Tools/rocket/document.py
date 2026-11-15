from __future__ import annotations

import re
from bisect import bisect_right
from collections.abc import Iterable
from dataclasses import dataclass
from json.decoder import JSONDecodeError, scanstring
from pathlib import Path
from typing import Any

from .diagnostics import CompilationError, SourceLocation, error

_NUMBER = re.compile(r"-?(?:0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?")
_LITERAL = re.compile(r"true|false|null")
_LITERALS = {"true": True, "false": False, "null": None}


@dataclass(frozen=True, slots=True)
class Node:
    value: dict[str, Node] | list[Node] | str | int | float | bool | None
    line: int
    column: int

    def __getitem__(self, key: str | int) -> Node:
        if isinstance(self.value, dict) and isinstance(key, str):
            return self.value[key]

        if isinstance(self.value, list) and isinstance(key, int):
            return self.value[key]

        raise KeyError(key)

    def __contains__(self, key: str) -> bool:
        return isinstance(self.value, dict) and key in self.value

    def get(self, key: str) -> Node | None:
        return self.value.get(key) if isinstance(self.value, dict) else None

    def items(self) -> Iterable[tuple[str, Node]]:
        return self.value.items() if isinstance(self.value, dict) else ()

    def plain(self) -> Any:
        if isinstance(self.value, dict):
            return {key: node.plain() for key, node in self.value.items()}

        if isinstance(self.value, list):
            return [node.plain() for node in self.value]

        return self.value


@dataclass(frozen=True, slots=True)
class SourceDocument:
    path: Path
    root: Node

    def location(self, node: Node) -> SourceLocation:
        return SourceLocation(self.path, node.line, node.column)


class _Reader:
    def __init__(self, text: str, path: Path) -> None:
        self.text = text
        self.path = path
        self.offset = 0
        self.starts = [0] + [match.end() for match in re.finditer("\n", text)]

    def position(self, offset: int) -> tuple[int, int]:
        line = bisect_right(self.starts, offset)

        return line, offset - self.starts[line - 1] + 1

    def fail(self, message: str, offset: int | None = None) -> CompilationError:
        line, column = self.position(self.offset if offset is None else offset)

        return error("CK2001", message, SourceLocation(self.path, line, column))

    def peek(self) -> str:
        return self.text[self.offset:self.offset + 1]

    def skip(self) -> None:
        while self.offset < len(self.text) and self.text[self.offset] in " \t\n\r":
            self.offset += 1

    def string(self) -> str:
        try:
            text, end = scanstring(self.text, self.offset + 1)
        except JSONDecodeError as exception:
            raise self.fail(exception.msg, exception.pos) from exception

        self.offset = end

        return text

    def value(self) -> Node:
        self.skip()

        line, column = self.position(self.offset)
        char = self.peek()
        value: Any

        if char == "":
            raise self.fail("unexpected end of file")
        elif char == "{":
            value = self.object()
        elif char == "[":
            value = self.array()
        elif char == '"':
            value = self.string()
        elif number := _NUMBER.match(self.text, self.offset):
            self.offset = number.end()
            value = float(number.group()) if number.group(1) or number.group(2) else int(number.group())
        elif literal := _LITERAL.match(self.text, self.offset):
            self.offset = literal.end()
            value = _LITERALS[literal.group()]
        else:
            raise self.fail(f"unexpected character {char!r}")

        return Node(value, line, column)

    def object(self) -> dict[str, Node]:
        self.offset += 1
        result: dict[str, Node] = {}

        self.skip()

        if self.peek() == "}":
            self.offset += 1

            return result

        while True:
            self.skip()

            if self.peek() != '"':
                raise self.fail("expected a string key")

            key = self.string()

            self.skip()

            if self.peek() != ":":
                raise self.fail("expected ':'")

            self.offset += 1
            result[key] = self.value()

            self.skip()

            char = self.peek()
            self.offset += 1

            if char == "}":
                return result

            if char != ",":
                raise self.fail("expected ',' or '}'", self.offset - 1)

    def array(self) -> list[Node]:
        self.offset += 1
        result: list[Node] = []

        self.skip()

        if self.peek() == "]":
            self.offset += 1

            return result

        while True:
            result.append(self.value())

            self.skip()

            char = self.peek()
            self.offset += 1

            if char == "]":
                return result

            if char != ",":
                raise self.fail("expected ',' or ']'", self.offset - 1)


def parse(text: str, path: Path) -> SourceDocument:
    reader = _Reader(text, path)
    root = reader.value()

    reader.skip()

    if reader.offset != len(text):
        raise reader.fail("unexpected data after the document")

    return SourceDocument(path, root)
