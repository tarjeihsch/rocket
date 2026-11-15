from __future__ import annotations

import json
from collections.abc import Collection, Mapping
from dataclasses import dataclass, field, fields, replace
from pathlib import Path, PurePosixPath
from typing import Any, ClassVar, Protocol, TypeVar

from .core import digest_bytes
from .diagnostics import CompilationError, Diagnostic, Severity, SourceLocation, error
from .document import Node, SourceDocument, parse


class _Dataclass(Protocol):
    __dataclass_fields__: ClassVar[dict[str, Any]]


T = TypeVar("T", bound=_Dataclass)

RULES_FILE = "AssetRules.json"


@dataclass(frozen=True, slots=True)
class Setting:
    value: Any
    location: SourceLocation


@dataclass(frozen=True, slots=True)
class Rules:
    roots: tuple[str, ...]
    rules: tuple[tuple[str, Mapping[str, Mapping[str, Any]]], ...]
    sections: Mapping[str, SourceLocation] = field(default_factory=dict)

    def overrides(self, relative: PurePosixPath, section: str) -> dict[str, Setting]:
        merged: dict[str, Setting] = {}

        for pattern, sections in self.rules:
            if section in sections and relative.full_match(pattern):
                merged.update(sections[section])

        return merged

    def resolve(self, relative: PurePosixPath, section: str, defaults: T) -> T:
        names = {item.name for item in fields(defaults)}
        changes: dict[str, Any] = {}

        for key, setting in self.overrides(relative, section).items():
            if key not in names:
                raise error("CK2003", f"unknown setting '{key}' in section '{section}'", setting.location)

            changes[key] = _coerce(type(getattr(defaults, key)), key, setting)

        return replace(defaults, **changes)

    def fingerprint(self, relative: PurePosixPath, section: str) -> str:
        plain = {key: setting.value for key, setting in self.overrides(relative, section).items()}

        return digest_bytes(json.dumps(plain, sort_keys=True).encode("utf-8"))

    def check_sections(self, known: Collection[str]) -> None:
        unknown = [
            Diagnostic(Severity.ERROR, "CK2003", f"unknown settings section '{name}'", location)
            for name, location in self.sections.items()
            if name not in known
        ]

        if unknown:
            raise CompilationError(*unknown)


def _coerce(expected: type, key: str, setting: Setting) -> Any:
    value = setting.value

    if expected is float and type(value) is int:
        return float(value)

    if expected is tuple and type(value) is list:
        return tuple(value)

    if type(value) is not expected:
        raise error("CK2003", f"setting '{key}' must be {expected.__name__}", setting.location)

    return value


def _expect(document: SourceDocument, node: Node, kind: type, noun: str) -> Node:
    if not isinstance(node.value, kind):
        raise error("CK2003", f"expected {noun}", document.location(node))

    return node


def _list(document: SourceDocument, node: Node | None) -> list[Node]:
    if node is None:
        return []

    if not isinstance(node.value, list):
        raise error("CK2003", "expected an array", document.location(node))

    return node.value


def _text(document: SourceDocument, node: Node) -> str:
    if not isinstance(node.value, str):
        raise error("CK2003", "expected a string", document.location(node))

    return node.value


def load_rules(source_root: Path) -> Rules:
    path = source_root / RULES_FILE

    if not path.is_file():
        return Rules((), ())

    document = parse(path.read_text(encoding="utf-8"), path)
    root = _expect(document, document.root, dict, "an object")

    for key, node in root.items():
        if key not in ("roots", "rules"):
            raise error("CK2003", f"unknown key '{key}'", document.location(node))

    roots = tuple(_text(document, node) for node in _list(document, root.get("roots")))
    rules: list[tuple[str, Mapping[str, Mapping[str, Any]]]] = []
    sections: dict[str, SourceLocation] = {}

    for entry in _list(document, root.get("rules")):
        _expect(document, entry, dict, "an object")

        if "match" not in entry:
            raise error("CK2003", "a rule needs a 'match' glob", document.location(entry))

        pattern = _text(document, entry["match"])
        parts: dict[str, Mapping[str, Setting]] = {}

        for name, body in entry.items():
            if name == "match":
                continue

            _expect(document, body, dict, "an object")
            sections.setdefault(name, document.location(body))
            parts[name] = {key: Setting(node.plain(), document.location(node)) for key, node in body.items()}

        rules.append((pattern, parts))

    return Rules(roots, tuple(rules), sections)
