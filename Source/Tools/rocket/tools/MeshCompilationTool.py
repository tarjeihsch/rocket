"""Cooks a glTF binary into a mesh asset, with the materials and bitmaps it draws with."""

from __future__ import annotations

import re
from collections.abc import Mapping, Sequence
from dataclasses import dataclass
from typing import Any

import numpy as np
from numpy.typing import NDArray

from .. import assets
from ..assets import BitmapFormat, Material, MaterialMap, MaterialSlot, Mesh, Submesh
from ..compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind, hash_name
from ..diagnostics import SourceLocation, error
from ..document import parse
from ..formats.gltf import Glb, read_glb, read_glb_json
from ..imaging import compress, load_rgba
from ..materials import MAP_SLOTS

_TRIANGLES = 4
_FILE_STEM = re.compile(r"[^A-Za-z0-9._-]")
_TEXTURE_INFO = {
    "base_color_map": ("pbrMetallicRoughness", "baseColorTexture"),
    "metallic_roughness_map": ("pbrMetallicRoughness", "metallicRoughnessTexture"),
    "normal_map": ("normalTexture",),
    "occlusion_map": ("occlusionTexture",),
    "emissive_map": ("emissiveTexture",),
}

Matrix = list[list[float]]


@dataclass(frozen=True, slots=True)
class _Sample:
    image: int
    uv_set: int


@dataclass(frozen=True, slots=True)
class _Extraction:
    materials: Mapping[int, str]
    samples: Mapping[int, tuple[_Sample | None, ...]]
    images: Mapping[int, str]
    normal_only: frozenset[int]


def _texture_info(material: Mapping[str, Any], field: str) -> Mapping[str, Any] | None:
    info: Any = material

    for key in _TEXTURE_INFO[field]:
        info = info.get(key)

        if info is None:
            return None

    return info


def _plan(glb: Glb, stem: str) -> _Extraction:
    gltf = glb.json
    stems: dict[int, str] = {}

    for index, material in enumerate(gltf.get("materials", [])):
        name = _FILE_STEM.sub("_", material.get("name", f"Material{index}"))
        stems[index] = name if name not in stems.values() else f"{name}_{index}"

    used = sorted({
        primitive["material"]
        for node, _ in glb.scene_nodes()
        if "mesh" in node
        for primitive in gltf["meshes"][node["mesh"]]["primitives"]
        if "material" in primitive
    })

    materials: dict[int, str] = {}
    samples: dict[int, tuple[_Sample | None, ...]] = {}
    images: dict[int, str] = {}
    shared: set[int] = set()

    for index in used:
        maps: list[_Sample | None] = []

        for slot in MAP_SLOTS:
            info = _texture_info(gltf["materials"][index], slot.field)

            if info is None:
                maps.append(None)
                continue

            image = gltf["textures"][info["index"]]["source"]
            images.setdefault(image, f"{stem}/Textures/{stems[index]}_{slot.role}.bitmap")
            maps.append(_Sample(image, info.get("texCoord", 0)))

            if slot.field != "normal_map":
                shared.add(image)

        materials[index] = f"{stem}/Materials/{stems[index]}{AssetKind.MATERIAL.extension}"
        samples[index] = tuple(maps)

    return _Extraction(materials, samples, images, frozenset(images) - shared)


def _normal_matrix(matrix: Matrix) -> Matrix:
    m = [row[:3] for row in matrix[:3]]
    cofactors = [[
        m[(row + 1) % 3][(column + 1) % 3] * m[(row + 2) % 3][(column + 2) % 3] -
        m[(row + 1) % 3][(column + 2) % 3] * m[(row + 2) % 3][(column + 1) % 3]
        for column in range(3)] for row in range(3)]

    determinant = 0.0 + m[0][0] * cofactors[0][0] + m[0][1] * cofactors[0][1] + m[0][2] * cofactors[0][2]

    return [[value / determinant for value in row] for row in cofactors]


def _determinant(m: Matrix) -> float:
    return (
        m[0][0] * (m[1][1] * m[2][2] - m[1][2] * m[2][1]) -
        m[0][1] * (m[1][0] * m[2][2] - m[1][2] * m[2][0]) +
        m[0][2] * (m[1][0] * m[2][1] - m[1][1] * m[2][0])
    )


