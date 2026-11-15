from __future__ import annotations

from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path
from typing import Any

from ._native import ffi, lib, string
from .diagnostics import SourceLocation, error


@dataclass(frozen=True, slots=True)
class FieldSchema:
    name: str
    type: str
    offset: int
    enumerators: tuple[str, ...]


@dataclass(frozen=True, slots=True)
class ComponentSchema:
    name: str
    hash: int
    stride: int
    capacity: int
    initial: bytes
    fields: Mapping[str, FieldSchema]


@dataclass(frozen=True, slots=True)
class Schema:
    max_actors: int
    components: Mapping[str, ComponentSchema]


def _text(pointer: Any) -> str:
    return ffi.string(pointer).decode("utf-8")


def load_schema(path: Path) -> Schema:
    handle = lib.Cook_ReadSchema(string(str(path)))

    if handle == ffi.NULL:
        raise error("CK2001", _text(lib.Cook_GetLastError()), SourceLocation(path))

    try:
        component = ffi.new("CookSchemaComponent *")
        field = ffi.new("CookSchemaField *")
        components: dict[str, ComponentSchema] = {}

        for component_index in range(lib.Cook_GetSchemaComponentCount(handle)):
            lib.Cook_GetSchemaComponent(handle, component_index, component)
            fields: dict[str, FieldSchema] = {}

            for field_index in range(component.field_count):
                lib.Cook_GetSchemaField(handle, component_index, field_index, field)
                enumerators = tuple(
                    _text(lib.Cook_GetSchemaEnumerator(handle, component_index, field_index, enumerator))
                    for enumerator in range(field.enumerator_count)
                )
                name = _text(field.name)
                fields[name] = FieldSchema(name, _text(field.type), field.offset, enumerators)

            name = _text(component.name)
            initial = bytes(ffi.buffer(component.initial, component.stride)) if component.stride else b""
            components[name] = ComponentSchema(name, component.hash, component.stride, component.capacity, initial, fields)

        return Schema(lib.Cook_GetSchemaMaxActors(handle), components)
    finally:
        lib.Cook_FreeSchema(handle)
