"""Cooks a font into a multi-channel distance field atlas bitmap and the font asset that uses it."""

from __future__ import annotations

from collections.abc import Sequence

from ..assets import BitmapFormat, Font, FontGlyph, font_glyph_range
from ..compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..formats.msdf import Bounds, read_layout
from ..imaging import load_rgba

_ATLAS_SIZE = 32
_PIXEL_RANGE = 2
_EMPTY = (0.0, 0.0, 0.0, 0.0)


def _tuple(bounds: Bounds | None) -> tuple[float, float, float, float]:
    return _EMPTY if bounds is None else (bounds.left, bounds.bottom, bounds.right, bounds.top)


class FontCompilationTool(AssetCompiler):
    version = 1
    patterns = (".ttf", ".otf")
    tools = ("msdf-atlas-gen",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [
            Output(task.stem + AssetKind.FONT.extension, AssetKind.FONT),
            Output(task.stem + AssetKind.BITMAP.extension, AssetKind.BITMAP),
        ]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        font_output, atlas_output = self.outputs(task)

        with context.temporary_directory() as directory:
            context.run(context.tool("msdf-atlas-gen"), [
                "-font", task.source,
                "-type", "msdf",
                "-format", "png",
                "-size", str(_ATLAS_SIZE),
                "-pxrange", str(_PIXEL_RANGE),
                "-imageout", directory / "atlas.png",
                "-json", directory / "atlas.json",
            ])

            image = load_rgba((directory / "atlas.png").read_bytes())
            layout = read_layout((directory / "atlas.json").read_bytes())

        context.begin(atlas_output).write_bitmap(image.width, image.height, BitmapFormat.RGBA8, 1, image.tobytes())

        first, count = font_glyph_range()
        glyphs = []

        for code in range(first, first + count):
            glyph = layout.glyphs.get(code)

            glyphs.append(FontGlyph(code, 0.0, _EMPTY, _EMPTY) if glyph is None else FontGlyph(code, glyph.advance, _tuple(glyph.plane_bounds), _tuple(glyph.atlas_bounds)))

        builder = context.begin(font_output)

        builder.write_font(Font(
            atlas=builder.reference(atlas_output.path, AssetKind.BITMAP),
            width=layout.atlas.width,
            height=layout.atlas.height,
            scale=layout.atlas.size,
            range=layout.atlas.distance_range,
            line_height=layout.metrics.line_height,
            ascender=layout.metrics.ascender,
            descender=layout.metrics.descender,
            underline_y=layout.metrics.underline_y,
            underline_thickness=layout.metrics.underline_thickness,
            glyphs=tuple(glyphs),
        ))
