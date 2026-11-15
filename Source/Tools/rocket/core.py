from __future__ import annotations

import functools
import hashlib
import os
from enum import Enum
from pathlib import Path, PurePosixPath

from ._native import NativeError, SaveResult, ffi, lib, string


@functools.cache
def _asset_version(type_name: str) -> int:
    version = lib.Cook_GetAssetVersion(string(type_name))

    if version == 0:
        raise NativeError(f"the native cook knows no asset type {type_name}")

    return version


class AssetKind(Enum):
    BITMAP = ("Bitmap", ".bitmap")
    MATERIAL = ("Material", ".material")
    MESH = ("Mesh", ".model")
    FONT = ("Font", ".font")
    LEVEL = ("Level", ".level")
    SCRIPT = ("Script", ".script")
    SHADER = ("Shader", ".shader")

    def __init__(self, type_name: str, extension: str) -> None:
        self.type_name = type_name
        self.extension = extension

    @property
    def version(self) -> int:
        return _asset_version(self.type_name)

    @classmethod
    def of(cls, cooked_path: str) -> AssetKind | None:
        extension = PurePosixPath(cooked_path).suffix

        return next((kind for kind in cls if kind.extension == extension), None)


def hash_name(name: str) -> int:
    return int(lib.Cook_HashName(string(name)))


def cooked_path(path: PurePosixPath | str) -> str:
    return str(path).replace("\\", "/").lstrip("/")


class DirectoryWatch:
    def __init__(self, directory: Path) -> None:
        self._handle = ffi.gc(lib.Cook_BeginWatch(string(str(directory))), lib.Cook_EndWatch)

    def poll(self) -> tuple[list[str], list[str]]:
        lines = ffi.string(lib.Cook_PollWatch(self._handle)).decode("utf-8").splitlines()

        return [line[1:] for line in lines if line[0] == "+"], [line[1:] for line in lines if line[0] == "-"]

    def close(self) -> None:
        ffi.release(self._handle)


def digest_bytes(data: bytes) -> str:
    return hashlib.blake2b(data, digest_size=16).hexdigest()


def write_atomic(path: Path, text: str) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_name(path.name + ".tmp")
    temporary.write_text(text, encoding="utf-8")
    os.replace(temporary, path)
