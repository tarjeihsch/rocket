from __future__ import annotations

import functools
from collections.abc import Sequence
from enum import IntEnum
from pathlib import Path
from typing import Any

import cffi
import numpy as np
from numpy.typing import NDArray

from .types import AssetKind, AudioCompression, ComponentSchema, FieldSchema, Links, MAP_SLOTS, Material, Schema, ShaderFormat, ShaderStage, SourceLocation, error

PREFIX = Path(__file__).resolve().parents[2]


class NativeError(Exception):
    pass


class SaveResult(IntEnum):
    FAILED = 0
    WRITTEN = 1
    UNCHANGED = 2


def _open() -> tuple[cffi.FFI, Any]:
    headers = [Path(__file__).with_name(name) for name in ("AssetCompilerTypes.h", "AssetCompiler.h")]
    library = PREFIX / "bin" / "RocketAssetCompiler.dll"

    for path in (*headers, library):
        if not path.is_file():
            raise NativeError(f"expected {path}, which does not exist")

    ffi = cffi.FFI()

    for header in headers:
        lines = header.read_text(encoding="utf-8").splitlines()
        ffi.cdef("\n".join(line for line in lines if not line.lstrip().startswith("#")).replace("ASSET_COMPILER_API", ""))

    return ffi, ffi.dlopen(str(library))


ffi, lib = _open()


def _string(text: str) -> Any:
    return ffi.new("char[]", text.encode("utf-8"))


def _text(pointer: Any) -> str:
    return ffi.string(pointer).decode("utf-8")


def _check(result: int) -> SaveResult:
    if result == SaveResult.FAILED:
        raise NativeError(_text(lib.AssetCompiler_GetLastError()))

    return SaveResult(result)


_C_TYPES = {np.dtype(np.float32): "float[]", np.dtype(np.uint32): "uint32_t[]"}


def _array(array: NDArray[Any], dtype: type, width: int | None = None) -> Any:
    array = np.ascontiguousarray(array, dtype)

    if width is not None and (array.ndim != 2 or array.shape[1] != width):
        raise ValueError(f"expected an array of {width} columns, not {array.shape}")

    return ffi.from_buffer(_C_TYPES[array.dtype], array)


def _bytes(data: bytes) -> Any:
    return ffi.from_buffer("uint8_t[]", data)


def _links(links: Links) -> Any:
    dependencies = ffi.new("uint64_t[]", list(links.dependencies))
    streamed = ffi.new("uint64_t[]", list(links.streamed))
    native = ffi.new("AssetCompilerLinks *", (dependencies, len(links.dependencies), streamed, len(links.streamed)))

    return native, dependencies, streamed


def _save(function: Any, path: Path, links: Links, *arguments: Any) -> SaveResult:
    native, dependencies, streamed = _links(links)

    return _check(function(_string(str(path)), *arguments, native))


def hash_name(name: str) -> int:
    return int(lib.AssetCompiler_HashName(_string(name)))


@functools.cache
def asset_version(kind: AssetKind) -> int:
    version = lib.AssetCompiler_GetAssetVersion(_string(kind.type_name))

    if version == 0:
        raise NativeError(f"the asset compiler knows no asset type {kind.type_name}")

    return int(version)


def font_glyph_range() -> range:
    first = ffi.new("uint32_t *")
    count = ffi.new("uint32_t *")
    lib.AssetCompiler_GetFontGlyphRange(first, count)

    return range(first[0], first[0] + count[0])


def quaternion_from_euler(euler: Sequence[float]) -> tuple[float, ...]:
    quaternion = ffi.new("float[4]")
    lib.AssetCompiler_QuaternionFromEuler(ffi.new("double[3]", list(euler)), quaternion)

    return tuple(quaternion)


def write_bitmap(path: Path, width: int, height: int, format: int, mip_count: int, texels: bytes, flags: int, links: Links) -> SaveResult:
    buffer = _bytes(texels)
    native = ffi.new("AssetCompilerBitmap *", (width, height, format, mip_count, buffer, len(texels), flags))

    return _save(lib.AssetCompiler_WriteBitmap, path, links, native)


def write_material(path: Path, material: Material, links: Links) -> SaveResult:
    maps = [material.maps.get(slot.field) for slot in MAP_SLOTS]
    native = ffi.new("AssetCompilerMaterial *", {
        "base_color": material.base_color,
        "emissive": material.emissive,
        "metallic": material.metallic,
        "roughness": material.roughness,
        "normal_scale": material.normal_scale,
        "occlusion_strength": material.occlusion_strength,
        "maps": [(0, 1.0, 0, 0) if entry is None else (entry.bitmap, entry.uv_scale, entry.uv_set, int(entry.color_space)) for entry in maps],
    })

    return _save(lib.AssetCompiler_WriteMaterial, path, links, native)


