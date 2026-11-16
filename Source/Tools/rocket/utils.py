from __future__ import annotations

import functools
import hashlib
import io
import json
import os
import re
import subprocess
import time
from bisect import bisect_right
from collections.abc import Iterator, Mapping, Sequence
from dataclasses import dataclass
from json.decoder import JSONDecodeError, scanstring
from pathlib import Path
from typing import Any

import numpy as np
from numpy.lib.stride_tricks import as_strided
from numpy.typing import NDArray
from PIL import Image

from .native import PREFIX
from .types import BitmapFormat, CompilationError, Diagnostic, Severity, SourceLocation, error


def digest_bytes(data: bytes) -> str:
    return hashlib.blake2b(data, digest_size=16).hexdigest()


def write_atomic(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(text, encoding="utf-8")
    os.replace(temporary, path)


@dataclass(frozen=True, slots=True)
class Node:
    value: Any
    line: int
    column: int

    def __getitem__(self, key: str) -> Node:
        return self.value[key]

    def __contains__(self, key: str) -> bool:
        return isinstance(self.value, dict) and key in self.value

    def get(self, key: str) -> Node | None:
        return self.value.get(key) if isinstance(self.value, dict) else None

    def items(self) -> Iterator[tuple[str, Node]]:
        return iter(self.value.items() if isinstance(self.value, dict) else ())

    def plain(self) -> Any:
        if isinstance(self.value, dict):
            return {key: node.plain() for key, node in self.value.items()}

        if isinstance(self.value, list):
            return [node.plain() for node in self.value]

        return self.value


@dataclass(frozen=True, slots=True)
class SourceDocument:
    path: Path
    root: Node

    def location(self, node: Node) -> SourceLocation:
        return SourceLocation(self.path, node.line, node.column)

    def fail(self, code: str, message: str, node: Node) -> CompilationError:
        return error(code, message, self.location(node))


_NUMBER = re.compile(r"-?(?:0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)?")
_LITERALS = {"true": True, "false": False, "null": None}
_WHITESPACE = re.compile(r"[ \t\n\r]*")


class _Reader:
    def __init__(self, text: str, path: Path) -> None:
        self.text = text
        self.path = path
        self.offset = 0
        self.lines = [0] + [match.end() for match in re.finditer("\n", text)]

    def fail(self, message: str, offset: int | None = None) -> CompilationError:
        offset = self.offset if offset is None else offset
        line = bisect_right(self.lines, offset)

        return error("CK2001", message, SourceLocation(self.path, line, offset - self.lines[line - 1] + 1))

    def skip(self) -> str:
        self.offset = _WHITESPACE.match(self.text, self.offset).end()

        return self.text[self.offset:self.offset + 1]

    def expect(self, characters: str) -> str:
        character = self.skip()

        if character == "" or character not in characters:
            raise self.fail(f"expected one of {characters!r}")

        self.offset += 1

        return character

    def string(self) -> str:
        try:
            text, self.offset = scanstring(self.text, self.offset + 1)
        except JSONDecodeError as exception:
            raise self.fail(exception.msg, exception.pos) from exception

        return text

    def value(self) -> Node:
        character = self.skip()
        line = bisect_right(self.lines, self.offset)
        node = Node(None, line, self.offset - self.lines[line - 1] + 1)

        if character == "{":
            value: Any = self.sequence("}", lambda: (self.key(), self.value()), dict)
        elif character == "[":
            value = self.sequence("]", self.value, list)
        elif character == '"':
            value = self.string()
        elif number := _NUMBER.match(self.text, self.offset):
            self.offset = number.end()
            value = float(number.group()) if number.group(1) or number.group(2) else int(number.group())
        elif literal := next((word for word in _LITERALS if self.text.startswith(word, self.offset)), None):
            self.offset += len(literal)
            value = _LITERALS[literal]
        else:
            raise self.fail("unexpected end of file" if character == "" else f"unexpected character {character!r}")

        return Node(value, node.line, node.column)

    def key(self) -> str:
        if self.skip() != '"':
            raise self.fail("expected a string key")

        key = self.string()
        self.expect(":")

        return key

    def sequence(self, end: str, item: Any, kind: type) -> Any:
        self.offset += 1
        items = []

        if self.skip() == end:
            self.offset += 1

            return kind(items)

        while True:
            items.append(item())

            if self.expect("," + end) == end:
                return kind(items)


def parse_json(data: bytes, path: Path) -> SourceDocument:
    reader = _Reader(data.decode("utf-8-sig"), path)
    root = reader.value()

    if reader.skip() != "":
        raise reader.fail("unexpected data after the document")

    return SourceDocument(path, root)


@dataclass(frozen=True, slots=True)
class ExternalTool:
    name: str
    executable: Path
    digest: str
    pattern: re.Pattern[str] | None


@functools.cache
def find_tool(name: str, pattern: re.Pattern[str] | None = None, companions: tuple[str, ...] = ()) -> ExternalTool:
    executable = PREFIX / "bin" / "ThirdParty" / f"{name}.exe"

    if not executable.is_file():
        raise error("CK3002", f"the external tool {name} is missing, expected at {executable}")

    data = b"".join((executable.parent / file).read_bytes() for file in (executable.name, *companions))

    return ExternalTool(name, executable, digest_bytes(data), pattern)


def run_tool(tool: ExternalTool, arguments: Sequence[str | Path]) -> float:
    started = time.perf_counter()
    completed = subprocess.run([tool.executable, *arguments], stdin=subprocess.DEVNULL, capture_output=True, encoding="utf-8", errors="replace")

    if completed.returncode == 0:
        return time.perf_counter() - started

    lines = [line for line in (completed.stdout + completed.stderr).splitlines() if line.strip()]
    diagnostics = []

    for match in filter(None, (tool.pattern.search(line) for line in lines) if tool.pattern else ()):
        groups = match.groupdict()
        location = SourceLocation(Path(groups["file"]), int(groups.get("line") or 0), int(groups.get("column") or 0)) if groups.get("file") else None
        severity = Severity.WARNING if groups.get("severity") == "warning" else Severity.ERROR
        diagnostics.append(Diagnostic(severity, "CK3001", groups["message"], location))

    tail = "\n".join(lines[-20:])

    raise CompilationError(*diagnostics) if diagnostics else error("CK3001", f"{tool.name} exited with code {completed.returncode}\n{tail}")


def load_rgba(data: bytes) -> Image.Image:
    try:
        with Image.open(io.BytesIO(data)) as image:
            return image.convert("RGBA")
    except OSError as exception:
        raise error("CK2001", f"the image cannot be decoded: {exception}") from exception


def bleed(image: Image.Image, passes: int = 32) -> Image.Image:
    pixels = np.array(image)
    alpha = pixels[..., 3]

    if alpha.min() != 0 or alpha.max() == 0:
        return image

    known = alpha > 0
    height, width = known.shape

    for _ in range(passes):
        if known.all():
            break

        padded_known = np.pad(known, 1).astype(np.float32)
        padded_color = np.pad(pixels[..., :3].astype(np.float32) * known[..., None], ((1, 1), (1, 1), (0, 0)))
        total = np.zeros((height, width, 3), np.float32)
        count = np.zeros((height, width), np.float32)

        for dy in range(3):
            for dx in range(3):
                if dy != 1 or dx != 1:
                    total += padded_color[dy:dy + height, dx:dx + width]
                    count += padded_known[dy:dy + height, dx:dx + width]

        fill = ~known & (count > 0)
        pixels[fill, :3] = np.rint(total[fill] / count[fill][:, None]).astype(np.uint8)
        known |= fill

    if not known.all():
        pixels[~known, :3] = np.rint(pixels[known, :3].mean(axis=0)).astype(np.uint8)

    return Image.fromarray(pixels, "RGBA")


@dataclass(frozen=True, slots=True)
class Dds:
    width: int
    height: int
    mip_count: int
    data: bytes


_DDS_DATA = 4 + 124 + 20
_TEXCONV_FORMATS = {BitmapFormat.BC5: "BC5_UNORM", BitmapFormat.BC7: "BC7_UNORM"}


def _u32(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 4], "little")


