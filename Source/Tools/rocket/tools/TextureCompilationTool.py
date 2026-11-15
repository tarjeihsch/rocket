"""Cooks an image into a bitmap asset, block compressed with its mip chain unless its rules say otherwise."""

from __future__ import annotations

from collections.abc import Sequence
from dataclasses import dataclass

from ..assets import BitmapFormat
from ..compiler import AssetCompiler, CompilationContext, CompilationTask, Output
from ..core import AssetKind
from ..diagnostics import SourceLocation, error
from ..imaging import bleed, compress, load_rgba

_COMPRESSED = {"bc5": BitmapFormat.BC5, "bc7": BitmapFormat.BC7}


@dataclass(frozen=True, slots=True)
class TextureSettings:
    compression: str = "bc7"
    mips: bool = True
    bleed: bool = True


class TextureCompilationTool(AssetCompiler):
    version = 1
    patterns = (".png", ".jpg", ".jpeg")
    section = "texture"
    tools = ("texconv",)

    def outputs(self, task: CompilationTask) -> Sequence[Output]:
        return [Output(task.stem + AssetKind.BITMAP.extension, AssetKind.BITMAP)]

    def compile(self, task: CompilationTask, context: CompilationContext) -> None:
        settings = context.settings(TextureSettings())
        location = SourceLocation(task.source)

        if settings.compression != "none" and settings.compression not in _COMPRESSED:
            raise error("CK2003", f"unknown texture compression '{settings.compression}'", location)

        if settings.compression == "none" and (settings.mips or settings.bleed):
            raise error("CK2003", "uncompressed textures cannot have mips or bleed", location)

        image = load_rgba(context.read(task.source))
        builder = context.begin(self.outputs(task)[0])

        if settings.compression == "none":
            builder.write_bitmap(image.width, image.height, BitmapFormat.RGBA8, 1, image.tobytes())

            return

        if settings.bleed:
            image = bleed(image)

        format = _COMPRESSED[settings.compression]
        dds = compress(context, image, format, settings.mips)

        builder.write_bitmap(dds.width, dds.height, format, dds.mip_count, dds.data)
