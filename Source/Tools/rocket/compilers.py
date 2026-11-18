from __future__ import annotations

import io
import re
import wave
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np

from . import native
from .pipeline import AssetBuilder, AssetCompiler, CompilationContext
from .types import (MAP_SLOTS, AssetKind, AudioCompression, BitmapFlags, BitmapFormat, ColorSpace, CompilationTask, ComponentSchema, FieldSchema, Material, MaterialMap, Output,
                    ShaderFormat, ShaderStage, SourceLocation, error)
from .utils import ExternalTool, Glb, Node, SourceDocument, bleed, compress, encode_colors, find_tool, generate_tangents, load_rgba, parse_json, read_font_layout, read_glb, read_glb_json


def _single(task: CompilationTask, kind: AssetKind) -> list[Output]:
    return [Output(task.stem + kind.extension, kind)]


def _object(document: SourceDocument, node: Node, keys: Sequence[str] = ()) -> Node:
    if not isinstance(node.value, dict):
        raise document.fail("CK2012", "expected an object", node)

    for key, child in node.items() if keys else ():
        if key not in keys:
            raise document.fail("CK2010", f"unknown field '{key}'", child)

    return node


def _number(document: SourceDocument, node: Node) -> float:
    if isinstance(node.value, bool) or not isinstance(node.value, (int, float)):
        raise document.fail("CK2012", "expected a number", node)

    return float(node.value)


def _numbers(document: SourceDocument, node: Node, counts: Sequence[int]) -> tuple[float, ...]:
    if not isinstance(node.value, list) or len(node.value) not in counts:
        raise document.fail("CK2012", f"expected an array of {' or '.join(map(str, counts))} numbers", node)

    return tuple(_number(document, item) for item in node.value)


