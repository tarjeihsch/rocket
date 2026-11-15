from __future__ import annotations

from dataclasses import dataclass

from ..diagnostics import error

_MAGIC = b"DDS "
_FOUR_CC_OFFSET = 84
_DX10 = b"DX10"
_HEIGHT_OFFSET = 12
_WIDTH_OFFSET = 16
_MIP_COUNT_OFFSET = 28
_DATA_OFFSET = 4 + 124 + 20


@dataclass(frozen=True, slots=True)
class Dds:
    width: int
    height: int
    mip_count: int
    data: bytes


def _u32(data: bytes, offset: int) -> int:
    return int.from_bytes(data[offset:offset + 4], "little")


def read_dds(data: bytes) -> Dds:
    if len(data) <= _DATA_OFFSET or data[:4] != _MAGIC or data[_FOUR_CC_OFFSET:_FOUR_CC_OFFSET + 4] != _DX10:
        raise error("CK3001", "texconv wrote a file that is not a DX10 DDS")

    return Dds(_u32(data, _WIDTH_OFFSET), _u32(data, _HEIGHT_OFFSET), _u32(data, _MIP_COUNT_OFFSET), data[_DATA_OFFSET:])
