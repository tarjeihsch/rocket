from __future__ import annotations

import json
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import dataclass
from pathlib import Path
from typing import Any

import numpy as np
from numpy.lib.stride_tricks import as_strided
from numpy.typing import NDArray

from ..diagnostics import CompilationError, SourceLocation, error

_MAGIC = b"glTF"
_VERSION = 2
_JSON_CHUNK = b"JSON"
_BINARY_CHUNK = b"BIN\0"
_HEADER_SIZE = 12
_CHUNK_HEADER_SIZE = 8

_DTYPES = {
    5120: np.dtype("<i1"),
    5121: np.dtype("<u1"),
    5122: np.dtype("<i2"),
    5123: np.dtype("<u2"),
    5125: np.dtype("<u4"),
    5126: np.dtype("<f4"),
}
_MAXIMUMS = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}
_WIDTHS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}

_IDENTITY = np.identity(4, np.float64)


@dataclass(frozen=True, slots=True)
class Glb:
    path: Path
    json: Mapping[str, Any]
    binary: bytes

    def _read(self, index: int) -> tuple[NDArray[Any], Mapping[str, Any]]:
        accessor = self.json["accessors"][index]
        location = SourceLocation(self.path)

        if "bufferView" not in accessor or "sparse" in accessor:
            raise error("CK2020", f"accessor {index} has no buffer view or is sparse, which is not supported", location)

        width = _WIDTHS.get(accessor["type"])
        dtype = _DTYPES.get(accessor["componentType"])

        if width is None or dtype is None:
            raise error("CK2020", f"accessor {index} has the unsupported type {accessor['type']} of component {accessor['componentType']}", location)

        view = self.json["bufferViews"][accessor["bufferView"]]
        count = accessor["count"]
        size = dtype.itemsize * width
        stride = view.get("byteStride", size)
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)
        span = (count - 1) * stride + size if count else 0

        if offset + span > len(self.binary):
            raise error("CK2001", f"accessor {index} reads past the end of the binary chunk", location)

        rows = as_strided(np.frombuffer(self.binary, np.uint8)[offset:], shape=(count, size), strides=(stride, 1), writeable=False)

        return np.ascontiguousarray(rows).view(dtype).reshape(count, width), accessor

    def accessor(self, index: int) -> NDArray[np.float64]:
        values, accessor = self._read(index)
        result = values.astype(np.float64)

        if accessor.get("normalized", False):
            result = np.maximum(result / _MAXIMUMS[accessor["componentType"]], -1.0)

        return result

    def indices(self, index: int) -> NDArray[np.uint32]:
        values, _ = self._read(index)

        if values.shape[1] != 1:
            raise error("CK2001", f"accessor {index} is not scalar, so it cannot hold indices", SourceLocation(self.path))

        return values.reshape(-1).astype(np.uint32)

    def image(self, index: int) -> bytes:
        image = self.json["images"][index]

        if "bufferView" not in image:
            raise error("CK2020", f"image {index} is not embedded in the glb", SourceLocation(self.path))

        view = self.json["bufferViews"][image["bufferView"]]
        offset = view.get("byteOffset", 0)

        return self.binary[offset:offset + view["byteLength"]]

    def scene_nodes(self) -> Iterator[tuple[Mapping[str, Any], NDArray[np.float64]]]:
        scene = self.json["scenes"][self.json.get("scene", 0)]

        yield from self._walk(scene["nodes"], _IDENTITY)

    def _walk(self, indices: Sequence[int], parent: NDArray[np.float64]) -> Iterator[tuple[Mapping[str, Any], NDArray[np.float64]]]:
        for index in indices:
            node = self.json["nodes"][index]
            world = _multiply(parent, _local_matrix(node))

            yield node, world
            yield from self._walk(node.get("children", []), world)


def _multiply(a: NDArray[np.float64], b: NDArray[np.float64]) -> NDArray[np.float64]:
    left = a.tolist()
    right = b.tolist()

    return np.array([
        [0.0 + left[row][0] * right[0][column] + left[row][1] * right[1][column] + left[row][2] * right[2][column] + left[row][3] * right[3][column] for column in range(4)]
        for row in range(4)
    ], np.float64)


def _local_matrix(node: Mapping[str, Any]) -> NDArray[np.float64]:
    if "matrix" in node:
        return np.array(node["matrix"], np.float64).reshape(4, 4).T

    tx, ty, tz = node.get("translation", (0.0, 0.0, 0.0))
    x, y, z, w = node.get("rotation", (0.0, 0.0, 0.0, 1.0))
    sx, sy, sz = node.get("scale", (1.0, 1.0, 1.0))

    return np.array([
        [(1.0 - 2.0 * (y * y + z * z)) * sx, 2.0 * (x * y - z * w) * sy, 2.0 * (x * z + y * w) * sz, tx],
        [2.0 * (x * y + z * w) * sx, (1.0 - 2.0 * (x * x + z * z)) * sy, 2.0 * (y * z - x * w) * sz, ty],
        [2.0 * (x * z - y * w) * sx, 2.0 * (y * z + x * w) * sy, (1.0 - 2.0 * (x * x + y * y)) * sz, tz],
        [0.0, 0.0, 0.0, 1.0],
    ], np.float64)


def _u32(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 4], "little")


def _malformed(path: Path, message: str) -> CompilationError:
    return error("CK2001", message, SourceLocation(path))


def _check_header(data: bytes, path: Path) -> int:
    if len(data) < _HEADER_SIZE or data[:4] != _MAGIC or _u32(data, 4) != _VERSION:
        raise _malformed(path, "not a glTF 2.0 binary")

    return _u32(data, 8)


def _parse_json(chunk: bytes, path: Path) -> Mapping[str, Any]:
    try:
        return json.loads(chunk)
    except ValueError as exception:
        raise _malformed(path, f"the JSON chunk is malformed: {exception}") from exception


def read_glb(data: bytes, path: Path) -> Glb:
    length = _check_header(data, path)
    document: Mapping[str, Any] | None = None
    binary = b""
    offset = _HEADER_SIZE

    while offset < length:
        start = offset + _CHUNK_HEADER_SIZE
        size = _u32(data, offset)
        kind = data[offset + 4:start]
        chunk = data[start:start + size]

        if start > len(data) or len(chunk) != size:
            raise _malformed(path, "a chunk reads past the end of the file")

        if kind == _JSON_CHUNK:
            document = _parse_json(chunk, path)
        elif kind == _BINARY_CHUNK:
            binary = chunk

        offset = start + size

    if document is None:
        raise _malformed(path, "the file has no JSON chunk")

    return Glb(path, document, binary)


def read_glb_json(path: Path) -> Mapping[str, Any]:
    with path.open("rb") as file:
        head = file.read(_HEADER_SIZE + _CHUNK_HEADER_SIZE)

        _check_header(head, path)

        size = _u32(head, _HEADER_SIZE)

        if head[_HEADER_SIZE + 4:] != _JSON_CHUNK:
            raise _malformed(path, "the first chunk is not JSON")

        chunk = file.read(size)

    if len(chunk) != size:
        raise _malformed(path, "the JSON chunk reads past the end of the file")

    return _parse_json(chunk, path)