def compress(context: Any, image: Image.Image, format: BitmapFormat, mips: bool = True) -> Dds:
    with context.temporary_directory() as directory:
        image.save(directory / "image.tga")
        context.run("texconv", ["-nologo", "-y", "-dx10", "-m", "0" if mips else "1", "-if", "BOX", "-f", _TEXCONV_FORMATS[format], "-o", directory, directory / "image.tga"])
        data = (directory / "image.dds").read_bytes()

    if len(data) <= _DDS_DATA or data[:4] != b"DDS " or data[84:88] != b"DX10":
        raise error("CK3001", "texconv wrote a file that is not a DX10 DDS")

    return Dds(_u32(data, 16), _u32(data, 12), _u32(data, 28), data[_DDS_DATA:])


def read_font_layout(data: bytes) -> tuple[tuple[float, ...], Mapping[int, tuple[float, tuple[float, ...], tuple[float, ...]]]]:
    try:
        layout = json.loads(data)
        atlas, metrics = layout["atlas"], layout["metrics"]
        bounds = lambda box: (box["left"], box["bottom"], box["right"], box["top"]) if box else (0.0, 0.0, 0.0, 0.0)
        glyphs = {glyph["unicode"]: (glyph.get("advance", 0.0), bounds(glyph.get("planeBounds")), bounds(glyph.get("atlasBounds"))) for glyph in layout["glyphs"]}
        values = (atlas["width"], atlas["height"], atlas["size"], atlas["distanceRange"], metrics["lineHeight"], metrics["ascender"], metrics["descender"], metrics["underlineY"], metrics["underlineThickness"])

        return values, glyphs
    except (KeyError, TypeError, ValueError) as exception:
        raise error("CK3001", f"msdf-atlas-gen wrote a layout that cannot be read: {exception!r}") from exception


