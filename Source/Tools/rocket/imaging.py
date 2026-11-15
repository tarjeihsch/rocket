from __future__ import annotations

import io

import numpy as np
from PIL import Image

from . import assets
from .assets import BitmapFormat
from .compiler import CompilationContext
from .diagnostics import error
from .formats.dds import Dds, read_dds

_TEXCONV_FORMATS = {BitmapFormat.BC5: "BC5_UNORM", BitmapFormat.BC7: "BC7_UNORM"}


def load_rgba(data: bytes) -> Image.Image:
    try:
        with Image.open(io.BytesIO(data)) as image:
            return image.convert("RGBA")
    except OSError as exception:
        raise error("CK2001", f"the image cannot be decoded: {exception}") from exception


def bleed(image: Image.Image) -> Image.Image:
    pixels = np.array(image)

    assets.bleed_transparent_color(pixels)

    return Image.fromarray(pixels)


def compress(context: CompilationContext, image: Image.Image, format: BitmapFormat, mips: bool = True) -> Dds:
    with context.temporary_directory() as directory:
        source = directory / "image.tga"

        image.save(source)
        context.run(context.tool("texconv"), [
            "-nologo",
            "-y",
            "-dx10",
            "-m", "0" if mips else "1",
            "-if", "BOX",
            "-f", _TEXCONV_FORMATS[format],
            "-o", directory,
            source,
        ])

        return read_dds((directory / "image.dds").read_bytes())
