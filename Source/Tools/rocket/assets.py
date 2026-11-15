from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass
from enum import IntEnum
from pathlib import Path
from typing import Any

import numpy as np
from numpy.typing import NDArray

from ._native import check, ffi, lib, string
from .core import SaveResult

_CTYPES = {
    np.dtype(np.float32): "float[]",
    np.dtype(np.float64): "double[]",
    np.dtype(np.uint32): "uint32_t[]",
    np.dtype(np.uint8): "uint8_t[]",
}


@dataclass(frozen=True, slots=True)
class Links:
    dependencies: tuple[int, ...] = ()
    streamed: tuple[int, ...] = ()


class BitmapFormat(IntEnum):
    RGBA8 = 0
    BC5 = 1
    BC7 = 2


class ColorSpace(IntEnum):
    LINEAR = 0
    SRGB = 1


class ShaderStage(IntEnum):
    VERTEX = 0
    FRAGMENT = 1
    COMPUTE = 2


class ShaderFormat(IntEnum):
    SPIRV = 0
    DXIL = 1


@dataclass(frozen=True, slots=True)
class MaterialMap:
    bitmap: int = 0
    uv_set: int = 0
    color_space: ColorSpace = ColorSpace.LINEAR
    uv_scale: float = 1.0


@dataclass(frozen=True, slots=True)
class Material:
    base_color: tuple[float, float, float, float] = (1.0, 1.0, 1.0, 1.0)
    emissive: tuple[float, float, float] = (0.0, 0.0, 0.0)
    metallic: float = 1.0
    roughness: float = 1.0
    normal_scale: float = 1.0
    occlusion_strength: float = 1.0
    base_color_map: MaterialMap = MaterialMap()
    metallic_roughness_map: MaterialMap = MaterialMap()
    normal_map: MaterialMap = MaterialMap()
    occlusion_map: MaterialMap = MaterialMap()
    emissive_map: MaterialMap = MaterialMap()


@dataclass(frozen=True, slots=True)
class Submesh:
    first_index: int
    index_count: int
    material_slot: int


@dataclass(frozen=True, slots=True)
class MaterialSlot:
    name: int
    material: int


@dataclass(frozen=True, slots=True)
class Mesh:
    positions: NDArray[np.float32]
    normals: NDArray[np.float32]
    colors: NDArray[np.uint32]
    uv0: NDArray[np.float32]
    uv1: NDArray[np.float32]
    tangents: NDArray[np.float32]
    indices: NDArray[np.uint32]
    submeshes: tuple[Submesh, ...]
    material_slots: tuple[MaterialSlot, ...]


@dataclass(frozen=True, slots=True)
class FontGlyph:
    unicode: int
    advance: float
    plane_bounds: tuple[float, float, float, float]
    atlas_bounds: tuple[float, float, float, float]


@dataclass(frozen=True, slots=True)
class Font:
    atlas: int
    width: float
    height: float
    scale: float
    range: float
    line_height: float
    ascender: float
    descender: float
    underline_y: float
    underline_thickness: float
    glyphs: tuple[FontGlyph, ...]


@dataclass(frozen=True, slots=True)
class LevelComponent:
    hash: int
    stride: int
    actors: NDArray[np.uint32]
    data: NDArray[np.uint8]


def _buffer(name: str, array: NDArray[Any], dtype: type, shape: tuple[int | None, ...], writable: bool = False) -> Any:
    expected = np.dtype(dtype)
    matches = array.dtype == expected and array.flags.c_contiguous and array.ndim == len(shape) and all(
        size is None or size == actual for size, actual in zip(shape, array.shape)
    )

    if not matches:
        raise ValueError(f"{name} must be a C-contiguous {expected} array of shape {shape}, not {array.dtype} {array.shape}")

    return ffi.from_buffer(_CTYPES[expected], array, require_writable=writable)


def _save(function: Any, path: Path, links: Links, *arguments: Any) -> SaveResult:
    dependencies = ffi.new("uint64_t[]", list(links.dependencies))
    streamed = ffi.new("uint64_t[]", list(links.streamed))
    native = ffi.new("CookLinks *", {
        "dependencies": dependencies,
        "dependency_count": len(links.dependencies),
        "streamed_dependencies": streamed,
        "streamed_dependency_count": len(links.streamed),
    })

    return check(function(string(str(path)), *arguments, native))


def _map(value: MaterialMap) -> dict[str, Any]:
    return {"bitmap": value.bitmap, "uv_scale": value.uv_scale, "uv_set": value.uv_set, "color_space": int(value.color_space)}


def font_glyph_range() -> tuple[int, int]:
    first = ffi.new("uint32_t *")
    count = ffi.new("uint32_t *")

    lib.Cook_GetFontGlyphRange(first, count)

    return int(first[0]), int(count[0])


def write_bitmap(path: Path, width: int, height: int, format: BitmapFormat, mip_count: int, texels: bytes, links: Links) -> SaveResult:
    native = ffi.new("CookBitmap *", {
        "width": width,
        "height": height,
        "format": int(format),
        "mip_count": mip_count,
        "texels": ffi.from_buffer("uint8_t[]", texels),
        "texel_size": len(texels),
    })

    return _save(lib.Cook_WriteBitmap, path, links, native)


def write_material(path: Path, material: Material, links: Links) -> SaveResult:
    native = ffi.new("CookMaterial *", {
        "base_color": material.base_color,
        "emissive": material.emissive,
        "metallic": material.metallic,
        "roughness": material.roughness,
        "normal_scale": material.normal_scale,
        "occlusion_strength": material.occlusion_strength,
        "base_color_map": _map(material.base_color_map),
        "metallic_roughness_map": _map(material.metallic_roughness_map),
        "normal_map": _map(material.normal_map),
        "occlusion_map": _map(material.occlusion_map),
        "emissive_map": _map(material.emissive_map),
    })

    return _save(lib.Cook_WriteMaterial, path, links, native)