_GLB_TYPES = {5120: "<i1", 5121: "<u1", 5122: "<i2", 5123: "<u2", 5125: "<u4", 5126: "<f4"}
_GLB_MAXIMUMS = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}
_GLB_WIDTHS = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}


@dataclass(frozen=True, slots=True)
class Glb:
    path: Path
    json: Mapping[str, Any]
    binary: bytes

    def _fail(self, code: str, message: str) -> CompilationError:
        return error(code, message, SourceLocation(self.path))

    def _read(self, index: int) -> tuple[NDArray[Any], Mapping[str, Any]]:
        accessor = self.json["accessors"][index]
        width = _GLB_WIDTHS.get(accessor["type"])
        dtype = _GLB_TYPES.get(accessor["componentType"])

        if "bufferView" not in accessor or "sparse" in accessor or width is None or dtype is None:
            raise self._fail("CK2020", f"accessor {index} is sparse, has no buffer view or has an unsupported type")

        view = self.json["bufferViews"][accessor["bufferView"]]
        count = accessor["count"]
        size = np.dtype(dtype).itemsize * width
        stride = view.get("byteStride", size)
        offset = view.get("byteOffset", 0) + accessor.get("byteOffset", 0)

        if count and offset + (count - 1) * stride + size > len(self.binary):
            raise self._fail("CK2001", f"accessor {index} reads past the end of the binary chunk")

        rows = as_strided(np.frombuffer(self.binary, np.uint8)[offset:], shape=(count, size), strides=(stride, 1), writeable=False)

        return np.ascontiguousarray(rows).view(dtype).reshape(count, width), accessor

    def accessor(self, index: int) -> NDArray[np.float64]:
        values, accessor = self._read(index)
        result = values.astype(np.float64)

        return np.maximum(result / _GLB_MAXIMUMS[accessor["componentType"]], -1.0) if accessor.get("normalized") else result

    def indices(self, index: int) -> NDArray[np.uint32]:
        values, _ = self._read(index)

        if values.shape[1] != 1:
            raise self._fail("CK2001", f"accessor {index} is not scalar, so it cannot hold indices")

        return values.reshape(-1).astype(np.uint32)

    def image(self, index: int) -> bytes:
        image = self.json["images"][index]

        if "bufferView" not in image:
            raise self._fail("CK2020", f"image {index} is not embedded in the glb")

        view = self.json["bufferViews"][image["bufferView"]]

        return self.binary[view.get("byteOffset", 0):view.get("byteOffset", 0) + view["byteLength"]]

    def scene_nodes(self, indices: Sequence[int] | None = None, parent: list[list[float]] | None = None) -> Iterator[tuple[Mapping[str, Any], list[list[float]]]]:
        if indices is None:
            indices = self.json["scenes"][self.json.get("scene", 0)]["nodes"]
            parent = [[float(row == column) for column in range(4)] for row in range(4)]

        for index in indices:
            node = self.json["nodes"][index]
            local = _local_matrix(node)
            world = [
                [0.0 + parent[row][0] * local[0][column] + parent[row][1] * local[1][column] + parent[row][2] * local[2][column] + parent[row][3] * local[3][column] for column in range(4)]
                for row in range(4)
            ]

            yield node, world
            yield from self.scene_nodes(node.get("children", []), world)


def _local_matrix(node: Mapping[str, Any]) -> list[list[float]]:
    if "matrix" in node:
        values = node["matrix"]

        return [[float(values[column * 4 + row]) for column in range(4)] for row in range(4)]

    tx, ty, tz = node.get("translation", (0.0, 0.0, 0.0))
    x, y, z, w = node.get("rotation", (0.0, 0.0, 0.0, 1.0))
    sx, sy, sz = node.get("scale", (1.0, 1.0, 1.0))

    return [
        [(1.0 - 2.0 * (y * y + z * z)) * sx, 2.0 * (x * y - z * w) * sy, 2.0 * (x * z + y * w) * sz, tx],
        [2.0 * (x * y + z * w) * sx, (1.0 - 2.0 * (x * x + z * z)) * sy, 2.0 * (y * z - x * w) * sz, ty],
        [2.0 * (x * z - y * w) * sx, 2.0 * (y * z + x * w) * sy, (1.0 - 2.0 * (x * x + y * y)) * sz, tz],
        [0.0, 0.0, 0.0, 1.0],
    ]