def _rotate(matrix: Matrix, vectors: NDArray[np.float64]) -> tuple[NDArray[np.float64], NDArray[np.float64], NDArray[np.float64]]:
    x, y, z = vectors[:, 0], vectors[:, 1], vectors[:, 2]

    return tuple(0.0 + matrix[row][0] * x + matrix[row][1] * y + matrix[row][2] * z for row in range(3))


def _normalized(x: NDArray[np.float64], y: NDArray[np.float64], z: NDArray[np.float64]) -> list[NDArray[np.float64]]:
    length = np.sqrt(0.0 + x * x + y * y + z * z)

    return [x / length, y / length, z / length]


def _sidecar(task: CompilationTask, context: CompilationContext, glb: Glb) -> dict[str, tuple[str, SourceLocation]]:
    path = task.source.with_name(task.source.stem + ".model.json")

    context.depend(path)

    if not path.is_file():
        return {}

    document = parse(context.read(path).decode("utf-8"), path)
    mapped: dict[str, tuple[str, SourceLocation]] = {}
    names = {material.get("name", f"Material{index}") for index, material in enumerate(glb.json.get("materials", []))}

    if not isinstance(document.root.value, dict):
        raise error("CK2012", "expected an object", document.location(document.root))

    for key, node in document.root.items():
        if key != "materials":
            raise error("CK2010", f"unknown field '{key}'", document.location(node))

        if not isinstance(node.value, dict):
            raise error("CK2012", "expected an object", document.location(node))

        for name, value in node.items():
            if name not in names:
                raise error("CK2010", f"the model has no material '{name}'", document.location(value))

            if not isinstance(value.value, str):
                raise error("CK2012", "expected a string", document.location(value))

            mapped[name] = (value.value, document.location(value))

    return mapped


def _material(material: Mapping[str, Any], maps: Mapping[str, MaterialMap]) -> Material:
    pbr = material.get("pbrMetallicRoughness", {})
    emissive_strength = material.get("extensions", {}).get("KHR_materials_emissive_strength", {}).get("emissiveStrength", 1.0)

    return Material(
        base_color=tuple(pbr.get("baseColorFactor", (1.0, 1.0, 1.0, 1.0))),
        emissive=tuple(channel * emissive_strength for channel in material.get("emissiveFactor", (0.0, 0.0, 0.0))),
        metallic=pbr.get("metallicFactor", 1.0),
        roughness=pbr.get("roughnessFactor", 1.0),
        normal_scale=material.get("normalTexture", {}).get("scale", 1.0),
        occlusion_strength=material.get("occlusionTexture", {}).get("strength", 1.0),
        **maps,
    )


