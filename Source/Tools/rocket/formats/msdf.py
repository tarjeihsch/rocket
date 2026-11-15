from __future__ import annotations

import json
from collections.abc import Mapping
from dataclasses import dataclass
from typing import Any

from ..diagnostics import error


@dataclass(frozen=True, slots=True)
class Bounds:
    left: float
    bottom: float
    right: float
    top: float


@dataclass(frozen=True, slots=True)
class Glyph:
    unicode: int
    advance: float
    plane_bounds: Bounds | None
    atlas_bounds: Bounds | None


@dataclass(frozen=True, slots=True)
class Atlas:
    width: float
    height: float
    size: float
    distance_range: float


@dataclass(frozen=True, slots=True)
class Metrics:
    line_height: float
    ascender: float
    descender: float
    underline_y: float
    underline_thickness: float


@dataclass(frozen=True, slots=True)
class Layout:
    atlas: Atlas
    metrics: Metrics
    glyphs: Mapping[int, Glyph]


def _bounds(data: Mapping[str, Any] | None) -> Bounds | None:
    if data is None:
        return None

    return Bounds(data["left"], data["bottom"], data["right"], data["top"])


def read_layout(text: bytes) -> Layout:
    try:
        data = json.loads(text)
        atlas = data["atlas"]
        metrics = data["metrics"]
        glyphs = {
            glyph["unicode"]: Glyph(glyph["unicode"], glyph.get("advance", 0.0), _bounds(glyph.get("planeBounds")), _bounds(glyph.get("atlasBounds")))
            for glyph in data["glyphs"]
        }

        return Layout(
            Atlas(atlas["width"], atlas["height"], atlas["size"], atlas["distanceRange"]),
            Metrics(metrics["lineHeight"], metrics["ascender"], metrics["descender"], metrics["underlineY"], metrics["underlineThickness"]),
            glyphs,
        )
    except (KeyError, TypeError, ValueError) as exception:
        raise error("CK3001", f"msdf-atlas-gen wrote a layout that cannot be read: {exception!r}") from exception