def write_mesh(path: Path, streams: dict[str, NDArray[Any]], submeshes: Sequence[tuple[int, int, int]], slots: Sequence[tuple[int, int]], links: Links) -> SaveResult:
    buffers = {
        "positions": _array(streams["positions"], np.float32, 3),
        "normals": _array(streams["normals"], np.float32, 3),
        "colors": _array(streams["colors"], np.uint32),
        "uv0": _array(streams["uv0"], np.float32, 2),
        "uv1": _array(streams["uv1"], np.float32, 2),
        "tangents": _array(streams["tangents"], np.float32, 4),
        "indices": _array(streams["indices"], np.uint32),
    }
    native_submeshes = ffi.new("AssetCompilerSubmesh[]", list(submeshes))
    native_slots = ffi.new("AssetCompilerMaterialSlot[]", list(slots))
    native = ffi.new("AssetCompilerMesh *", {
        **buffers,
        "vertex_count": len(streams["positions"]),
        "index_count": len(streams["indices"]),
        "submesh_count": len(submeshes),
        "submeshes": native_submeshes,
        "material_slot_count": len(slots),
        "material_slots": native_slots,
    })

    return _save(lib.AssetCompiler_WriteMesh, path, links, native)


def write_font(path: Path, atlas: int, metrics: Sequence[float], glyphs: Sequence[tuple[Any, ...]], links: Links) -> SaveResult:
    native_glyphs = ffi.new("AssetCompilerGlyph[]", list(glyphs))
    native = ffi.new("AssetCompilerFont *", (atlas, list(metrics), native_glyphs, len(glyphs)))

    return _save(lib.AssetCompiler_WriteFont, path, links, native)


def write_shader(path: Path, stage: ShaderStage, format: ShaderFormat, bytecode: bytes, links: Links) -> SaveResult:
    buffer = _bytes(bytecode)
    native = ffi.new("AssetCompilerShader *", (int(stage), int(format), buffer, len(bytecode)))

    return _save(lib.AssetCompiler_WriteShader, path, links, native)


def write_audio_clip(path: Path, sample_rate: int, channel_count: int, samples: NDArray[np.int16], compression: AudioCompression, links: Links) -> SaveResult:
    buffer = ffi.from_buffer("int16_t[]", np.ascontiguousarray(samples, np.int16))
    native = ffi.new("AssetCompilerAudioClip *", (sample_rate, channel_count, len(samples) // channel_count, int(compression), buffer))

    return _save(lib.AssetCompiler_WriteAudioClip, path, links, native)


def write_script(path: Path, name: str, source: str, links: Links) -> SaveResult:
    data = source.encode("utf-8")

    return _save(lib.AssetCompiler_WriteScript, path, links, _string(name), data, len(data))


def write_level(path: Path, max_actors: int, actor_count: int, components: Sequence[tuple[int, int, NDArray[np.uint32], bytes]], links: Links) -> SaveResult:
    owners = [(_array(actors, np.uint32), _bytes(data)) for _, _, actors, data in components]
    native = ffi.new("AssetCompilerLevelComponent[]", [
        (hash, stride, len(actors), actor_buffer, data_buffer)
        for (hash, stride, actors, _), (actor_buffer, data_buffer) in zip(components, owners)
    ])

    return _save(lib.AssetCompiler_WriteLevel, path, links, max_actors, actor_count, native, len(components))


def write_registry(directory: Path, paths: Sequence[str]) -> SaveResult:
    strings = [_string(path) for path in paths]

    return _check(lib.AssetCompiler_WriteRegistry(_string(str(directory)), ffi.new("const char*[]", strings), len(strings)))


def write_package(directory: Path, package: Path) -> SaveResult:
    return _check(lib.AssetCompiler_WritePackage(_string(str(directory)), _string(str(package))))


def load_schema(path: Path) -> Schema:
    max_actors = ffi.new("uint32_t *")
    handle = lib.AssetCompiler_ReadSchema(_string(str(path)), max_actors)

    if handle == ffi.NULL:
        raise error("CK2001", _text(lib.AssetCompiler_GetLastError()), SourceLocation(path))

    try:
        component = ffi.new("AssetCompilerComponent *")
        field = ffi.new("AssetCompilerField *")
        components: dict[str, ComponentSchema] = {}
        index = 0

        while lib.AssetCompiler_GetComponent(handle, index, component):
            fields: dict[str, FieldSchema] = {}
            field_index = 0

            while lib.AssetCompiler_GetField(handle, index, field_index, field):
                enumerators = []

                while (name := lib.AssetCompiler_GetEnumerator(handle, index, field_index, len(enumerators))) != ffi.NULL:
                    enumerators.append(_text(name))

                fields[_text(field.name)] = FieldSchema(_text(field.name), _text(field.type), field.offset, tuple(enumerators))
                field_index += 1

            initial = bytes(ffi.buffer(component.initial, component.stride)) if component.stride else b""
            components[_text(component.name)] = ComponentSchema(_text(component.name), component.hash, component.stride, component.capacity, initial, fields)
            index += 1

        return Schema(max_actors[0], components)
    finally:
        lib.AssetCompiler_FreeSchema(handle)


class DirectoryWatch:
    def __init__(self, directory: Path) -> None:
        self._handle = ffi.gc(lib.AssetCompiler_BeginWatch(_string(str(directory))), lib.AssetCompiler_EndWatch)

    def poll(self) -> bool:
        return bool(lib.AssetCompiler_PollWatch(self._handle))