def _glb_header(data: bytes, path: Path) -> int:
    if len(data) < 20 or data[:4] != b"glTF" or _u32(data, 4) != 2:
        raise error("CK2001", "not a glTF 2.0 binary", SourceLocation(path))

    return _u32(data, 8)


def _glb_json(chunk: bytes, path: Path) -> Mapping[str, Any]:
    try:
        return json.loads(chunk)
    except ValueError as exception:
        raise error("CK2001", f"the JSON chunk is malformed: {exception}", SourceLocation(path)) from exception


def read_glb(data: bytes, path: Path) -> Glb:
    length = _glb_header(data, path)
    document = None
    binary = b""
    offset = 12

    while offset < length:
        size, kind = _u32(data, offset), data[offset + 4:offset + 8]
        chunk = data[offset + 8:offset + 8 + size]

        if len(chunk) != size:
            raise error("CK2001", "a chunk reads past the end of the file", SourceLocation(path))

        if kind == b"JSON":
            document = _glb_json(chunk, path)
        elif kind == b"BIN\0":
            binary = chunk

        offset += 8 + size

    if document is None:
        raise error("CK2001", "the file has no JSON chunk", SourceLocation(path))

    return Glb(path, document, binary)


def read_glb_json(path: Path) -> Mapping[str, Any]:
    with path.open("rb") as file:
        head = file.read(20)
        _glb_header(head, path)

        if head[16:20] != b"JSON":
            raise error("CK2001", "the first chunk is not JSON", SourceLocation(path))

        return _glb_json(file.read(_u32(head, 12)), path)


def _dot(a: NDArray[np.float64], b: NDArray[np.float64]) -> NDArray[np.float64]:
    return 0.0 + a[:, 0] * b[:, 0] + a[:, 1] * b[:, 1] + a[:, 2] * b[:, 2]


def _cross(a: NDArray[np.float64], b: NDArray[np.float64]) -> NDArray[np.float64]:
    return np.stack([a[:, 1] * b[:, 2] - a[:, 2] * b[:, 1], a[:, 2] * b[:, 0] - a[:, 0] * b[:, 2], a[:, 0] * b[:, 1] - a[:, 1] * b[:, 0]], axis=1)


def generate_tangents(positions: NDArray[np.float64], normals: NDArray[np.float64], uvs: NDArray[np.float64], indices: NDArray[np.uint32]) -> NDArray[np.float64]:
    corners = indices.reshape(-1, 3).astype(np.intp)
    e1 = positions[corners[:, 1]] - positions[corners[:, 0]]
    e2 = positions[corners[:, 2]] - positions[corners[:, 0]]
    du1, dv1 = (uvs[corners[:, 1]] - uvs[corners[:, 0]]).T
    du2, dv2 = (uvs[corners[:, 2]] - uvs[corners[:, 0]]).T
    area = du1 * dv2 - du2 * dv1
    used = area != 0.0

    tangent = (e1 * dv2[:, None] - e2 * dv1[:, None])[used] / area[used, None]
    bitangent = (e2 * du1[:, None] - e1 * du2[:, None])[used] / area[used, None]
    tangents = np.zeros_like(positions)
    bitangents = np.zeros_like(positions)

    # Summed triangle by triangle and corner by corner, the order the loop this replaces
    # added them in, so a vertex shared by many triangles rounds the same way.
    np.add.at(tangents, corners[used].reshape(-1), np.repeat(tangent, 3, axis=0))
    np.add.at(bitangents, corners[used].reshape(-1), np.repeat(bitangent, 3, axis=0))

    tangents = tangents - normals * _dot(normals, tangents)[:, None]
    empty = _dot(tangents, tangents) == 0.0
    fallback = np.where((np.abs(normals[:, 0]) < 0.9)[:, None], [1.0, 0.0, 0.0], [0.0, 1.0, 0.0])
    tangents = np.where(empty[:, None], _cross(normals, fallback), tangents)
    sign = np.where(~empty & (_dot(_cross(normals, tangents), bitangents) < 0.0), -1.0, 1.0)

    return np.concatenate([tangents / np.sqrt(_dot(tangents, tangents))[:, None], sign[:, None]], axis=1)


def encode_colors(colors: NDArray[np.float64]) -> NDArray[np.uint32]:
    rgb = np.maximum(colors[:, :3], 0.0)
    rgb = np.where(rgb <= 0.0031308, rgb * 12.92, 1.055 * rgb ** (1.0 / 2.4) - 0.055)
    channels = np.rint(np.clip(rgb, 0.0, 1.0) * 255.0).astype(np.uint32)
    alpha = np.rint(np.clip(colors[:, 3], 0.0, 1.0) * 255.0).astype(np.uint32) if colors.shape[1] == 4 else np.full(len(colors), 255, np.uint32)

    return channels[:, 0] | channels[:, 1] << 8 | channels[:, 2] << 16 | alpha << 24
