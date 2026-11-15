from __future__ import annotations

import json
import tempfile
import unittest
from pathlib import Path

import numpy as np

from rocket.diagnostics import CompilationError
from rocket.formats.gltf import read_glb, read_glb_json

PATH = Path("triangle.glb")
STRIDE = 20
VIEW_OFFSET = 4


def pad(data: bytes, filler: bytes) -> bytes:
    return data + filler * (-len(data) % 4)


def build_glb() -> bytes:
    positions = np.array([[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]], np.float32)
    uvs = np.array([[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]], np.float32)
    interleaved = b"".join(positions[index].tobytes() + uvs[index].tobytes() for index in range(3))
    colors = np.array([[0, 255, 128, 255], [255, 0, 0, 0], [0, 0, 0, 255]], np.uint8)
    indices = np.array([0, 1, 2], np.uint16)

    binary = b"\xaa" * VIEW_OFFSET + interleaved
    colors_offset = len(binary)
    binary += colors.tobytes()
    indices_offset = len(binary)
    binary += pad(indices.tobytes(), b"\x00")

    document = {
        "asset": {"version": "2.0"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [
            {"translation": [10.0, 0.0, 0.0], "children": [1]},
            {"mesh": 0, "translation": [0.0, 1.0, 2.0], "scale": [2.0, 2.0, 2.0]},
        ],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0, "TEXCOORD_0": 1, "COLOR_0": 2}, "indices": 3}]}],
        "bufferViews": [
            {"buffer": 0, "byteOffset": VIEW_OFFSET, "byteLength": len(interleaved), "byteStride": STRIDE},
            {"buffer": 0, "byteOffset": colors_offset, "byteLength": colors.nbytes},
            {"buffer": 0, "byteOffset": indices_offset, "byteLength": indices.nbytes},
        ],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3"},
            {"bufferView": 0, "byteOffset": 12, "componentType": 5126, "count": 3, "type": "VEC2"},
            {"bufferView": 1, "componentType": 5121, "normalized": True, "count": 3, "type": "VEC4"},
            {"bufferView": 2, "componentType": 5123, "count": 3, "type": "SCALAR"},
        ],
        "buffers": [{"byteLength": len(binary)}],
    }

    return container(pad(json.dumps(document).encode("utf-8"), b" "), pad(binary, b"\x00"))


def container(json_chunk: bytes, binary_chunk: bytes) -> bytes:
    length = 12 + 8 + len(json_chunk) + 8 + len(binary_chunk)

    return b"".join([
        b"glTF", (2).to_bytes(4, "little"), length.to_bytes(4, "little"),
        len(json_chunk).to_bytes(4, "little"), b"JSON", json_chunk,
        len(binary_chunk).to_bytes(4, "little"), b"BIN\0", binary_chunk,
    ])


class GltfTest(unittest.TestCase):
    def setUp(self) -> None:
        self.data = build_glb()
        self.glb = read_glb(self.data, PATH)

    def test_strided_accessors(self) -> None:
        np.testing.assert_array_equal(self.glb.accessor(0), [[0.0, 0.0, 0.0], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0]])
        np.testing.assert_array_equal(self.glb.accessor(1), [[0.0, 0.0], [1.0, 0.0], [0.0, 1.0]])
        self.assertEqual(self.glb.accessor(0).dtype, np.float64)

    def test_normalized_colors(self) -> None:
        np.testing.assert_array_equal(
            self.glb.accessor(2),
            [[0.0, 1.0, 128.0 / 255.0, 1.0], [1.0, 0.0, 0.0, 0.0], [0.0, 0.0, 0.0, 1.0]],
        )

    def test_indices(self) -> None:
        indices = self.glb.indices(3)

        self.assertEqual(indices.dtype, np.uint32)
        np.testing.assert_array_equal(indices, [0, 1, 2])

    def test_scene_nodes(self) -> None:
        nodes = list(self.glb.scene_nodes())

        self.assertEqual(len(nodes), 2)
        self.assertNotIn("mesh", nodes[0][0])
        self.assertEqual(nodes[1][0]["mesh"], 0)
        np.testing.assert_array_equal(nodes[0][1], [[1, 0, 0, 10], [0, 1, 0, 0], [0, 0, 1, 0], [0, 0, 0, 1]])
        np.testing.assert_array_equal(nodes[1][1], [[2, 0, 0, 10], [0, 2, 0, 1], [0, 0, 2, 2], [0, 0, 0, 1]])

    def test_matrix_is_column_major(self) -> None:
        self.glb.json["nodes"][0]["matrix"] = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 5, 6, 7, 1]
        del self.glb.json["nodes"][0]["translation"]

        np.testing.assert_array_equal(next(iter(self.glb.scene_nodes()))[1], [[1, 0, 0, 5], [0, 1, 0, 6], [0, 0, 1, 7], [0, 0, 0, 1]])

    def test_json_only_read(self) -> None:
        with tempfile.TemporaryDirectory(ignore_cleanup_errors=True) as directory:
            path = Path(directory) / "triangle.glb"
            path.write_bytes(self.data)

            self.assertEqual(read_glb_json(path), self.glb.json)

    def test_not_a_glb(self) -> None:
        with self.assertRaises(CompilationError) as context:
            read_glb(b"not a glb at all", PATH)

        self.assertEqual(context.exception.diagnostics[0].code, "CK2001")

    def test_embedded_image_required(self) -> None:
        self.glb.json["images"] = [{"uri": "texture.png"}]

        with self.assertRaises(CompilationError) as context:
            self.glb.image(0)

        self.assertEqual(context.exception.diagnostics[0].code, "CK2020")