def write_mesh(path: Path, mesh: Mesh, links: Links) -> SaveResult:
    count = mesh.positions.shape[0]
    indices = _buffer("indices", mesh.indices, np.uint32, (None,))
    submeshes = ffi.new("CookSubmesh[]", [(item.first_index, item.index_count, item.material_slot) for item in mesh.submeshes])
    slots = ffi.new("CookMaterialSlot[]", [(item.name, item.material) for item in mesh.material_slots])
    native = ffi.new("CookMesh *", {
        "vertex_count": count,
        "positions": _buffer("positions", mesh.positions, np.float32, (count, 3)),
        "normals": _buffer("normals", mesh.normals, np.float32, (count, 3)),
        "colors": _buffer("colors", mesh.colors, np.uint32, (count,)),
        "uv0": _buffer("uv0", mesh.uv0, np.float32, (count, 2)),
        "uv1": _buffer("uv1", mesh.uv1, np.float32, (count, 2)),
        "tangents": _buffer("tangents", mesh.tangents, np.float32, (count, 4)),
        "index_count": mesh.indices.shape[0],
        "indices": indices,
        "submesh_count": len(mesh.submeshes),
        "submeshes": submeshes,
        "material_slot_count": len(mesh.material_slots),
        "material_slots": slots,
    })

    return _save(lib.Cook_WriteMesh, path, links, native)


def write_font(path: Path, font: Font, links: Links) -> SaveResult:
    glyphs = ffi.new("CookFontGlyph[]", [
        {"unicode": glyph.unicode, "advance": glyph.advance, "plane_bounds": glyph.plane_bounds, "atlas_bounds": glyph.atlas_bounds}
        for glyph in font.glyphs
    ])
    native = ffi.new("CookFont *", {
        "atlas": font.atlas,
        "width": font.width,
        "height": font.height,
        "scale": font.scale,
        "range": font.range,
        "line_height": font.line_height,
        "ascender": font.ascender,
        "descender": font.descender,
        "underline_y": font.underline_y,
        "underline_thickness": font.underline_thickness,
        "glyphs": glyphs,
        "glyph_count": len(font.glyphs),
    })

    return _save(lib.Cook_WriteFont, path, links, native)


def write_script(path: Path, name: str, source: str, links: Links) -> SaveResult:
    data = source.encode("utf-8")

    return _save(lib.Cook_WriteScript, path, links, string(name), data, len(data))


def write_shader(path: Path, stage: ShaderStage, format: ShaderFormat, bytecode: bytes, links: Links) -> SaveResult:
    native = ffi.new("CookShader *", {
        "stage": int(stage),
        "format": int(format),
        "bytecode": ffi.from_buffer("uint8_t[]", bytecode),
        "bytecode_size": len(bytecode),
    })

    return _save(lib.Cook_WriteShader, path, links, native)


def write_level(path: Path, max_actors: int, actor_count: int, components: Sequence[LevelComponent], links: Links) -> SaveResult:
    actors = [_buffer("actors", component.actors, np.uint32, (None,)) for component in components]
    data = [_buffer("data", component.data, np.uint8, (None,)) for component in components]
    native = ffi.new("CookLevelComponent[]", [
        {"hash": component.hash, "stride": component.stride, "count": component.actors.shape[0], "actors": actors[index], "data": data[index]}
        for index, component in enumerate(components)
    ])

    return _save(lib.Cook_WriteLevel, path, links, max_actors, actor_count, native, len(components))


def write_registry(directory: Path, paths: Sequence[str]) -> SaveResult:
    native_paths = [string(path) for path in paths]
    array = ffi.new("const char*[]", native_paths)

    return check(lib.Cook_WriteRegistry(string(str(directory)), array, len(native_paths)))


def quaternion_from_euler(euler: tuple[float, float, float]) -> tuple[float, float, float, float]:
    quaternion = ffi.new("float[4]")

    lib.Cook_QuaternionFromEuler(ffi.new("double[3]", euler), quaternion)

    return quaternion[0], quaternion[1], quaternion[2], quaternion[3]


def generate_tangents(positions: NDArray[np.float64], normals: NDArray[np.float64], uvs: NDArray[np.float64], indices: NDArray[np.uint32]) -> NDArray[np.float64]:
    count = positions.shape[0]
    tangents = np.empty((count, 4), np.float64)

    lib.Cook_GenerateTangents(
        _buffer("positions", positions, np.float64, (count, 3)),
        _buffer("normals", normals, np.float64, (count, 3)),
        _buffer("uvs", uvs, np.float64, (count, 2)),
        count,
        _buffer("indices", indices, np.uint32, (None,)),
        indices.shape[0],
        _buffer("tangents", tangents, np.float64, (count, 4), writable=True),
    )

    return tangents


def encode_colors(colors: NDArray[np.float64]) -> NDArray[np.uint32]:
    if colors.ndim != 2 or colors.shape[1] not in (3, 4):
        raise ValueError(f"colors must have shape (n, 3) or (n, 4), not {colors.shape}")

    count = colors.shape[0]
    packed = np.empty(count, np.uint32)

    lib.Cook_EncodeColors(
        _buffer("colors", colors, np.float64, (count, None)),
        colors.shape[1],
        count,
        _buffer("packed", packed, np.uint32, (count,), writable=True),
    )

    return packed


def bleed_transparent_color(pixels: NDArray[np.uint8], passes: int = 32) -> None:
    height, width = pixels.shape[:2]

    lib.Cook_BleedTransparentColor(_buffer("pixels", pixels, np.uint8, (height, width, 4), writable=True), width, height, passes)
