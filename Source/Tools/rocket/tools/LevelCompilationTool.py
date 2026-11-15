"""Cooks a level description into a level asset, from the component schema the game exports."""

from __future__ import annotations

from collections.abc import Mapping, Sequence

import numpy as np

from ..assets import LevelComponent, quaternion_from_euler
from ..compiler import AssetBuilder, AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..diagnostics import SourceLocation, error
from ..document import Node, SourceDocument, parse
from ..schema import ComponentSchema, FieldSchema

_TYPES: Mapping[str, tuple[np.dtype, int]] = {
    "bool": (np.dtype(np.bool_), 1),
    "float": (np.dtype(np.float32), 1),
    "double": (np.dtype(np.float64), 1),
    "int8_t": (np.dtype(np.int8), 1),
    "int16_t": (np.dtype(np.int16), 1),
    "int32_t": (np.dtype(np.int32), 1),
    "int64_t": (np.dtype(np.int64), 1),
    "uint8_t": (np.dtype(np.uint8), 1),
    "uint16_t": (np.dtype(np.uint16), 1),
    "uint32_t": (np.dtype(np.uint32), 1),
    "uint64_t": (np.dtype(np.uint64), 1),
    "Vector2": (np.dtype(np.float32), 2),
    "Vector3": (np.dtype(np.float32), 3),
    "Vector4": (np.dtype(np.float32), 4),
    "LinearColor": (np.dtype(np.float32), 4),
    "Quaternion": (np.dtype(np.float32), 4),
}
_EULER_COUNT = 3


def _number(document: SourceDocument, node: Node) -> float:
    if isinstance(node.value, bool) or not isinstance(node.value, (int, float)):
        raise error("CK2012", "expected a number", document.location(node))

    return float(node.value)


def _numbers(document: SourceDocument, node: Node, counts: Sequence[int]) -> tuple[float, ...]:
    if not isinstance(node.value, list) or len(node.value) not in counts:
        expected = " or ".join(str(count) for count in counts)

        raise error("CK2012", f"expected an array of {expected} numbers", document.location(node))

    return tuple(_number(document, item) for item in node.value)


def _integer(document: SourceDocument, node: Node, field: FieldSchema, dtype: np.dtype, builder: AssetBuilder) -> int:
    if isinstance(node.value, str):
        if field.enumerators:
            if node.value not in field.enumerators:
                raise error("CK2012", f"'{node.value}' is not one of {', '.join(field.enumerators)}", document.location(node))

            return field.enumerators.index(node.value)

        if dtype == np.dtype(np.uint64):
            kind = AssetKind.of(node.value)

            if kind is None:
                raise error("CK1002", f"{node.value} is not the path of a cooked asset", document.location(node))

            return builder.reference(node.value, kind, document.location(node))

    limits = np.iinfo(dtype)

    if isinstance(node.value, bool) or not isinstance(node.value, int) or not limits.min <= node.value <= limits.max:
        raise error("CK2012", f"expected an integer from {limits.min} to {limits.max}", document.location(node))

    return node.value


def _field(document: SourceDocument, node: Node, field: FieldSchema, builder: AssetBuilder) -> bytes:
    entry = _TYPES.get(field.type)

    if entry is None:
        raise error("CK9001", f"the field {field.name} has the type {field.type}, which the level compiler does not know", document.location(node))

    dtype, count = entry
    values: Sequence[float | int | bool]

    if field.type == "bool":
        if not isinstance(node.value, bool):
            raise error("CK2012", "expected true or false", document.location(node))

        values = [node.value]
    elif dtype.kind in "iu":
        values = [_integer(document, node, field, dtype, builder)]
    elif field.type == "Quaternion":
        numbers = _numbers(document, node, (_EULER_COUNT, count))
        values = quaternion_from_euler((numbers[0], numbers[1], numbers[2])) if len(numbers) == _EULER_COUNT else numbers
    elif count == 1:
        values = [_number(document, node)]
    else:
        values = _numbers(document, node, (count,))

    with np.errstate(over="ignore"):
        array = np.array(values, dtype)

    if dtype.kind == "f" and not np.isfinite(array).all():
        raise error("CK2012", f"a value does not fit {field.type}", document.location(node))

    return array.tobytes()


def _holder(document: SourceDocument, node: Node, component: ComponentSchema, builder: AssetBuilder) -> bytes:
    if not isinstance(node.value, dict):
        raise error("CK2012", "expected an object", document.location(node))

    data = bytearray(component.initial)

    for key, child in node.items():
        field = component.fields.get(key)

        if field is None:
            raise error("CK2010", f"unknown field '{key}' of the component '{component.name}'", document.location(child))

        encoded = _field(document, child, field, builder)

        if field.offset + len(encoded) > component.stride:
            raise error("CK9001", f"the field {field.name} does not fit the {component.stride} bytes of {component.name}", document.location(child))

        data[field.offset:field.offset + len(encoded)] = encoded

    return bytes(data)


class LevelCompilationTool(AssetCompiler):
    version = 1
    patterns = (".level.json",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + AssetKind.LEVEL.extension, AssetKind.LEVEL)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        schema = context.schema

        if schema is None or context.schema_path is None:
            raise error("CK2003", "levels need --schema", SourceLocation(task.source))

        context.depend(context.schema_path)

        document = parse(context.read(task.source).decode("utf-8"), task.source)
        root = document.root

        if not isinstance(root.value, dict):
            raise error("CK2012", "expected an object", document.location(root))

        for key, node in root.items():
            if key not in ("version", "actors"):
                raise error("CK2010", f"unknown field '{key}'", document.location(node))

        version = root.get("version")

        if version is not None and (isinstance(version.value, bool) or not isinstance(version.value, int)):
            raise error("CK2012", "expected an integer", document.location(version))

        actors = root.get("actors")

        if actors is None or not isinstance(actors.value, list):
            raise error("CK2012", "a level needs an array of actors", document.location(root if actors is None else actors))

        if len(actors.value) > schema.max_actors:
            raise error("CK2012", f"the level has {len(actors.value)} actors, and the game holds {schema.max_actors}", document.location(actors))

        builder = context.begin(self.outputs(task)[0])
        holders: dict[str, list[int]] = {name: [] for name in schema.components}
        rows: dict[str, list[bytes]] = {name: [] for name in schema.components}

        for actor, actor_node in enumerate(actors.value):
            if not isinstance(actor_node.value, dict):
                raise error("CK2012", "expected an object", document.location(actor_node))

            for key, node in actor_node.items():
                if key == "id":
                    continue

                component = schema.components.get(key)

                if component is None:
                    context.warn("CK2011", f"unknown component '{key}', which is ignored", document.location(node))

                    continue

                if len(holders[key]) == component.capacity:
                    raise error("CK2012", f"more than the {component.capacity} actors the game holds of the component '{key}'", document.location(node))

                holders[key].append(actor)
                rows[key].append(_holder(document, node, component, builder))

        builder.write_level(schema.max_actors, len(actors.value), [
            LevelComponent(
                component.hash,
                component.stride,
                np.array(holders[name], np.uint32),
                np.frombuffer(b"".join(rows[name]), np.uint8),
            )
            for name, component in schema.components.items()
        ])
