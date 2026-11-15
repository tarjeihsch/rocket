from __future__ import annotations

from enum import IntEnum
from pathlib import Path
from typing import Any

import cffi

PREFIX: Path = Path(__file__).resolve().parents[2]


class NativeError(Exception):
    pass


class SaveResult(IntEnum):
    FAILED = 0
    WRITTEN = 1
    UNCHANGED = 2


def _open() -> tuple[cffi.FFI, Any]:
    declarations = Path(__file__).with_name("CookBridge.inl")
    library = PREFIX / "bin" / "RocketCook.dll"

    for path in (declarations, library):
        if not path.is_file():
            raise NativeError(f"expected {path}, which does not exist")

    ffi = cffi.FFI()
    ffi.cdef(declarations.read_text(encoding="utf-8").replace("COOK_API", ""))

    return ffi, ffi.dlopen(str(library))


ffi, lib = _open()


def check(result: int) -> SaveResult:
    if result == SaveResult.FAILED:
        raise NativeError(ffi.string(lib.Cook_GetLastError()).decode("utf-8"))

    return SaveResult(result)


def string(text: str) -> Any:
    return ffi.new("char[]", text.encode("utf-8"))