class MeshCompilationTool(AssetCompiler):
    version = 1
    patterns = (".glb",)
    companions = (".model.json",)
    tools = ("texconv",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        plan = _plan(Glb(task.source, read_glb_json(task.source), b""), task.stem)

        return [
            Output(task.stem + AssetKind.MESH.extension, AssetKind.MESH),
            *(Output(path, AssetKind.MATERIAL) for path in plan.materials.values()),
            *(Output(path, AssetKind.BITMAP) for path in plan.images.values()),
        ]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        glb = read_glb(context.read(task.source), task.source)
        plan = _plan(glb, task.stem)
        mapped = _sidecar(task, context, glb)
        gltf = glb.json

        for index, path in plan.images.items():
            format = BitmapFormat.BC5 if index in plan.normal_only else BitmapFormat.BC7
            dds = compress(context, load_rgba(glb.image(index)), format)

            context.begin(Output(path, AssetKind.BITMAP)).write_bitmap(dds.width, dds.height, format, dds.mip_count, dds.data)

        for index, path in plan.materials.items():
            builder = context.begin(Output(path, AssetKind.MATERIAL))
            maps = {
                slot.field: MaterialMap(
                    bitmap=builder.reference(plan.images[sample.image], AssetKind.BITMAP, streamed=True),
                    uv_set=sample.uv_set,
                    color_space=slot.color_space,
                )
                for slot, sample in zip(MAP_SLOTS, plan.samples[index])
                if sample is not None
            }

            builder.write_material(_material(gltf["materials"][index], maps))

        self._write_mesh(task, context, glb, plan, mapped)

    def _write_mesh(self, task: CompilationTask, context: CompilationContext, glb: Glb, plan: _Extraction, mapped: Mapping[str, tuple[str, SourceLocation]]) -> None:
        gltf = glb.json
        location = SourceLocation(task.source)
        positions: list[NDArray[np.float64]] = []
        normals: list[NDArray[np.float64]] = []
        colors: list[NDArray[np.uint32]] = []
        uv0s: list[NDArray[np.float64]] = []
        uv1s: list[NDArray[np.float64]] = []
        tangents: list[NDArray[np.float64]] = []
        indices: list[NDArray[np.uint32]] = []
        submeshes: list[Submesh] = []
        slots: dict[int | None, int] = {}
        vertex_total = 0
        index_total = 0

        for node, world in glb.scene_nodes():
            if "mesh" not in node:
                continue

            matrix = world.tolist()
            normal_matrix = _normal_matrix(matrix)
            flip = -1.0 if _determinant(matrix) < 0.0 else 1.0

            for primitive in gltf["meshes"][node["mesh"]]["primitives"]:
                attributes = primitive["attributes"]

                if primitive.get("mode", _TRIANGLES) != _TRIANGLES:
                    raise error("CK2020", "only triangle primitives are supported", location)

                if "POSITION" not in attributes or "NORMAL" not in attributes:
                    raise error("CK2020", "a primitive needs POSITION and NORMAL", location)

                local_positions = glb.accessor(attributes["POSITION"])
                count = local_positions.shape[0]
                uv0 = glb.accessor(attributes["TEXCOORD_0"]) if "TEXCOORD_0" in attributes else np.zeros((count, 2), np.float64)
                uv1 = glb.accessor(attributes["TEXCOORD_1"]) if "TEXCOORD_1" in attributes else np.zeros((count, 2), np.float64)
                vertex_colors = glb.accessor(attributes["COLOR_0"]) if "COLOR_0" in attributes else np.ones((count, 4), np.float64)
                primitive_indices = glb.indices(primitive["indices"]) if "indices" in primitive else np.arange(count, dtype=np.uint32)

                x, y, z = _rotate(matrix, local_positions)
                world_positions = np.stack([x + matrix[0][3], y + matrix[1][3], z + matrix[2][3]], axis=1)
                world_normals = np.stack(_normalized(*_rotate(normal_matrix, glb.accessor(attributes["NORMAL"]))), axis=1)
                material = primitive.get("material")

                if "TANGENT" in attributes:
                    local_tangents = glb.accessor(attributes["TANGENT"])
                    direction = _normalized(*_rotate(matrix, local_tangents))
                    primitive_tangents = np.stack([*direction, local_tangents[:, 3] * flip], axis=1)
                else:
                    normal_texture = gltf["materials"][material].get("normalTexture", {}) if material is not None else {}
                    uvs = uv1 if normal_texture.get("texCoord", 0) == 1 else uv0
                    primitive_tangents = assets.generate_tangents(world_positions, world_normals, uvs, primitive_indices)

                positions.append(world_positions)
                normals.append(world_normals)
                colors.append(assets.encode_colors(vertex_colors))
                uv0s.append(uv0)
                uv1s.append(uv1)
                tangents.append(primitive_tangents)
                indices.append(primitive_indices + np.uint32(vertex_total))
                submeshes.append(Submesh(index_total, primitive_indices.shape[0], slots.setdefault(material, len(slots))))

                vertex_total += count
                index_total += primitive_indices.shape[0]

        if not positions:
            raise error("CK2020", "the default scene draws no mesh", location)

        builder = context.begin(Output(task.stem + AssetKind.MESH.extension, AssetKind.MESH))
        material_slots: list[MaterialSlot] = []

        for material in slots:
            if material is None:
                material_slots.append(MaterialSlot(0, 0))
                continue

            name = gltf["materials"][material].get("name", f"Material{material}")
            path, reference_location = mapped.get(name, (plan.materials[material], None))

            material_slots.append(MaterialSlot(hash_name(name), builder.reference(path, AssetKind.MATERIAL, reference_location)))

        builder.write_mesh(Mesh(
            positions=np.concatenate(positions).astype(np.float32),
            normals=np.concatenate(normals).astype(np.float32),
            colors=np.concatenate(colors),
            uv0=np.concatenate(uv0s).astype(np.float32),
            uv1=np.concatenate(uv1s).astype(np.float32),
            tangents=np.concatenate(tangents).astype(np.float32),
            indices=np.concatenate(indices),
            submeshes=tuple(submeshes),
            material_slots=tuple(material_slots),
        ))
