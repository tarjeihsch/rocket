"""Cooks a material description into a material asset."""

from __future__ import annotations

from collections.abc import Sequence
from typing import Any

from ..assets import ColorSpace, Material, MaterialMap
from ..compiler import AssetBuilder, AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..diagnostics import CompilationError, error
from ..document import Node, SourceDocument, parse
from ..materials import MAP_SLOTS

_COLOR_SPACES = {"linear": ColorSpace.LINEAR, "srgb": ColorSpace.SRGB}
_SCALARS = ("metallic", "roughness", "normal_scale", "occlusion_strength")
_VECTORS = {"base_color": 4, "emissive": 3}
_MAP_KEYS = ("bitmap", "color_space", "uv", "uv_scale")
_UV_SET_COUNT = 2


def _number(document: SourceDocument, node: Node) -> float:
    if isinstance(node.value, bool) or not isinstance(node.value, (int, float)):
        raise error("CK2012", "expected a number", document.location(node))

    return float(node.value)


def _numbers(document: SourceDocument, node: Node, count: int) -> tuple[float, ...]:
    if not isinstance(node.value, list) or len(node.value) != count:
        raise error("CK2012", f"expected an array of {count} numbers", document.location(node))

    return tuple(_number(document, item) for item in node.value)


def _object(document: SourceDocument, node: Node) -> Node:
    if not isinstance(node.value, dict):
        raise error("CK2012", "expected an object", document.location(node))

    return node


def _unknown(document: SourceDocument, key: str, node: Node) -> CompilationError:
    return error("CK2010", f"unknown field '{key}'", document.location(node))


def _map(document: SourceDocument, node: Node, builder: AssetBuilder) -> MaterialMap:
    _object(document, node)

    for key, child in node.items():
        if key not in _MAP_KEYS:
            raise _unknown(document, key, child)

    for key in ("bitmap", "color_space"):
        if key not in node:
            raise error("CK2012", f"a map needs '{key}'", document.location(node))

    bitmap = node["bitmap"]
    color_space = node["color_space"]

    if not isinstance(bitmap.value, str):
        raise error("CK2012", "expected a string", document.location(bitmap))

    if not isinstance(color_space.value, str) or color_space.value not in _COLOR_SPACES:
        raise error("CK2012", "expected 'linear' or 'srgb'", document.location(color_space))

    uv_set = node.get("uv")
    uv_scale = node.get("uv_scale")

    if uv_set is not None and (isinstance(uv_set.value, bool) or not isinstance(uv_set.value, int) or uv_set.value not in range(_UV_SET_COUNT)):
        raise error("CK2012", "expected 0 or 1", document.location(uv_set))

    return MaterialMap(
        bitmap=builder.reference(bitmap.value, AssetKind.BITMAP, document.location(bitmap), streamed=True),
        uv_set=0 if uv_set is None else uv_set.value,
        color_space=_COLOR_SPACES[color_space.value],
        uv_scale=1.0 if uv_scale is None else _number(document, uv_scale),
    )


class MaterialCompilationTool(AssetCompiler):
    version = 1
    patterns = (".material.json",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + AssetKind.MATERIAL.extension, AssetKind.MATERIAL)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        document = parse(context.read(task.source).decode("utf-8"), task.source)
        root = _object(document, document.root)
        builder = context.begin(self.outputs(task)[0])
        slots = {slot.field for slot in MAP_SLOTS}
        values: dict[str, Any] = {}

        for key, node in root.items():
            if key in _SCALARS:
                values[key] = _number(document, node)
            elif key in _VECTORS:
                values[key] = _numbers(document, node, _VECTORS[key])
            elif key in slots:
                values[key] = _map(document, node, builder)
            else:
                raise _unknown(document, key, node)

        builder.write_material(Material(**values))