class ScriptCompilationTool(AssetCompiler):
    version = 1
    patterns = (".lua",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return _single(task, AssetKind.SCRIPT)

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        try:
            source = context.read(task.source).decode("utf-8-sig")
        except UnicodeDecodeError as exception:
            raise error("CK2001", f"the script is not valid UTF-8: {exception}", SourceLocation(task.source)) from exception

        builder = context.begin(self.outputs(task)[0])
        builder.write(native.write_script, str(task.relative), source)


_COLOR_SPACES = {"linear": ColorSpace.LINEAR, "srgb": ColorSpace.SRGB}
_MATERIAL_SCALARS = ("metallic", "roughness", "normal_scale", "occlusion_strength")
_MATERIAL_VECTORS = {"base_color": 4, "emissive": 3}


class MaterialCompilationTool(AssetCompiler):
    version = 1
    patterns = (".material.json",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return _single(task, AssetKind.MATERIAL)

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        document = parse_json(context.read(task.source), task.source)
        slots = [slot.field for slot in MAP_SLOTS]
        root = _object(document, document.root, (*_MATERIAL_SCALARS, *_MATERIAL_VECTORS, *slots))
        builder = context.begin(self.outputs(task)[0])
        values: dict[str, Any] = {key: _number(document, node) for key, node in root.items() if key in _MATERIAL_SCALARS}
        values |= {key: _numbers(document, node, (_MATERIAL_VECTORS[key],)) for key, node in root.items() if key in _MATERIAL_VECTORS}
        maps = {key: self._map(document, node, builder) for key, node in root.items() if key in slots}

        builder.write(native.write_material, Material(**values, maps=maps))

    def _map(self, document: SourceDocument, node: Node, builder: AssetBuilder) -> MaterialMap:
        _object(document, node, ("bitmap", "color_space", "uv", "uv_scale"))
        bitmap, color_space, uv = node.get("bitmap"), node.get("color_space"), node.get("uv")

        if bitmap is None or not isinstance(bitmap.value, str):
            raise document.fail("CK2012", "a map needs the path of its 'bitmap'", bitmap or node)

        if color_space is None or color_space.value not in _COLOR_SPACES:
            raise document.fail("CK2012", "a map needs a 'color_space' of 'linear' or 'srgb'", color_space or node)

        if uv is not None and uv.value not in (0, 1):
            raise document.fail("CK2012", "expected 0 or 1", uv)

        return MaterialMap(
            builder.reference(bitmap.value, AssetKind.BITMAP, document.location(bitmap), streamed=True),
            0 if uv is None else uv.value,
            _COLOR_SPACES[color_space.value],
            _number(document, node["uv_scale"]) if "uv_scale" in node else 1.0,
        )


@dataclass(frozen=True, slots=True)
class TextureSettings:
    compression: str = "bc7"
    mips: bool = True
    bleed: bool = True
    cpu_readable: bool = False


_COMPRESSIONS = {"bc5": BitmapFormat.BC5, "bc7": BitmapFormat.BC7}


class TextureCompilationTool(AssetCompiler):
    version = 1
    patterns = (".png", ".jpg", ".jpeg")
    section = "texture"
    tools = ("texconv",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return _single(task, AssetKind.BITMAP)

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        settings = context.settings(TextureSettings())
        location = SourceLocation(task.source)

        if settings.compression != "none" and settings.compression not in _COMPRESSIONS:
            raise error("CK2003", f"unknown texture compression '{settings.compression}'", location)

        if settings.compression == "none" and (settings.mips or settings.bleed):
            raise error("CK2003", "an uncompressed texture has no mips and no bleed", location)

        image = load_rgba(context.read(task.source))
        builder = context.begin(self.outputs(task)[0])
        flags = BitmapFlags.CPU_READABLE if settings.cpu_readable else BitmapFlags.NONE

        if settings.compression == "none":
            builder.write(native.write_bitmap, image.width, image.height, BitmapFormat.RGBA8, 1, image.tobytes(), flags)
            return

        format = _COMPRESSIONS[settings.compression]
        dds = compress(context, bleed(image) if settings.bleed else image, format, settings.mips)
        builder.write(native.write_bitmap, dds.width, dds.height, format, dds.mip_count, dds.data, flags)


class FontCompilationTool(AssetCompiler):
    version = 1
    patterns = (".ttf", ".otf")
    tools = ("msdf-atlas-gen",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [*_single(task, AssetKind.FONT), *_single(task, AssetKind.BITMAP)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        font_output, atlas_output = self.outputs(task)

        with context.temporary_directory() as directory:
            context.run("msdf-atlas-gen", ["-font", task.source, "-type", "msdf", "-format", "png", "-size", "32", "-pxrange", "2", "-imageout", directory / "atlas.png", "-json", directory / "atlas.json"])
            image = load_rgba((directory / "atlas.png").read_bytes())
            metrics, layout = read_font_layout((directory / "atlas.json").read_bytes())

        context.begin(atlas_output).write(native.write_bitmap, image.width, image.height, BitmapFormat.RGBA8, 1, image.tobytes(), BitmapFlags.NONE)

        empty = (0.0, (0.0,) * 4, (0.0,) * 4)
        glyphs = [(code, *layout.get(code, empty)) for code in native.font_glyph_range()]
        builder = context.begin(font_output)
        builder.write(native.write_font, builder.reference(atlas_output.path, AssetKind.BITMAP), metrics, glyphs)


@dataclass(frozen=True, slots=True)
class AudioSettings:
    compression: str = "adpcm"


_AUDIO_COMPRESSIONS = {"none": AudioCompression.NONE, "adpcm": AudioCompression.ADPCM}


def _to_int16(frames: bytes, width: int) -> np.ndarray:
    # A WAV file stores 8-bit samples unsigned and wider ones signed, least significant byte first,
    # so the top two bytes of a wider sample are its 16-bit value.
    samples = np.frombuffer(frames, np.uint8).reshape(-1, width)

    if width == 1:
        return (samples[:, 0].astype(np.int16) - 128) << 8

    return np.ascontiguousarray(samples[:, -2:]).view("<i2").ravel()


class AudioCompilationTool(AssetCompiler):
    version = 1
    patterns = (".wav",)
    section = "audio"

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return _single(task, AssetKind.AUDIO_CLIP)

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        settings = context.settings(AudioSettings())
        location = SourceLocation(task.source)

        if settings.compression not in _AUDIO_COMPRESSIONS:
            raise error("CK2003", f"unknown audio compression '{settings.compression}'", location)

        try:
            with wave.open(io.BytesIO(context.read(task.source))) as source:
                channel_count, width, sample_rate = source.getnchannels(), source.getsampwidth(), source.getframerate()
                frames = source.readframes(source.getnframes())
        except (wave.Error, EOFError) as exception:
            raise error("CK2001", f"the sound is not a PCM WAV file: {exception}", location) from exception

        if channel_count > 2:
            raise error("CK2001", f"a sound has one or two channels, not {channel_count}", location)

        builder = context.begin(self.outputs(task)[0])
        builder.write(native.write_audio_clip, sample_rate, channel_count, _to_int16(frames, width), _AUDIO_COMPRESSIONS[settings.compression])


_FILE_STEM = re.compile(r"[^A-Za-z0-9._-]")
_TEXTURE_INFO = {
    "base_color_map": ("pbrMetallicRoughness", "baseColorTexture"),
    "metallic_roughness_map": ("pbrMetallicRoughness", "metallicRoughnessTexture"),
    "normal_map": ("normalTexture",),
    "occlusion_map": ("occlusionTexture",),
    "emissive_map": ("emissiveTexture",),
}


@dataclass(frozen=True, slots=True)
class _Extraction:
    materials: Mapping[int, str]
    samples: Mapping[int, tuple[tuple[int, int] | None, ...]]
    images: Mapping[int, str]
    normal_only: frozenset[int]


def _extract(glb: Glb, stem: str) -> _Extraction:
    gltf = glb.json
    stems: dict[int, str] = {}

    for index, material in enumerate(gltf.get("materials", [])):
        name = _FILE_STEM.sub("_", material.get("name", f"Material{index}"))
        stems[index] = name if name not in stems.values() else f"{name}_{index}"

    used = sorted({primitive["material"] for node, _ in glb.scene_nodes() if "mesh" in node for primitive in gltf["meshes"][node["mesh"]]["primitives"] if "material" in primitive})
    materials, samples, images, shared = {}, {}, {}, set()

    for index in used:
        maps = []

        for slot in MAP_SLOTS:
            info: Any = gltf["materials"][index]

            for key in _TEXTURE_INFO[slot.field]:
                info = info.get(key) if info is not None else None

            if info is None:
                maps.append(None)
                continue

            image = gltf["textures"][info["index"]]["source"]
            images.setdefault(image, f"{stem}/Textures/{stems[index]}_{slot.role}{AssetKind.BITMAP.extension}")
            maps.append((image, info.get("texCoord", 0)))
            shared |= {image} if slot.field != "normal_map" else set()

        materials[index] = f"{stem}/Materials/{stems[index]}{AssetKind.MATERIAL.extension}"
        samples[index] = tuple(maps)

    return _Extraction(materials, samples, images, frozenset(images) - shared)


def _transform(matrix: list[list[float]], vectors: np.ndarray, translate: bool = False) -> np.ndarray:
    x, y, z = vectors[:, 0], vectors[:, 1], vectors[:, 2]
    rows = [0.0 + matrix[row][0] * x + matrix[row][1] * y + matrix[row][2] * z for row in range(3)]

    return np.stack([value + matrix[row][3] for row, value in enumerate(rows)] if translate else rows, axis=1)


def _normalize(vectors: np.ndarray) -> np.ndarray:
    return vectors / np.sqrt(0.0 + vectors[:, 0] * vectors[:, 0] + vectors[:, 1] * vectors[:, 1] + vectors[:, 2] * vectors[:, 2])[:, None]


def _normal_matrix(m: list[list[float]]) -> list[list[float]]:
    cofactors = [[m[(row + 1) % 3][(column + 1) % 3] * m[(row + 2) % 3][(column + 2) % 3] - m[(row + 1) % 3][(column + 2) % 3] * m[(row + 2) % 3][(column + 1) % 3] for column in range(3)] for row in range(3)]
    determinant = 0.0 + m[0][0] * cofactors[0][0] + m[0][1] * cofactors[0][1] + m[0][2] * cofactors[0][2]

    return [[value / determinant for value in row] for row in cofactors]


def _determinant(m: list[list[float]]) -> float:
    return m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) - m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) + m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])


class MeshCompilationTool(AssetCompiler):
    version = 1
    patterns = (".glb",)
    companions = (".model.json",)
    tools = ("texconv",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        plan = _extract(Glb(task.source, read_glb_json(task.source), b""), task.stem)

        return [*_single(task, AssetKind.MESH), *(Output(path, AssetKind.MATERIAL) for path in plan.materials.values()), *(Output(path, AssetKind.BITMAP) for path in plan.images.values())]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        glb = read_glb(context.read(task.source), task.source)
        plan = _extract(glb, task.stem)

        for index, path in plan.images.items():
            format = BitmapFormat.BC5 if index in plan.normal_only else BitmapFormat.BC7
            dds = compress(context, load_rgba(glb.image(index)), format)
            context.begin(Output(path, AssetKind.BITMAP)).write(native.write_bitmap, dds.width, dds.height, format, dds.mip_count, dds.data, BitmapFlags.NONE)

        for index, path in plan.materials.items():
            builder = context.begin(Output(path, AssetKind.MATERIAL))
            source = glb.json["materials"][index]
            pbr = source.get("pbrMetallicRoughness", {})
            strength = source.get("extensions", {}).get("KHR_materials_emissive_strength", {}).get("emissiveStrength", 1.0)
            maps = {
                slot.field: MaterialMap(builder.reference(plan.images[sample[0]], AssetKind.BITMAP, streamed=True), sample[1], slot.color_space)
                for slot, sample in zip(MAP_SLOTS, plan.samples[index])
                if sample is not None
            }

            builder.write(native.write_material, Material(
                tuple(pbr.get("baseColorFactor", (1.0, 1.0, 1.0, 1.0))),
                tuple(channel * strength for channel in source.get("emissiveFactor", (0.0, 0.0, 0.0))),
                pbr.get("metallicFactor", 1.0),
                pbr.get("roughnessFactor", 1.0),
                source.get("normalTexture", {}).get("scale", 1.0),
                source.get("occlusionTexture", {}).get("strength", 1.0),
                maps,
            ))

        self._write_mesh(task, context, glb, plan)

    def _sidecar(self, task: CompilationTask, context: CompilationContext, glb: Glb) -> dict[str, tuple[str, SourceLocation]]:
        path = task.source.with_name(task.source.stem + ".model.json")
        context.depend(path)

        if not path.is_file():
            return {}

        document = parse_json(context.read(path), path)
        materials = _object(document, document.root, ("materials",)).get("materials")
        names = {material.get("name", f"Material{index}") for index, material in enumerate(glb.json.get("materials", []))}
        mapped = {}

        for name, node in _object(document, materials).items() if materials else ():
            if name not in names or not isinstance(node.value, str):
                raise document.fail("CK2010", f"the model has no material '{name}', or its value is not a material path", node)

            mapped[name] = (node.value, document.location(node))

        return mapped

    def _write_mesh(self, task: CompilationTask, context: CompilationContext, glb: Glb, plan: _Extraction) -> None:
        mapped = self._sidecar(task, context, glb)
        location = SourceLocation(task.source)
        streams: dict[str, list[np.ndarray]] = {name: [] for name in ("positions", "normals", "colors", "uv0", "uv1", "tangents", "indices")}
        submeshes = []
        slots: dict[int | None, int] = {}
        vertex_total = index_total = 0

        for node, matrix in glb.scene_nodes():
            for primitive in glb.json["meshes"][node["mesh"]]["primitives"] if "mesh" in node else ():
                attributes = primitive["attributes"]

                if primitive.get("mode", 4) != 4 or "POSITION" not in attributes or "NORMAL" not in attributes:
                    raise error("CK2020", "only triangle primitives with positions and normals are supported", location)

                positions = _transform(matrix, glb.accessor(attributes["POSITION"]), translate=True)
                normals = _normalize(_transform(_normal_matrix(matrix), glb.accessor(attributes["NORMAL"])))
                count = len(positions)
                uv0 = glb.accessor(attributes["TEXCOORD_0"]) if "TEXCOORD_0" in attributes else np.zeros((count, 2))
                uv1 = glb.accessor(attributes["TEXCOORD_1"]) if "TEXCOORD_1" in attributes else np.zeros((count, 2))
                colors = glb.accessor(attributes["COLOR_0"]) if "COLOR_0" in attributes else np.ones((count, 4))
                indices = glb.indices(primitive["indices"]) if "indices" in primitive else np.arange(count, dtype=np.uint32)
                material = primitive.get("material")

                if "TANGENT" in attributes:
                    local = glb.accessor(attributes["TANGENT"])
                    tangents = np.concatenate([_normalize(_transform(matrix, local)), local[:, 3:] * (-1.0 if _determinant(matrix) < 0.0 else 1.0)], axis=1)
                else:
                    normal_texture = glb.json["materials"][material].get("normalTexture", {}) if material is not None else {}
                    tangents = generate_tangents(positions, normals, uv1 if normal_texture.get("texCoord", 0) == 1 else uv0, indices)

                for name, values in zip(streams, (positions, normals, encode_colors(colors), uv0, uv1, tangents, indices + np.uint32(vertex_total))):
                    streams[name].append(values)

                submeshes.append((index_total, len(indices), slots.setdefault(material, len(slots))))
                vertex_total += count
                index_total += len(indices)

        if not submeshes:
            raise error("CK2020", "the default scene draws no mesh", location)

        builder = context.begin(_single(task, AssetKind.MESH)[0])
        material_slots = []

        for material in slots:
            if material is None:
                material_slots.append((0, 0))
                continue

            name = glb.json["materials"][material].get("name", f"Material{material}")
            path, reference_location = mapped.get(name, (plan.materials[material], None))
            material_slots.append((native.hash_name(name), builder.reference(path, AssetKind.MATERIAL, reference_location)))

        builder.write(native.write_mesh, {name: np.concatenate(values) for name, values in streams.items()}, submeshes, material_slots)


_FIELD_TYPES = {
    "bool": (np.bool_, 1), "float": (np.float32, 1), "double": (np.float64, 1),
    "int8_t": (np.int8, 1), "int16_t": (np.int16, 1), "int32_t": (np.int32, 1), "int64_t": (np.int64, 1),
    "uint8_t": (np.uint8, 1), "uint16_t": (np.uint16, 1), "uint32_t": (np.uint32, 1), "uint64_t": (np.uint64, 1),
    "Vector2": (np.float32, 2), "Vector3": (np.float32, 3), "Vector4": (np.float32, 4), "LinearColor": (np.float32, 4), "Quaternion": (np.float32, 4),
}


class LevelCompilationTool(AssetCompiler):
    version = 1
    patterns = (".level.json",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return _single(task, AssetKind.LEVEL)

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        schema = context.schema

        if schema is None or context.schema_path is None:
            raise error("CK2003", "levels are compiled against a --schema", SourceLocation(task.source))

        context.depend(context.schema_path)
        document = parse_json(context.read(task.source), task.source)
        actors = _object(document, document.root, ("version", "actors")).get("actors")

        if actors is None or not isinstance(actors.value, list) or len(actors.value) > schema.max_actors:
            raise document.fail("CK2012", f"a level holds an array of at most {schema.max_actors} actors", actors or document.root)

        builder = context.begin(self.outputs(task)[0])
        holders: dict[str, list[int]] = {name: [] for name in schema.components}
        rows: dict[str, list[bytes]] = {name: [] for name in schema.components}

        for actor, actor_node in enumerate(actors.value):
            for key, node in _object(document, actor_node).items():
                component = schema.components.get(key)

                if key == "id":
                    continue

                if component is None:
                    context.warn("CK2011", f"unknown component '{key}', which is ignored", document.location(node))
                    continue

                if len(holders[key]) == component.capacity:
                    raise document.fail("CK2012", f"more than the {component.capacity} actors the game holds of '{key}'", node)

                holders[key].append(actor)
                rows[key].append(self._holder(document, node, component, builder))

        components = [(component.hash, component.stride, np.array(holders[name], np.uint32), b"".join(rows[name])) for name, component in schema.components.items()]
        builder.write(native.write_level, schema.max_actors, len(actors.value), components)

    def _holder(self, document: SourceDocument, node: Node, component: ComponentSchema, builder: AssetBuilder) -> bytes:
        data = bytearray(component.initial)

        for key, child in _object(document, node).items():
            field = component.fields.get(key)

            if field is None:
                raise document.fail("CK2010", f"'{key}' is not a field of '{component.name}'", child)

            encoded = self._field(document, child, field, builder)

            if field.offset + len(encoded) > component.stride:
                raise document.fail("CK9001", f"the field {field.name} does not fit the {component.stride} bytes of {component.name}", child)

            data[field.offset:field.offset + len(encoded)] = encoded

        return bytes(data)

    def _field(self, document: SourceDocument, node: Node, field: FieldSchema, builder: AssetBuilder) -> bytes:
        if field.type not in _FIELD_TYPES:
            raise document.fail("CK9001", f"the field {field.name} has the type {field.type}, which levels cannot hold", node)

        dtype, count = _FIELD_TYPES[field.type]
        value = node.value

        if field.type == "bool":
            if not isinstance(value, bool):
                raise document.fail("CK2012", "expected true or false", node)
            values: Sequence[Any] = [value]
        elif np.dtype(dtype).kind in "iu":
            values = [self._integer(document, node, field, np.dtype(dtype), builder)]
        elif field.type == "Quaternion":
            numbers = _numbers(document, node, (3, 4))
            values = native.quaternion_from_euler(numbers) if len(numbers) == 3 else numbers
        else:
            values = [_number(document, node)] if count == 1 else _numbers(document, node, (count,))

        with np.errstate(over="ignore"):
            array = np.array(values, dtype)

        if array.dtype.kind == "f" and not np.isfinite(array).all():
            raise document.fail("CK2012", f"a value does not fit {field.type}", node)

        return array.tobytes()

    def _integer(self, document: SourceDocument, node: Node, field: FieldSchema, dtype: np.dtype, builder: AssetBuilder) -> int:
        value = node.value

        if isinstance(value, str) and field.enumerators:
            if value not in field.enumerators:
                raise document.fail("CK2012", f"'{value}' is not one of {', '.join(field.enumerators)}", node)

            return field.enumerators.index(value)

        if isinstance(value, str) and dtype == np.uint64:
            if (kind := AssetKind.of(value)) is None:
                raise document.fail("CK1002", f"{value} is not the path of a compiled asset", node)

            return builder.reference(value, kind, document.location(node))

        limits = np.iinfo(dtype)

        if isinstance(value, bool) or not isinstance(value, int) or not limits.min <= value <= limits.max:
            raise document.fail("CK2012", f"expected an integer from {limits.min} to {limits.max}", node)

        return value


@dataclass(frozen=True, slots=True)
class ShaderSettings:
    include_dirs: tuple[str, ...] = ("Shaders",)


_SHADER_STAGES = {".vert.hlsl": ("vert", ShaderStage.VERTEX, "vertex", "VSMain"), ".frag.hlsl": ("frag", ShaderStage.FRAGMENT, "fragment", "PSMain"), ".comp.hlsl": ("comp", ShaderStage.COMPUTE, "compute", "CSMain")}
# A diagnostic of slangc with -enable-machine-readable-diagnostics: its code, severity, file, line, column, end line, end
# column and message, apart by tabs.
_SLANG_DIAGNOSTIC = re.compile(r"^\w+\t(?P<severity>error|warning)\t(?P<file>[^\t]+)\t(?P<line>\d+)\t(?P<column>\d+)\t\d+\t\d+\t(?P<message>.*)$")
_INCLUDE = re.compile(r'^\s*#\s*include\s+(?:"([^"]+)"|<([^>]+)>)', re.MULTILINE)


class ShaderCompilationTool(AssetCompiler):
    version = 2
    patterns = tuple(_SHADER_STAGES)
    companions = (".hlsl", ".h")
    section = "shader"
    tools = ("slangc",)

    def find_tool(self, name: str) -> ExternalTool:
        return find_tool(name, _SLANG_DIAGNOSTIC, ("slang-compiler.dll", "slang-glslang.dll"))

    def _stage(self, task: CompilationTask) -> tuple[str, ShaderStage, str, str]:
        return next(stage for suffix, stage in _SHADER_STAGES.items() if task.source.name.lower().endswith(suffix))

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(f"{task.stem}.{self._stage(task)[0]}{AssetKind.SHADER.extension}", AssetKind.SHADER)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        if context.target.shader_format != "spirv":
            raise error("CK2003", f"the target {context.target.name} needs {context.target.shader_format} shaders, and only spirv is compiled", SourceLocation(task.source))

        _, stage, slang_stage, entry = self._stage(task)
        root = task.source.parents[len(task.relative.parts) - 1]
        directories = [task.source.parent, *(root / directory for directory in context.settings(ShaderSettings()).include_dirs), native.PREFIX / "include" / "Graphics"]
        self._scan(context, task.source, context.read(task.source).decode("utf-8-sig", errors="replace"), directories, {task.source})

        with context.temporary_directory() as directory:
            includes = [argument for include in directories for argument in ("-I", include)]
            context.run("slangc", ["-target", "spirv", "-profile", "spirv_1_5", "-stage", slang_stage, "-entry", entry, "-fvk-use-entrypoint-name", *includes, "-fvk-t-shift", "0", "0", "-fvk-u-shift", "1", "0", "-fvk-s-shift", "3", "0", "-enable-machine-readable-diagnostics", "-diagnostic-color", "never", "-o", directory / "shader.spv", task.source])
            bytecode = (directory / "shader.spv").read_bytes()

        context.begin(self.outputs(task)[0]).write(native.write_shader, stage, ShaderFormat.SPIRV, bytecode)

    def _scan(self, context: CompilationContext, path: Path, text: str, directories: Sequence[Path], seen: set[Path]) -> None:
        for match in _INCLUDE.finditer(text):
            name = match.group(1) or match.group(2)
            included = next(((directory / name).resolve() for directory in (path.parent, *directories) if (directory / name).is_file()), None)

            if included is not None and included not in seen:
                seen.add(included)
                context.depend(included)
                self._scan(context, included, included.read_text(encoding="utf-8", errors="replace"), directories, seen)
